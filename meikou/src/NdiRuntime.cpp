#include "NdiRuntime.hpp"

#include <util/base.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace meikou::ndi {

namespace {

using LoadFn = const NDIlib_v6 *(*)(void);

std::once_flag gOnce;
const NDIlib_v6 *gLib = nullptr;
std::string gError;
std::string gPath;
std::string gVersion;

// 背景搜尋
std::mutex gFindMutex;
std::condition_variable gFindCv;
std::thread gFindThread;
std::atomic<bool> gFindStop{false};
bool gFindStarted = false;
std::vector<std::string> gSources;
std::vector<std::pair<std::string, std::string>> gUrls; // 名稱 → 位址

#ifdef _WIN32
std::wstring Widen(const std::string &s)
{
	if (s.empty())
		return std::wstring();
	int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w((size_t)n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
	return w;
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

std::vector<std::wstring> Candidates()
{
	std::vector<std::wstring> out;
	for (const wchar_t *var : {L"NDI_RUNTIME_DIR_V6", L"NDI_RUNTIME_DIR_V5"}) {
		wchar_t buf[MAX_PATH * 2] = {};
		DWORD n = GetEnvironmentVariableW(var, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
		if (n > 0 && n < sizeof(buf) / sizeof(buf[0])) {
			std::wstring dir(buf, n);
			if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/')
				dir += L'\\';
			out.push_back(dir + L"Processing.NDI.Lib.x64.dll");
		}
	}
	out.push_back(L"C:\\Program Files\\NDI\\NDI 6 Runtime\\v6\\Processing.NDI.Lib.x64.dll");
	out.push_back(L"C:\\Program Files\\NDI\\NDI 6 Tools\\Runtime\\Processing.NDI.Lib.x64.dll");
	out.push_back(L"C:\\Program Files\\NDI\\NDI 5 Runtime\\v5\\Processing.NDI.Lib.x64.dll");
	out.push_back(L"Processing.NDI.Lib.x64.dll"); // 系統搜尋路徑
	return out;
}

void LoadOnce()
{
	for (const std::wstring &path : Candidates()) {
		const bool absolute = path.find(L'\\') != std::wstring::npos;
		if (absolute && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
			continue;
		HMODULE mod = absolute ? LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)
				       : LoadLibraryW(path.c_str());
		if (!mod)
			continue;
		auto load = reinterpret_cast<LoadFn>(GetProcAddress(mod, "NDIlib_v6_load"));
		if (!load)
			load = reinterpret_cast<LoadFn>(GetProcAddress(mod, "NDIlib_v5_load"));
		if (!load) {
			gError = "NDI Runtime 版本太舊（需要 NDI 5 或 6）";
			FreeLibrary(mod);
			continue;
		}
		wchar_t real[MAX_PATH * 2] = {};
		GetModuleFileNameW(mod, real, (DWORD)(sizeof(real) / sizeof(real[0])));
		gPath = Narrow(real);
		gLib = load();
		return;
	}
	if (gError.empty())
		gError = "沒有安裝 NDI Runtime";
}
#else
std::vector<std::string> Candidates()
{
	std::vector<std::string> out;
	for (const char *var : {"NDI_RUNTIME_DIR_V6", "NDI_RUNTIME_DIR_V5"}) {
		if (const char *dir = std::getenv(var); dir && *dir) {
			std::string d(dir);
			if (d.back() != '/')
				d += '/';
			out.push_back(d + NDILIB_LIBRARY_NAME);
		}
	}
#ifdef __APPLE__
	out.push_back("/usr/local/lib/libndi.dylib");
	out.push_back("/Library/NDI SDK for Apple/lib/macOS/libndi.dylib");
	out.push_back("/opt/homebrew/lib/libndi.dylib");
	out.push_back("libndi.dylib");
#else
	out.push_back("/usr/lib/libndi.so.6");
	out.push_back("/usr/local/lib/libndi.so.6");
	out.push_back("libndi.so.6");
	out.push_back("libndi.so.5");
#endif
	return out;
}

void LoadOnce()
{
	for (const std::string &path : Candidates()) {
		void *mod = dlopen(path.c_str(), RTLD_LOCAL | RTLD_NOW);
		if (!mod)
			continue;
		auto load = reinterpret_cast<LoadFn>(dlsym(mod, "NDIlib_v6_load"));
		if (!load)
			load = reinterpret_cast<LoadFn>(dlsym(mod, "NDIlib_v5_load"));
		if (!load) {
			gError = "NDI Runtime 版本太舊（需要 NDI 5 或 6）";
			dlclose(mod);
			continue;
		}
		gPath = path;
		gLib = load();
		return;
	}
	if (gError.empty())
		gError = "沒有安裝 NDI Runtime";
}
#endif

void Init()
{
	LoadOnce();
	if (!gLib) {
		blog(LOG_INFO, "[NDI] runtime not loaded: %s", gError.c_str());
		return;
	}
	if (gLib->is_supported_CPU && !gLib->is_supported_CPU()) {
		gError = "這台電腦的處理器不支援 NDI";
		gLib = nullptr;
		blog(LOG_WARNING, "[NDI] CPU not supported");
		return;
	}
	if (!gLib->initialize || !gLib->initialize()) {
		gError = "NDI Runtime 初始化失敗";
		gLib = nullptr;
		blog(LOG_WARNING, "[NDI] initialize failed");
		return;
	}
	if (gLib->version)
		gVersion = gLib->version();
	gError.clear();
	blog(LOG_INFO, "[NDI] runtime loaded: %s (%s)", gVersion.c_str(), gPath.c_str());
}

void FindLoop()
{
	const NDIlib_v6 *lib = gLib;
	NDIlib_find_create_t create;
	create.show_local_sources = true;
	create.p_groups = nullptr;
	// 本機也直接詢問一次：macOS 的區域網路權限還沒允許時，至少找得到這台電腦自己的 NDI 來源
	create.p_extra_ips = "127.0.0.1";
	NDIlib_find_instance_t finder = lib->find_create_v2(&create);
	if (!finder) {
		blog(LOG_WARNING, "[NDI] find_create failed");
		return;
	}
	while (!gFindStop) {
		lib->find_wait_for_sources(finder, 500);
		uint32_t n = 0;
		const NDIlib_source_t *src = lib->find_get_current_sources(finder, &n);
		std::vector<std::string> names;
		std::vector<std::pair<std::string, std::string>> urls;
		for (uint32_t i = 0; i < n; i++) {
			if (!src[i].p_ndi_name || !*src[i].p_ndi_name)
				continue;
			names.emplace_back(src[i].p_ndi_name);
			if (src[i].p_url_address && *src[i].p_url_address)
				urls.emplace_back(src[i].p_ndi_name, src[i].p_url_address);
		}
		{
			std::lock_guard<std::mutex> lock(gFindMutex);
			gSources.swap(names);
			gUrls.swap(urls);
		}
		gFindCv.notify_all();
	}
	lib->find_destroy(finder);
}

void EnsureFinder()
{
	if (!Lib())
		return;
	std::lock_guard<std::mutex> lock(gFindMutex);
	if (gFindStarted)
		return;
	gFindStarted = true;
	gFindStop = false;
	gFindThread = std::thread(FindLoop);
}

} // namespace

const NDIlib_v6 *Lib()
{
	std::call_once(gOnce, Init);
	return gLib;
}

bool Available()
{
	return Lib() != nullptr;
}

std::string LoadError()
{
	Lib();
	return gError;
}

std::string Version()
{
	Lib();
	return gVersion;
}

std::string LoadedPath()
{
	Lib();
	return gPath;
}

std::vector<std::string> Sources()
{
	EnsureFinder();
	std::lock_guard<std::mutex> lock(gFindMutex);
	return gSources;
}

std::string UrlFor(const std::string &name)
{
	EnsureFinder();
	std::lock_guard<std::mutex> lock(gFindMutex);
	for (const auto &u : gUrls)
		if (u.first == name)
			return u.second;
	return std::string();
}

std::string WaitForSourceNamed(const std::string &outputName, int timeoutMs)
{
	EnsureFinder();
	if (!Available())
		return std::string();
	const std::string suffix = "(" + outputName + ")";
	auto match = [&]() -> std::string {
		for (const std::string &s : gSources)
			if (s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0)
				return s;
		return std::string();
	};
	std::unique_lock<std::mutex> lock(gFindMutex);
	std::string found;
	gFindCv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
		found = match();
		return !found.empty();
	});
	return found;
}

void Shutdown()
{
	bool started;
	{
		std::lock_guard<std::mutex> lock(gFindMutex);
		started = gFindStarted;
		gFindStarted = false;
	}
	gFindStop = true;
	if (started && gFindThread.joinable())
		gFindThread.join();
	if (gLib && gLib->destroy)
		gLib->destroy();
	gLib = nullptr;
}

} // namespace meikou::ndi
