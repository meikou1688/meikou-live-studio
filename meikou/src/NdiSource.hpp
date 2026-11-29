#pragma once

#include <obs.h>

namespace meikou {

// 程式內建的 libobs 來源「meikou_ndi_source」：接收區網裡的 NDI 影像與聲音。
// 需要使用者安裝 NDI Runtime；沒裝時來源是黑的，屬性視窗會顯示下載說明。
inline constexpr const char *kNdiSourceId = "meikou_ndi_source";

void RegisterNdiSource();
bool NdiSourceConnected(obs_source_t *source); // 已經收到 NDI 畫面或聲音

} // namespace meikou
