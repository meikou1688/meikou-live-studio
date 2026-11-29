#pragma once

// NDI：在執行時載入使用者自己安裝的 NDI Runtime（官方免費元件）。
// 程式本身不附 NDI 函式庫；沒裝時 NDI 功能關閉，其他功能照常。

#include <cstddef> // NDI 標頭用到 NULL，要先載入
#include <cstdint>

#include "third_party/ndi/Processing.NDI.Lib.h"

#include <string>
#include <vector>

namespace meikou::ndi {

// 官方 NDI Runtime 下載頁
#ifdef __APPLE__
inline constexpr const char *kRuntimeUrl = "https://ndi.link/NDIRedistV6Apple";
#else
inline constexpr const char *kRuntimeUrl = "https://ndi.link/NDIRedistV6";
#endif

// 第一次呼叫時載入並初始化；找不到或載入失敗回傳 nullptr。可以在任何執行緒呼叫。
const NDIlib_v6 *Lib();
bool Available();
std::string LoadError();    // 沒載入時的原因（給記錄檔與巡檢報告）
std::string Version();      // 例：NDI SDK WIN64 ... 6.1.1
std::string LoadedPath();   // 實際載入的檔案

// 區網裡找得到的 NDI 來源名稱（「電腦名稱 (來源名稱)」）。
// 第一次呼叫會在背景開始搜尋，之後持續更新；名單剛開始可能是空的。
std::vector<std::string> Sources();
// 搜尋到的來源位址（「IP:埠」）；還沒找到回傳空字串。直接用位址連線，不必再靠區網廣播找一次
std::string UrlFor(const std::string &name);
// 等到名單裡出現「任何電腦 (outputName)」這個來源，回傳完整名稱；找不到回傳空字串。給巡檢用
std::string WaitForSourceNamed(const std::string &outputName, int timeoutMs);

// 程式結束前呼叫：停止搜尋並釋放 NDI
void Shutdown();

} // namespace meikou::ndi
