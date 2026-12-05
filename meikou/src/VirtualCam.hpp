#pragma once

// 內建虛擬攝影機「Meikou Virtual Camera」（只有 Windows）：
// 把播出畫面當成一台攝影機，Zoom、Google Meet、WebEx 等會議軟體可以直接選。
// 用 OBS 的 virtualcam（DirectShow 濾鏡）；第一次要用系統管理員身分註冊一次（Windows 會跳出允許視窗）。
// macOS 需要付費 Apple 開發者簽章的系統延伸，免費做不到，Mac 請用會議模式的 NDI 做法。

#include <obs.h>

#include <string>

namespace meikou::vcam {

// 跟 CI 編譯時的 -DVIRTUALCAM_GUID 一樣（.github/workflows/build.yml）
inline constexpr const char *kGuid = "D0B19391-1678-4BD8-8E59-B737BD5EFFEC";
inline constexpr const char *kDeviceName = "Meikou Virtual Camera";

// 我們自己的輸出（跟 OBS 的 virtualcam_output 一樣把畫面寫進共用記憶體）。
// 不用 OBS 的：OBS 的輸出只有「程式啟動時已經註冊」才會出現，第一次安裝後要重開程式。
inline constexpr const char *kOutputId = "meikou_virtualcam_output";
void RegisterOutput();     // Engine 啟動時呼叫（只有 Windows 會註冊）

bool Supported();          // 這個平台、這份程式有沒有虛擬攝影機元件
std::string ModulePath();  // obs-virtualcam-module64.dll 的位置；找不到回傳空字串
bool Installed();          // 已經註冊到 Windows，而且指向現在這份程式的檔案
// 註冊或移除（會跳出 Windows 的系統管理員允許視窗；使用者按「否」就回傳 false）
bool Install(bool install, std::string &error, int timeoutMs = 120000);
// 像會議軟體一樣列出 Windows 的攝影機（DirectShow）：清單裡有 Meikou Virtual Camera 就回傳 true。
// names 會填入看到的所有攝影機名稱（用「、」分隔），方便在畫面或紀錄裡說明。
bool ListedAsCamera(std::string &names);

} // namespace meikou::vcam
