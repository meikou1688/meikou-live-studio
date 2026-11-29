#include "AudioEffects.hpp"

#include <algorithm>
#include <cstring>

namespace meikou::fx {

namespace {

const AudioInfo kInfo[] = {
	{"denoise", "noise_suppress_filter_v2", "meikou:denoise", "降噪"},
	{"gate", "noise_gate_filter", "meikou:gate", "噪音門"},
	{"gain", "gain_filter", "meikou:gain", "增益"},
	{"compressor", "compressor_filter", "meikou:compressor", "壓縮器"},
	{"limiter", "limiter_filter", "meikou:limiter", "限制器"},
};

obs_source_t *Find(obs_source_t *source, Audio kind) // 有參照，要 release
{
	if (!source)
		return nullptr;
	return obs_source_get_filter_by_name(source, Info(kind).name);
}

// 依固定順序排好我們的濾鏡（使用者用其他工具加的濾鏡不動）。
// libobs 的濾鏡陣列是「最後一個最先處理」，所以最先處理的降噪要排在最後：從限制器往回放到 0、1、2…
void Reorder(obs_source_t *source)
{
	size_t index = 0;
	for (auto it = kAllAudio.rbegin(); it != kAllAudio.rend(); ++it) {
		obs_source_t *f = Find(source, *it);
		if (!f)
			continue;
		obs_source_filter_set_index(source, f, index++);
		obs_source_release(f);
	}
}

} // namespace

const AudioInfo &Info(Audio kind)
{
	return kInfo[(int)kind];
}

bool Enabled(obs_source_t *source, Audio kind)
{
	obs_source_t *f = Find(source, kind);
	if (!f)
		return false;
	const bool on = obs_source_enabled(f);
	obs_source_release(f);
	return on;
}

obs_data_t *Settings(obs_source_t *source, Audio kind)
{
	obs_source_t *f = Find(source, kind);
	if (f) {
		obs_data_t *s = obs_source_get_settings(f);
		obs_source_release(f);
		return s;
	}
	obs_data_t *defaults = obs_get_source_defaults(Info(kind).filterId);
	obs_data_t *s = obs_data_create();
	if (defaults) {
		obs_data_apply(s, defaults);
		obs_data_release(defaults);
	}
	return s;
}

void Set(obs_source_t *source, Audio kind, bool enabled, obs_data_t *settings)
{
	if (!source)
		return;
	obs_source_t *f = Find(source, kind);
	if (!f) {
		if (!enabled && !settings)
			return; // 沒有這個效果也不需要開：不用建立
		f = obs_source_create_private(Info(kind).filterId, Info(kind).name, settings);
		if (!f) {
			blog(LOG_WARNING, "[fx] cannot create %s", Info(kind).filterId);
			return;
		}
		obs_source_filter_add(source, f);
		Reorder(source);
	} else if (settings) {
		obs_source_update(f, settings);
	}
	obs_source_set_enabled(f, enabled);
	obs_source_release(f);
}

bool AnyAudioActive(obs_source_t *source)
{
	for (Audio k : kAllAudio)
		if (Enabled(source, k))
			return true;
	return SyncOffsetMs(source) != 0;
}

int SyncOffsetMs(obs_source_t *source)
{
	return source ? (int)(obs_source_get_sync_offset(source) / 1000000) : 0;
}

void SetSyncOffsetMs(obs_source_t *source, int ms)
{
	if (source)
		obs_source_set_sync_offset(source, (int64_t)std::clamp(ms, -950, 20000) * 1000000);
}

void ApplyVoicePreset(obs_source_t *source)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "method", "rnnoise");
	Set(source, Audio::Denoise, true, s);
	obs_data_release(s);

	s = obs_data_create();
	obs_data_set_double(s, "open_threshold", -26.0);
	obs_data_set_double(s, "close_threshold", -32.0);
	Set(source, Audio::Gate, true, s);
	obs_data_release(s);

	s = obs_data_create();
	obs_data_set_double(s, "ratio", 4.0);
	obs_data_set_double(s, "threshold", -18.0);
	obs_data_set_double(s, "output_gain", 0.0);
	Set(source, Audio::Compressor, true, s);
	obs_data_release(s);

	s = obs_data_create();
	obs_data_set_double(s, "threshold", -3.0);
	Set(source, Audio::Limiter, true, s);
	obs_data_release(s);
}

void SaveAudio(obs_source_t *source, obs_data_t *into)
{
	obs_data_array_t *arr = obs_data_array_create();
	for (Audio k : kAllAudio) {
		obs_source_t *f = Find(source, k);
		if (!f)
			continue;
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "kind", Info(k).key);
		obs_data_set_bool(item, "enabled", obs_source_enabled(f));
		obs_data_t *s = obs_source_get_settings(f);
		obs_data_set_obj(item, "settings", s);
		obs_data_release(s);
		obs_data_array_push_back(arr, item);
		obs_data_release(item);
		obs_source_release(f);
	}
	obs_data_set_array(into, "audio_fx", arr);
	obs_data_array_release(arr);
	obs_data_set_int(into, "sync_offset_ms", SyncOffsetMs(source));
}

void LoadAudio(obs_source_t *source, obs_data_t *from)
{
	if (!source || !from)
		return;
	if (obs_data_array_t *arr = obs_data_get_array(from, "audio_fx")) {
		for (size_t i = 0; i < obs_data_array_count(arr); i++) {
			obs_data_t *item = obs_data_array_item(arr, i);
			const char *key = obs_data_get_string(item, "kind");
			for (Audio k : kAllAudio) {
				if (std::strcmp(key, Info(k).key) != 0)
					continue;
				obs_data_t *s = obs_data_get_obj(item, "settings");
				obs_data_t *settings = s ? s : obs_data_create();
				Set(source, k, obs_data_get_bool(item, "enabled"), settings);
				obs_data_release(settings);
			}
			obs_data_release(item);
		}
		obs_data_array_release(arr);
	}
	SetSyncOffsetMs(source, (int)obs_data_get_int(from, "sync_offset_ms"));
}

} // namespace meikou::fx
