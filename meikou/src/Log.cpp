#include <cstring>
#include <atomic>
#include "Log.hpp"

#include <util/base.h>
#include <util/platform.h>

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#else
#include <csignal>
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#include <chrono>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>

namespace meikou {

namespace {

struct LocalTime {
	int year, month, day, hour, minute, second, ms;
};

LocalTime Now()
{
	using namespace std::chrono;
	const auto now = system_clock::now();
	const std::time_t t = system_clock::to_time_t(now);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	const int ms = (int)(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000);
	return {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ms};
}

std::mutex g_mutex;
std::ofstream g_file;
std::string g_path;

const char *LevelName(int level)
{
	switch (level) {
	case LOG_ERROR:
		return "error";
	case LOG_WARNING:
		return "warning";
	case LOG_INFO:
		return "info";
	default:
		return "debug";
	}
}

std::atomic<int> g_deprecationWarnings{0};

void LogHandler(int level, const char *format, va_list args, void *)
{
	char message[8192];
	va_list copy;
	va_copy(copy, args);
	vsnprintf(message, sizeof(message), format, copy);
	// OBS 提醒「即將淘汰」或「場景沒指定畫布」：自我檢查會確認這個數字是 0
	if (std::strstr(message, " is deprecated") || std::strstr(message, "without specifying a canvas"))
		g_deprecationWarnings.fetch_add(1);
	va_end(copy);

#ifndef _DEBUG
	if (level > LOG_INFO)
		return;
#endif

	const LocalTime st = Now();
	char line[8400];
	snprintf(line, sizeof(line), "%02d:%02d:%02d.%03d [%s] %s\n", st.hour, st.minute, st.second, st.ms,
		 LevelName(level), message);

#ifdef _WIN32
	OutputDebugStringA(line);
#else
	fputs(line, stderr);
#endif

	std::lock_guard<std::mutex> lock(g_mutex);
	if (g_file.is_open()) {
		g_file << line;
		g_file.flush();
	}
}


// ------------------------------------------------------------ 當機紀錄
// 程式當機時，把當機位置與呼叫順序寫進同一份紀錄檔，使用者把紀錄檔傳來就能找到原因。
#ifdef _WIN32
HANDLE g_crashFile = INVALID_HANDLE_VALUE;

void CrashWrite(const char *text)
{
	if (g_crashFile == INVALID_HANDLE_VALUE)
		return;
	DWORD written = 0;
	WriteFile(g_crashFile, text, (DWORD)strlen(text), &written, nullptr);
}

void DescribeAddress(HANDLE process, DWORD64 addr, char *out, size_t outSize)
{
	char module[MAX_PATH] = "?";
	DWORD64 base = 0;
	HMODULE hm = nullptr;
	if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			       (LPCSTR)addr, &hm) && hm) {
		GetModuleFileNameA(hm, module, MAX_PATH);
		base = (DWORD64)hm;
	}
	const char *shortName = strrchr(module, '\\');
	shortName = shortName ? shortName + 1 : module;

	alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 256] = {};
	auto *sym = reinterpret_cast<SYMBOL_INFO *>(symBuf);
	sym->SizeOfStruct = sizeof(SYMBOL_INFO);
	sym->MaxNameLen = 255;
	DWORD64 disp = 0;
	IMAGEHLP_LINE64 line = {};
	line.SizeOfStruct = sizeof(line);
	DWORD lineDisp = 0;
	const bool hasSym = SymFromAddr(process, addr, &disp, sym);
	const bool hasLine = hasSym && SymGetLineFromAddr64(process, addr, &lineDisp, &line);
	if (hasLine)
		snprintf(out, outSize, "%s+0x%llx %s+0x%llx (%s:%lu)", shortName, (unsigned long long)(addr - base),
			 sym->Name, (unsigned long long)disp, line.FileName, (unsigned long)line.LineNumber);
	else if (hasSym)
		snprintf(out, outSize, "%s+0x%llx %s+0x%llx", shortName, (unsigned long long)(addr - base), sym->Name,
			 (unsigned long long)disp);
	else
		snprintf(out, outSize, "%s+0x%llx", shortName, (unsigned long long)(addr - base));
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS *ep)
{
	static std::atomic<bool> once{false};
	if (once.exchange(true))
		return EXCEPTION_CONTINUE_SEARCH;

	HANDLE process = GetCurrentProcess();
	// 符號：程式所在資料夾，另外可用 MEIKOU_SYMBOL_PATH 指定（自動巡檢用編譯資料夾的 .pdb）
	char exeDir[MAX_PATH] = {};
	GetModuleFileNameA(nullptr, exeDir, MAX_PATH);
	if (char *slash = strrchr(exeDir, '\\'))
		*slash = '\0';
	char searchPath[4096] = {};
	char extra[3000] = {};
	GetEnvironmentVariableA("MEIKOU_SYMBOL_PATH", extra, sizeof(extra));
	snprintf(searchPath, sizeof(searchPath), "%s%s%s", exeDir, extra[0] ? ";" : "", extra);
	SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
	SymInitialize(process, searchPath, TRUE);

	char line[1400];
	char where[1024];
	const EXCEPTION_RECORD *er = ep->ExceptionRecord;
	DescribeAddress(process, (DWORD64)er->ExceptionAddress, where, sizeof(where));
	snprintf(line, sizeof(line), "\n[crash] 程式當機：例外 0x%08lx，位置 %s，執行緒 %lu\n", (unsigned long)er->ExceptionCode,
		 where, (unsigned long)GetCurrentThreadId());
	CrashWrite(line);
	if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
		snprintf(line, sizeof(line), "[crash] %s 位址 0x%llx\n", er->ExceptionInformation[0] ? "寫入" : "讀取",
			 (unsigned long long)er->ExceptionInformation[1]);
		CrashWrite(line);
	}

	CONTEXT ctx = *ep->ContextRecord;
	STACKFRAME64 frame = {};
#if defined(_M_X64)
	const DWORD machine = IMAGE_FILE_MACHINE_AMD64;
	frame.AddrPC.Offset = ctx.Rip;
	frame.AddrFrame.Offset = ctx.Rbp;
	frame.AddrStack.Offset = ctx.Rsp;
#elif defined(_M_ARM64)
	const DWORD machine = IMAGE_FILE_MACHINE_ARM64;
	frame.AddrPC.Offset = ctx.Pc;
	frame.AddrFrame.Offset = ctx.Fp;
	frame.AddrStack.Offset = ctx.Sp;
#else
	const DWORD machine = IMAGE_FILE_MACHINE_I386;
	frame.AddrPC.Offset = ctx.Eip;
	frame.AddrFrame.Offset = ctx.Ebp;
	frame.AddrStack.Offset = ctx.Esp;
#endif
	frame.AddrPC.Mode = frame.AddrFrame.Mode = frame.AddrStack.Mode = AddrModeFlat;
	for (int i = 0; i < 48; i++) {
		if (!StackWalk64(machine, process, GetCurrentThread(), &frame, &ctx, nullptr, SymFunctionTableAccess64,
				 SymGetModuleBase64, nullptr) ||
		    frame.AddrPC.Offset == 0)
			break;
		DescribeAddress(process, frame.AddrPC.Offset, where, sizeof(where));
		snprintf(line, sizeof(line), "[crash]   #%02d %s\n", i, where);
		CrashWrite(line);
	}
	FlushFileBuffers(g_crashFile);
	return EXCEPTION_CONTINUE_SEARCH;
}

void InstallCrashHandler(const std::filesystem::path &file)
{
	g_crashFile = CreateFileW(file.wstring().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	SetUnhandledExceptionFilter(CrashFilter);
}
#else
int g_crashFd = -1;

void CrashWriteFd(const char *text)
{
	if (g_crashFd >= 0) {
		ssize_t r = write(g_crashFd, text, strlen(text));
		(void)r;
	}
}

void CrashSignal(int sig)
{
	const char *name = sig == SIGSEGV ? "SIGSEGV" : sig == SIGBUS ? "SIGBUS" : sig == SIGABRT ? "SIGABRT"
						 : sig == SIGILL ? "SIGILL" : sig == SIGFPE ? "SIGFPE" : "signal";
	CrashWriteFd("\n[crash] 程式當機：");
	CrashWriteFd(name);
	CrashWriteFd("\n");
	void *frames[64];
	const int n = backtrace(frames, 64);
	if (g_crashFd >= 0)
		backtrace_symbols_fd(frames, n, g_crashFd);
	// 交回系統預設處理（產生系統當機報告）
	signal(sig, SIG_DFL);
	raise(sig);
}

void InstallCrashHandler(const std::filesystem::path &file)
{
	g_crashFd = open(file.c_str(), O_WRONLY | O_APPEND | O_CREAT, 0644);
	for (int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE})
		signal(sig, CrashSignal);
}
#endif

} // namespace

void InitLogging(const std::string &logDir)
{
	std::error_code ec;
	std::filesystem::path dir = std::filesystem::u8path(logDir);
	std::filesystem::create_directories(dir, ec);

	const LocalTime st = Now();
	char name[64];
	snprintf(name, sizeof(name), "meikou-%04d-%02d-%02d_%02d-%02d-%02d.txt", st.year, st.month, st.day,
		 st.hour, st.minute, st.second);

	std::filesystem::path file = dir / name;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_file.open(file, std::ios::out | std::ios::trunc);
		const auto u8 = file.u8string();
		g_path.assign(reinterpret_cast<const char *>(u8.data()), u8.size());
	}

	InstallCrashHandler(file);

	// 只保留最近 20 份紀錄
	std::vector<std::filesystem::path> logs;
	for (auto &entry : std::filesystem::directory_iterator(dir, ec)) {
		if (entry.path().extension() == ".txt")
			logs.push_back(entry.path());
	}
	if (logs.size() > 20) {
		std::sort(logs.begin(), logs.end());
		for (size_t i = 0; i + 20 < logs.size(); i++)
			std::filesystem::remove(logs[i], ec);
	}

	base_set_log_handler(LogHandler, nullptr);
}

void ShutdownLogging()
{
	std::lock_guard<std::mutex> lock(g_mutex);
	if (g_file.is_open())
		g_file.close();
}

int DeprecationWarningCount()
{
	return g_deprecationWarnings.load();
}

std::string CurrentLogPath()
{
	std::lock_guard<std::mutex> lock(g_mutex);
	return g_path;
}

} // namespace meikou
