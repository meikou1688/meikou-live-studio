#include "VideoEffects.hpp"

#include <util/platform.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace meikou::fx {

namespace {

const VideoInfo kInfo[] = {
	{"crop", "meikou:v-crop", "裁切"},
	{"chroma", "meikou:v-chroma", "綠幕去背"},
	{"color", "meikou:v-color", "色彩校正"},
	{"lut", "meikou:v-lut", "LUT 套色"},
	{"sharpen", "meikou:v-sharpen", "銳化"},
	{"delay", "meikou:v-delay", "畫面延遲"},
};

obs_source_t *Find(obs_source_t *source, Video kind) // 有參照，要 release
{
	return source ? obs_source_get_filter_by_name(source, Info(kind).name) : nullptr;
}

// libobs 的濾鏡陣列是「最後一個最先處理」：最先處理的裁切要排在最後，所以從延遲往回放到 0、1、2…
void Reorder(obs_source_t *source)
{
	size_t index = 0;
	for (auto it = kAllVideo.rbegin(); it != kAllVideo.rend(); ++it) {
		obs_source_t *f = Find(source, *it);
		if (!f)
			continue;
		obs_source_filter_set_index(source, f, index++);
		obs_source_release(f);
	}
}

} // namespace

const VideoInfo &Info(Video kind)
{
	return kInfo[(int)kind];
}

std::string FilterId(obs_source_t *source, Video kind)
{
	switch (kind) {
	case Video::Crop:
		return "crop_filter";
	case Video::ChromaKey:
		return "chroma_key_filter_v2";
	case Video::Color:
		return "color_filter_v2";
	case Video::Lut:
		return "clut_filter";
	case Video::Sharpen:
		return "sharpness_filter_v2";
	case Video::Delay:
		return source && (obs_source_get_output_flags(source) & OBS_SOURCE_ASYNC) ? "async_delay_filter"
											  : "gpu_delay";
	default:
		return std::string();
	}
}

bool Enabled(obs_source_t *source, Video kind)
{
	obs_source_t *f = Find(source, kind);
	if (!f)
		return false;
	const bool on = obs_source_enabled(f);
	obs_source_release(f);
	return on;
}

obs_data_t *Settings(obs_source_t *source, Video kind)
{
	if (obs_source_t *f = Find(source, kind)) {
		obs_data_t *s = obs_source_get_settings(f);
		obs_source_release(f);
		return s;
	}
	obs_data_t *s = obs_data_create();
	if (obs_data_t *defaults = obs_get_source_defaults(FilterId(source, kind).c_str())) {
		obs_data_apply(s, defaults);
		obs_data_release(defaults);
	}
	return s;
}

void Set(obs_source_t *source, Video kind, bool enabled, obs_data_t *settings)
{
	if (!source)
		return;
	obs_source_t *f = Find(source, kind);
	if (!f) {
		if (!enabled && !settings)
			return;
		f = obs_source_create_private(FilterId(source, kind).c_str(), Info(kind).name, settings);
		if (!f) {
			blog(LOG_WARNING, "[fx] cannot create %s", FilterId(source, kind).c_str());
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

bool AnyVideoActive(obs_source_t *source)
{
	for (Video k : kAllVideo)
		if (Enabled(source, k))
			return true;
	return false;
}

std::vector<LutFile> BundledLuts()
{
	std::vector<LutFile> out;
	obs_module_t *mod = obs_get_module("obs-filters");
	char *dir = mod ? obs_find_module_file(mod, "LUTs") : nullptr;
	if (!dir)
		return out;
	if (os_dir_t *d = os_opendir(dir)) {
		while (struct os_dirent *e = os_readdir(d)) {
			if (e->directory)
				continue;
			const std::string n = e->d_name;
			const auto dot = n.rfind('.');
			if (dot == std::string::npos)
				continue;
			std::string ext = n.substr(dot + 1);
			std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
			if (ext != "png" && ext != "cube")
				continue;
			out.push_back({n.substr(0, dot), std::string(dir) + "/" + n});
		}
		os_closedir(d);
	}
	bfree(dir);
	std::sort(out.begin(), out.end(), [](const LutFile &a, const LutFile &b) { return a.name < b.name; });
	return out;
}

void SaveVideo(obs_source_t *source, obs_data_t *into)
{
	obs_data_array_t *arr = obs_data_array_create();
	for (Video k : kAllVideo) {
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
	obs_data_set_array(into, "video_fx", arr);
	obs_data_array_release(arr);
}

void LoadVideo(obs_source_t *source, obs_data_t *from)
{
	if (!source || !from)
		return;
	obs_data_array_t *arr = obs_data_get_array(from, "video_fx");
	if (!arr)
		return;
	for (size_t i = 0; i < obs_data_array_count(arr); i++) {
		obs_data_t *item = obs_data_array_item(arr, i);
		const char *key = obs_data_get_string(item, "kind");
		for (Video k : kAllVideo) {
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

} // namespace meikou::fx
