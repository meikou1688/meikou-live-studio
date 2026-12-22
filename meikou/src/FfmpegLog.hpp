#pragma once

// 把 FFmpeg（解碼器、SRT、MPEG-TS）的警告與錯誤寫進 Meikou 的紀錄檔。
// OBS 預設把這些印到看不到的主控台；手機畫面花掉時，紀錄裡要看得到「解碼錯誤」「封包不完整」等訊息，
// 「匯出問題報告」才有用。不用連結 FFmpeg：執行時從已載入的 avutil 找 av_log_set_callback。
namespace meikou {

// 安裝；找不到 avutil 時回傳 false（不影響其他功能）
bool InstallFfmpegLogCapture();
// OBS 開始 SRT／MPEG-TS 推流時會換成它自己的記錄函式（只記除錯層級），主視窗每秒呼叫一次掛回來
void KeepFfmpegLogCapture();
// 巡檢用：透過 FFmpeg 的 av_log 送一行錯誤，確認有被收進紀錄
bool FfmpegLogCaptureWorks();
// 目前為止收到的 FFmpeg 警告／錯誤行數
long long FfmpegLogLines();

} // namespace meikou
