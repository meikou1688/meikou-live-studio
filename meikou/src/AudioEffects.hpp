#pragma once

// 聲音效果：每一軌聲音可以加降噪、噪音門、增益、壓縮器、限制器，以及聲音延遲。
// 用 OBS 內建的音訊濾鏡（obs-filters），Windows 與 macOS 共用同一份程式。
// 濾鏡名稱固定（「meikou:…」），順序固定：降噪 → 噪音門 → 增益 → 壓縮器 → 限制器。

#include <obs.h>

#include <array>

namespace meikou::fx {

enum class Audio { Denoise = 0, Gate, Gain, Compressor, Limiter, Count };

struct AudioInfo {
	const char *key;      // 專案存檔用
	const char *filterId; // OBS 濾鏡 id
	const char *name;     // 濾鏡名稱（固定）
	const char *label;    // 介面文字
};

const AudioInfo &Info(Audio kind);
constexpr std::array<Audio, 5> kAllAudio = {Audio::Denoise, Audio::Gate, Audio::Gain, Audio::Compressor,
					     Audio::Limiter};

bool Enabled(obs_source_t *source, Audio kind);
// 目前設定（含預設值）。回傳的 obs_data_t 要 obs_data_release
obs_data_t *Settings(obs_source_t *source, Audio kind);
// 開或關一個效果，並更新設定（settings 可以是 nullptr＝不改設定）。需要時自動建立濾鏡並排好順序
void Set(obs_source_t *source, Audio kind, bool enabled, obs_data_t *settings = nullptr);
bool AnyAudioActive(obs_source_t *source);

// 聲音延遲（毫秒，可以是負的；OBS 允許 -950 ～ 20000）
int SyncOffsetMs(obs_source_t *source);
void SetSyncOffsetMs(obs_source_t *source, int ms);

// 一鍵套用「人聲（麥克風）」建議設定：降噪＋噪音門＋壓縮器＋限制器
void ApplyVoicePreset(obs_source_t *source);

// 專案存檔：寫進／讀回 input 的 obs_data（欄位 audio_fx、sync_offset_ms）
void SaveAudio(obs_source_t *source, obs_data_t *into);
void LoadAudio(obs_source_t *source, obs_data_t *from);

} // namespace meikou::fx
