#pragma once

// 畫面效果：每個訊號源可以加裁切、綠幕去背、色彩校正、LUT 套色、銳化、畫面延遲。
// 用 OBS 內建的影像濾鏡（obs-filters），Windows 與 macOS 共用同一份程式。
// 濾鏡名稱固定（「meikou:v-…」），處理順序固定：裁切 → 去背 → 色彩 → LUT → 銳化 → 延遲。

#include <obs.h>

#include <array>
#include <string>
#include <vector>

namespace meikou::fx {

enum class Video { Crop = 0, ChromaKey, Color, Lut, Sharpen, Delay, Count };

struct VideoInfo {
	const char *key;   // 專案存檔用
	const char *name;  // 濾鏡名稱（固定）
	const char *label; // 介面文字
};

const VideoInfo &Info(Video kind);
// 這個訊號源要用的 OBS 濾鏡 id（畫面延遲依訊號源種類用 async_delay_filter 或 gpu_delay）
std::string FilterId(obs_source_t *source, Video kind);
constexpr std::array<Video, 6> kAllVideo = {Video::Crop, Video::ChromaKey, Video::Color,
					     Video::Lut,  Video::Sharpen,   Video::Delay};

bool Enabled(obs_source_t *source, Video kind);
obs_data_t *Settings(obs_source_t *source, Video kind); // 要 obs_data_release
void Set(obs_source_t *source, Video kind, bool enabled, obs_data_t *settings = nullptr);
bool AnyVideoActive(obs_source_t *source);

// OBS 附的 LUT 檔（obs-filters/LUTs），給選單用：顯示名稱與完整路徑
struct LutFile {
	std::string name;
	std::string path;
};
std::vector<LutFile> BundledLuts();

void SaveVideo(obs_source_t *source, obs_data_t *into);
void LoadVideo(obs_source_t *source, obs_data_t *from);

} // namespace meikou::fx
