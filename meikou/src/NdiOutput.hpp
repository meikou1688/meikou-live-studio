#pragma once

#include <obs.h>

#include <cstdint>

namespace meikou {

// 程式內建的 libobs 輸出「meikou_ndi_output」：把播出畫面（PGM）與聲音用 NDI 送到區網。
inline constexpr const char *kNdiOutputId = "meikou_ndi_output";

void RegisterNdiOutput();
uint64_t NdiOutputFrames(obs_output_t *output); // 已送出的畫面張數（巡檢用）

} // namespace meikou
