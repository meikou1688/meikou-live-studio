#include "VirtualCam.hpp"

#include <util/base.h>
#include <util/platform.h>

#include <cstring>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <dshow.h>
#include <shellapi.h>
#include <filesystem>
#include <cstdio>
#include <atomic>
#include <vector>
#include "shared-memory-queue.h"
#endif

namespace meikou::vcam {

bool Supported()
{
#ifdef _WIN32
	return !ModulePath().empty();
#else
	return false;
#endif
}

#ifdef _WIN32
namespace {

// 跟 OBS 的 win-dshow/virtualcam.c 一樣：把 NV12 畫面寫進共用記憶體，虛擬攝影機元件從那裡讀
struct VcamOut {
	obs_output_t *output = nullptr;
	video_queue_t *vq = nullptr;
	std::atomic<bool> active{false};
	std::atomic<bool> stopping{false};
	uint32_t cx = 0, cy = 0;
	uint64_t frames = 0;
	std::vector<uint8_t> packed; // 畫面每一行有補齊位元組時，先排成緊密的 NV12 再寫進共用記憶體
};

void Deactivate(VcamOut *v)
{
	obs_output_end_data_capture(v->output);
	video_queue_close(v->vq);
	v->vq = nullptr;
	v->active = false;
	v->stopping = false;
	blog(LOG_INFO, "[vcam] output stopped");
}

bool StartOut(void *data)
{
	auto *v = static_cast<VcamOut *>(data);
	const uint32_t width = obs_output_get_width(v->output);
	const uint32_t height = obs_output_get_height(v->output);
	struct obs_video_info ovi;
	obs_get_video_info(&ovi);
	const uint64_t interval = ovi.fps_den * 10000000ULL / ovi.fps_num;
	blog(LOG_INFO, "[vcam] output start %ux%u interval %llu", width, height, (unsigned long long)interval);

	// 虛擬攝影機元件在會議軟體裡打開時，從這個檔案讀解析度與幀率
	char res[64];
	snprintf(res, sizeof(res), "%dx%dx%lld", (int)width, (int)height, (long long)interval);
	char *resFile = os_get_config_path_ptr("obs-virtualcam.txt");
	os_quick_write_utf8_file_safe(resFile, res, strlen(res), false, "tmp", nullptr);
	bfree(resFile);

	blog(LOG_INFO, "[vcam] creating shared memory");
	v->vq = video_queue_create(width, height, interval);
	if (!v->vq) {
		obs_output_set_last_error(v->output, "虛擬攝影機的共用記憶體建立失敗（可能 OBS 的虛擬攝影機正在使用中）");
		return false;
	}
	struct video_scale_info vsi = {};
	vsi.format = VIDEO_FORMAT_NV12;
	vsi.width = width;
	vsi.height = height;
	obs_output_set_video_conversion(v->output, &vsi);
	v->cx = width;
	v->cy = height;
	v->frames = 0;
	v->active = true;
	v->stopping = false;
	blog(LOG_INFO, "[vcam] output started %ux%u", width, height);
	return obs_output_begin_data_capture(v->output, 0);
}

void StopOut(void *data, uint64_t)
{
	auto *v = static_cast<VcamOut *>(data);
	// 跟 OBS 一樣：只做記號，下一格畫面進來時在畫面執行緒收尾（避免同時寫入與關閉）
	v->stopping = true;
}

void RawVideo(void *data, struct video_data *frame)
{
	auto *v = static_cast<VcamOut *>(data);
	if (!v->vq || !v->active.load())
		return;
	if (v->stopping.load()) {
		Deactivate(v);
		return;
	}
	// OBS 的 video_queue_write 假設每一行剛好是畫面寬度（linesize × 高度 正好塞滿共用記憶體的一格）。
	// 行距比寬度大時直接寫會超出那一格，所以先排成緊密的 NV12。
	const uint32_t cx = v->cx, cy = v->cy;
	if (v->frames++ == 0)
		blog(LOG_INFO, "[vcam] first frame: linesize %u/%u for %ux%u", frame->linesize[0], frame->linesize[1], cx,
		     cy);
	if (!frame->data[0] || !frame->data[1] || frame->linesize[0] < cx || frame->linesize[1] < cx)
		return; // 不是預期的 NV12 畫面：略過這一格，不要寫壞記憶體
	if (frame->linesize[0] == cx && frame->linesize[1] == cx) {
		video_queue_write(v->vq, frame->data, frame->linesize, frame->timestamp);
		return;
	}
	const size_t ySize = (size_t)cx * cy;
	v->packed.resize(ySize + ySize / 2);
	uint8_t *dst = v->packed.data();
	for (uint32_t y = 0; y < cy; y++)
		memcpy(dst + (size_t)y * cx, frame->data[0] + (size_t)y * frame->linesize[0], cx);
	for (uint32_t y = 0; y < cy / 2; y++)
		memcpy(dst + ySize + (size_t)y * cx, frame->data[1] + (size_t)y * frame->linesize[1], cx);
	uint8_t *planes[2] = {dst, dst + ySize};
	uint32_t lines[2] = {cx, cx};
	video_queue_write(v->vq, planes, lines, frame->timestamp);
}

} // namespace
#endif

void RegisterOutput()
{
#ifdef _WIN32
	obs_output_info info = {};
	info.id = kOutputId;
	info.flags = OBS_OUTPUT_VIDEO;
	info.get_name = [](void *) -> const char * { return "Meikou Virtual Camera"; };
	info.create = [](obs_data_t *, obs_output_t *output) -> void * {
		auto *v = new VcamOut;
		v->output = output;
		return v;
	};
	info.destroy = [](void *data) {
		auto *v = static_cast<VcamOut *>(data);
		video_queue_close(v->vq);
		delete v;
	};
	info.start = StartOut;
	info.stop = StopOut;
	info.raw_video = RawVideo;
	obs_register_output(&info);
#endif
}

#ifdef _WIN32
namespace {

std::wstring Widen(const std::string &s)
{
	if (s.empty())
		return std::wstring();
	int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w((size_t)n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
	return w;
}

std::wstring ExeDir()
{
	wchar_t buf[MAX_PATH * 2] = {};
	GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
	return std::filesystem::path(buf).parent_path().wstring();
}

std::filesystem::path FindModule(const wchar_t *name)
{
	// 程式在 bin\64bit；外掛的資料在上兩層的 data 或 obs-plugins 底下，版本不同位置不同，所以往下找
	std::error_code ec;
	const std::filesystem::path root = std::filesystem::path(ExeDir()).parent_path().parent_path();
	for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
	     !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
		if (it->is_regular_file(ec) && _wcsicmp(it->path().filename().c_str(), name) == 0)
			return it->path();
	}
	return {};
}

std::wstring RegisteredPath(bool wow64)
{
	const std::wstring key = std::wstring(L"CLSID\\{") + Widen(kGuid) + L"}\\InprocServer32";
	HKEY h = nullptr;
	const REGSAM sam = KEY_READ | (wow64 ? KEY_WOW64_32KEY : KEY_WOW64_64KEY);
	if (RegOpenKeyExW(HKEY_CLASSES_ROOT, key.c_str(), 0, sam, &h) != ERROR_SUCCESS)
		return std::wstring();
	wchar_t buf[MAX_PATH * 2] = {};
	DWORD size = sizeof(buf);
	DWORD type = 0;
	std::wstring out;
	if (RegQueryValueExW(h, nullptr, nullptr, &type, (LPBYTE)buf, &size) == ERROR_SUCCESS)
		out = buf;
	RegCloseKey(h);
	return out;
}

std::string Narrow(const std::wstring &w)
{
	if (w.empty())
		return std::string();
	int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s((size_t)n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
	return s;
}

} // namespace

std::string ModulePath()
{
	return Narrow(FindModule(L"obs-virtualcam-module64.dll").wstring());
}

bool Installed()
{
	const std::wstring reg = RegisteredPath(false);
	if (reg.empty())
		return false;
	std::error_code ec;
	const auto mine = FindModule(L"obs-virtualcam-module64.dll");
	return !mine.empty() && std::filesystem::equivalent(std::filesystem::path(reg), mine, ec) && !ec;
}

bool Install(bool install, std::string &error, int timeoutMs)
{
	const auto dll64 = FindModule(L"obs-virtualcam-module64.dll");
	const auto dll32 = FindModule(L"obs-virtualcam-module32.dll");
	if (dll64.empty()) {
		error = "找不到虛擬攝影機元件（obs-virtualcam-module64.dll）";
		return false;
	}
	wchar_t sysdir[MAX_PATH] = {}, wowdir[MAX_PATH] = {};
	GetSystemDirectoryW(sysdir, MAX_PATH);
	GetSystemWow64DirectoryW(wowdir, MAX_PATH);
	const std::wstring flag = install ? L"/s /i" : L"/s /u";
	// 一次系統管理員允許就把 64 位元（與 32 位元，如果有）一起註冊
	std::wstring cmd = L"/c \"\"" + std::wstring(sysdir) + L"\\regsvr32.exe\" " + flag + L" \"" + dll64.wstring() + L"\"";
	if (!dll32.empty() && wowdir[0])
		cmd += L" & \"" + std::wstring(wowdir) + L"\\regsvr32.exe\" " + flag + L" \"" + dll32.wstring() + L"\"";
	cmd += L"\"";

	SHELLEXECUTEINFOW sei = {};
	sei.cbSize = sizeof(sei);
	sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
	sei.lpVerb = L"runas";
	const std::wstring cmdExe = std::wstring(sysdir) + L"\\cmd.exe";
	sei.lpFile = cmdExe.c_str();
	sei.lpParameters = cmd.c_str();
	sei.nShow = SW_HIDE;
	if (!ShellExecuteExW(&sei) || !sei.hProcess) {
		error = GetLastError() == ERROR_CANCELLED ? "已取消（沒有允許系統管理員權限）" : "無法以系統管理員身分執行";
		return false;
	}
	const DWORD wait = WaitForSingleObject(sei.hProcess, (DWORD)timeoutMs);
	CloseHandle(sei.hProcess);
	if (wait != WAIT_OBJECT_0) {
		error = "註冊逾時";
		return false;
	}
	const bool ok = install ? Installed() : RegisteredPath(false).empty();
	if (!ok)
		error = install ? "註冊沒有成功" : "移除沒有成功";
	blog(LOG_INFO, "[vcam] %s %s", install ? "install" : "uninstall", ok ? "ok" : error.c_str());
	return ok;
}

bool ListedAsCamera(std::string &names)
{
	names.clear();
	// 這條執行緒可能還沒初始化 COM；用完就還原，不影響呼叫端
	const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	bool found = false;
	ICreateDevEnum *devEnum = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum,
				       (void **)&devEnum)) && devEnum) {
		IEnumMoniker *monikers = nullptr;
		if (devEnum->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &monikers, 0) == S_OK && monikers) {
			IMoniker *m = nullptr;
			while (monikers->Next(1, &m, nullptr) == S_OK) {
				IPropertyBag *bag = nullptr;
				if (SUCCEEDED(m->BindToStorage(nullptr, nullptr, IID_IPropertyBag, (void **)&bag)) && bag) {
					VARIANT v;
					VariantInit(&v);
					if (SUCCEEDED(bag->Read(L"FriendlyName", &v, nullptr)) && v.vt == VT_BSTR && v.bstrVal) {
						const std::string n = Narrow(v.bstrVal);
						if (!names.empty())
							names += "、";
						names += n;
						if (n == kDeviceName)
							found = true;
					}
					VariantClear(&v);
					bag->Release();
				}
				m->Release();
			}
			monikers->Release();
		}
		devEnum->Release();
	}
	if (SUCCEEDED(init))
		CoUninitialize();
	return found;
}

#else

std::string ModulePath()
{
	return std::string();
}

bool Installed()
{
	return false;
}

bool Install(bool, std::string &error, int)
{
	error = "這個平台沒有內建虛擬攝影機，請用會議模式的 NDI 做法";
	return false;
}

bool ListedAsCamera(std::string &names)
{
	names.clear();
	return false;
}

#endif

} // namespace meikou::vcam
