#include "VirtualCam.hpp"

#include <util/base.h>
#include <util/platform.h>

#include <cstring>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <filesystem>
#endif

namespace meikou::vcam {

bool Supported()
{
#ifdef _WIN32
	const char *id = nullptr;
	for (size_t i = 0; obs_enum_output_types(i, &id); i++)
		if (id && std::strcmp(id, "virtualcam_output") == 0)
			return !ModulePath().empty();
#endif
	return false;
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

#endif

} // namespace meikou::vcam
