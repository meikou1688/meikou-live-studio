#include "FfmpegLog.hpp"

#include <obs.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#else
#include <dlfcn.h>
#endif

namespace meikou {
namespace {

constexpr int kAvLogWarning = 24; // AV_LOG_WARNING
constexpr int kAvLogError = 16;   // AV_LOG_ERROR
constexpr int kLinesPer10s = 40;  // 每 10 秒最多寫幾行（解碼錯誤可能一秒上百行）

using AvLogCallback = void (*)(void *, int, const char *, va_list);
using AvLogSetCallback = void (*)(AvLogCallback);
using AvLog = void (*)(void *, int, const char *, ...);

AvLog g_avLog = nullptr;
AvLogSetCallback g_set = nullptr;
std::atomic<long long> g_lines{0};
std::mutex g_mutex;
std::chrono::steady_clock::time_point g_windowStart;
int g_windowLines = 0;
long long g_suppressed = 0;
char g_partial[1024];
size_t g_partialLen = 0;

void *FindSymbol(const char *name)
{
#if defined(_WIN32)
	HMODULE mods[1024];
	DWORD needed = 0;
	if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed))
		return nullptr;
	const DWORD n = std::min<DWORD>(needed / sizeof(HMODULE), 1024);
	for (DWORD i = 0; i < n; i++) {
		if (FARPROC p = GetProcAddress(mods[i], name))
			return reinterpret_cast<void *>(p);
	}
	return nullptr;
#else
	return dlsym(RTLD_DEFAULT, name);
#endif
}

// FFmpeg 的物件第一個欄位是 AVClass*，AVClass 第一個欄位是名稱（例如 h264、mpegts、libsrt）
const char *ClassName(void *avcl)
{
	if (!avcl)
		return "ffmpeg";
	const char *const *cls = *static_cast<const char *const *const *>(avcl);
	return (cls && cls[0]) ? cls[0] : "ffmpeg";
}

void Callback(void *avcl, int level, const char *fmt, va_list vl)
{
	if (level > kAvLogWarning || !fmt)
		return;
	char text[1024];
	va_list copy;
	va_copy(copy, vl);
	const int len = std::vsnprintf(text, sizeof(text), fmt, copy);
	va_end(copy);
	if (len <= 0)
		return;

	std::lock_guard<std::mutex> lock(g_mutex);
	// FFmpeg 有時一行分好幾次印：沒有換行就先接起來
	size_t tl = std::strlen(text);
	if (g_partialLen + tl < sizeof(g_partial)) {
		std::memcpy(g_partial + g_partialLen, text, tl + 1);
		g_partialLen += tl;
	}
	if (g_partialLen == 0 || g_partial[g_partialLen - 1] != '\n')
		return;
	g_partial[--g_partialLen] = '\0';

	g_lines++;
	const auto now = std::chrono::steady_clock::now();
	if (now - g_windowStart > std::chrono::seconds(10)) {
		if (g_suppressed > 0)
			blog(LOG_WARNING, "[ffmpeg] （前 10 秒另外還有 %lld 行，省略）", g_suppressed);
		g_windowStart = now;
		g_windowLines = 0;
		g_suppressed = 0;
	}
	if (g_windowLines < kLinesPer10s) {
		g_windowLines++;
		blog(level <= kAvLogError ? LOG_WARNING : LOG_INFO, "[ffmpeg][%s] %s", ClassName(avcl), g_partial);
	} else {
		g_suppressed++;
	}
	g_partialLen = 0;
	g_partial[0] = '\0';
}

} // namespace

bool InstallFfmpegLogCapture()
{
	auto set = reinterpret_cast<AvLogSetCallback>(FindSymbol("av_log_set_callback"));
	g_avLog = reinterpret_cast<AvLog>(FindSymbol("av_log"));
	if (!set || !g_avLog) {
		blog(LOG_WARNING, "[ffmpeg] 找不到 av_log_set_callback，FFmpeg 的錯誤不會寫進紀錄");
		return false;
	}
	g_windowStart = std::chrono::steady_clock::now();
	g_set = set;
	set(Callback);
	blog(LOG_INFO, "[ffmpeg] 解碼與網路串流的警告／錯誤會寫進紀錄");
	return true;
}

void KeepFfmpegLogCapture()
{
	if (g_set)
		g_set(Callback);
}

bool FfmpegLogCaptureWorks()
{
	if (!g_avLog)
		return false;
	// 巡檢前面推過 SRT：OBS 的 MPEG-TS 輸出會換成它自己的記錄函式，這裡和正式使用一樣重新掛回來再測
	KeepFfmpegLogCapture();
	const long long before = g_lines.load();
	g_avLog(nullptr, kAvLogError, "Meikou self-test %d\n", 42);
	return g_lines.load() > before;
}

long long FfmpegLogLines()
{
	return g_lines.load();
}

} // namespace meikou
