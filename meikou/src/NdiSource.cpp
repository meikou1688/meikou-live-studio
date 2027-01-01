#include "NdiSource.hpp"
#include "NdiRuntime.hpp"

#include <obs.h>
#include <media-io/video-io.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace meikou {

namespace {

struct NdiSrc {
	obs_source_t *source = nullptr;

	std::mutex mutex;
	std::condition_variable cv;
	std::string name;
	bool lowBandwidth = false;
	uint64_t generation = 0;

	std::thread thread;
	std::atomic<bool> stop{false};
	std::atomic<bool> connected{false};
};

speaker_layout Speakers(int channels)
{
	switch (channels) {
	case 1:
		return SPEAKERS_MONO;
	case 2:
		return SPEAKERS_STEREO;
	case 3:
		return SPEAKERS_2POINT1;
	case 4:
		return SPEAKERS_4POINT0;
	case 5:
		return SPEAKERS_4POINT1;
	case 6:
	case 7:
		return SPEAKERS_5POINT1;
	default:
		return SPEAKERS_7POINT1;
	}
}

int SpeakerCount(speaker_layout s)
{
	return (int)get_audio_channels(s);
}

uint64_t Timestamp(int64_t ndiTimestamp)
{
	// NDI 時間戳記單位是 100 奈秒；影像和聲音用同一個時間基準，OBS 才能對齊
	if (ndiTimestamp == NDIlib_recv_timestamp_undefined || ndiTimestamp <= 0)
		return os_gettime_ns();
	return (uint64_t)ndiTimestamp * 100;
}

void OutputVideo(NdiSrc *s, const NDIlib_video_frame_v2_t &v)
{
	obs_source_frame f = {};
	bool yuv = false;
	switch (v.FourCC) {
	case NDIlib_FourCC_video_type_UYVY:
		f.format = VIDEO_FORMAT_UYVY;
		yuv = true;
		break;
	case NDIlib_FourCC_video_type_BGRA:
		f.format = VIDEO_FORMAT_BGRA;
		break;
	case NDIlib_FourCC_video_type_BGRX:
		f.format = VIDEO_FORMAT_BGRX;
		break;
	case NDIlib_FourCC_video_type_RGBA:
	case NDIlib_FourCC_video_type_RGBX:
		f.format = VIDEO_FORMAT_RGBA;
		break;
	default:
		return; // 我們要求的接收格式只會是上面這幾種
	}
	f.width = (uint32_t)v.xres;
	f.height = (uint32_t)v.yres;
	f.data[0] = v.p_data;
	f.linesize[0] = (uint32_t)v.line_stride_in_bytes;
	f.timestamp = Timestamp(v.timestamp);
	// NDI 規定：720p 以上是 BT.709，標準畫質是 BT.601；YUV 用有限範圍
	const video_colorspace cs = v.yres < 720 ? VIDEO_CS_601 : VIDEO_CS_709;
	const video_range_type range = yuv ? VIDEO_RANGE_PARTIAL : VIDEO_RANGE_FULL;
	f.full_range = range == VIDEO_RANGE_FULL;
	video_format_get_parameters_for_format(cs, range, f.format, f.color_matrix, f.color_range_min,
					       f.color_range_max);
	obs_source_output_video(s->source, &f);
}

void OutputAudio(NdiSrc *s, const NDIlib_audio_frame_v2_t &a)
{
	if (!a.p_data || a.no_samples <= 0 || a.no_channels <= 0)
		return;
	obs_source_audio out = {};
	out.speakers = Speakers(a.no_channels);
	const int ch = std::min(a.no_channels, SpeakerCount(out.speakers));
	for (int i = 0; i < ch && i < MAX_AV_PLANES; i++)
		out.data[i] = reinterpret_cast<const uint8_t *>(a.p_data) + (size_t)i * (size_t)a.channel_stride_in_bytes;
	out.frames = (uint32_t)a.no_samples;
	out.samples_per_sec = (uint32_t)a.sample_rate;
	out.format = AUDIO_FORMAT_FLOAT_PLANAR;
	out.timestamp = Timestamp(a.timestamp);
	obs_source_output_audio(s->source, &out);
}

void ReceiveLoop(NdiSrc *s)
{
	const NDIlib_v6 *lib = ndi::Lib();
	if (!lib)
		return;

	NDIlib_recv_instance_t recv = nullptr;
	uint64_t gen = ~0ull;
	std::string name, url;
	bool low = false;
	uint64_t lastUrlCheck = 0;
	ndi::Sources(); // 確保背景搜尋已經開始，才查得到來源位址

	while (!s->stop) {
		bool changed = false;
		{
			std::unique_lock<std::mutex> lock(s->mutex);
			if (gen != s->generation) {
				gen = s->generation;
				name = s->name;
				low = s->lowBandwidth;
				changed = true;
			}
		}
		// 還沒連上時，每 2 秒看一次搜尋到的位址；位址出現或改變就直接用位址重新連線
		if (!changed && !name.empty() && !s->connected) {
			const uint64_t now = os_gettime_ns();
			if (now - lastUrlCheck > 2000000000ull) {
				lastUrlCheck = now;
				const std::string u = ndi::UrlFor(name);
				if (!u.empty() && u != url)
					changed = true;
			}
		}
		if (changed) {
			url = name.empty() ? std::string() : ndi::UrlFor(name);
			// 先清掉狀態和畫面，再關舊連線：關閉連線可能要花一點時間，
			// 這段時間不能還顯示「已連線」和舊來源的畫面
			s->connected = false;
			obs_source_output_video(s->source, nullptr);
			if (recv) {
				lib->recv_destroy(recv);
				recv = nullptr;
			}
			if (!name.empty()) {
				NDIlib_recv_create_v3_t c;
				c.source_to_connect_to.p_ndi_name = name.c_str();
				c.source_to_connect_to.p_url_address = url.empty() ? nullptr : url.c_str();
				c.color_format = NDIlib_recv_color_format_UYVY_BGRA;
				c.bandwidth = low ? NDIlib_recv_bandwidth_lowest : NDIlib_recv_bandwidth_highest;
				c.allow_video_fields = false;
				c.p_ndi_recv_name = "Meikou Live Studio";
				recv = lib->recv_create_v3(&c);
				blog(recv ? LOG_INFO : LOG_WARNING, "[NDI] receive '%s' (%s): %s", name.c_str(),
				     url.empty() ? "by name" : url.c_str(), recv ? "connecting" : "recv_create failed");
			}
		}
		if (!recv) {
			std::unique_lock<std::mutex> lock(s->mutex);
			s->cv.wait_for(lock, std::chrono::milliseconds(200),
				       [&] { return s->stop.load() || gen != s->generation; });
			continue;
		}

		NDIlib_video_frame_v2_t video;
		NDIlib_audio_frame_v2_t audio;
		switch (lib->recv_capture_v2(recv, &video, &audio, nullptr, 100)) {
		case NDIlib_frame_type_video:
			s->connected = true;
			OutputVideo(s, video);
			lib->recv_free_video_v2(recv, &video);
			break;
		case NDIlib_frame_type_audio:
			s->connected = true;
			OutputAudio(s, audio);
			lib->recv_free_audio_v2(recv, &audio);
			break;
		case NDIlib_frame_type_error:
			s->connected = false;
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			break;
		default:
			break;
		}
	}
	if (recv)
		lib->recv_destroy(recv);
}

const char *GetName(void *)
{
	return "NDI 訊號源";
}

void Update(void *data, obs_data_t *settings)
{
	auto *s = static_cast<NdiSrc *>(data);
	{
		std::lock_guard<std::mutex> lock(s->mutex);
		s->name = obs_data_get_string(settings, "ndi_name");
		s->lowBandwidth = obs_data_get_bool(settings, "low_bandwidth");
		s->generation++;
	}
	s->cv.notify_all();
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	auto *s = new NdiSrc;
	s->source = source;
	Update(s, settings);
	s->thread = std::thread(ReceiveLoop, s);
	return s;
}

void Destroy(void *data)
{
	auto *s = static_cast<NdiSrc *>(data);
	s->stop = true;
	s->cv.notify_all();
	if (s->thread.joinable())
		s->thread.join();
	delete s;
}

bool RefreshClicked(obs_properties_t *, obs_property_t *, void *)
{
	return true; // 重新產生屬性＝重新列出找到的來源
}

obs_properties_t *GetProperties(void *data)
{
	auto *s = static_cast<NdiSrc *>(data);
	obs_properties_t *props = obs_properties_create();

	if (!ndi::Available()) {
		const std::string msg = "這台電腦還沒有安裝 NDI Runtime（官方免費元件），裝好後重新開啟程式就能使用 NDI。\n"
					"下載：" +
					std::string(ndi::kRuntimeUrl);
		obs_properties_add_text(props, "ndi_info", msg.c_str(), OBS_TEXT_INFO);
	}

	obs_property_t *list = obs_properties_add_list(props, "ndi_name", "NDI 來源", OBS_COMBO_TYPE_EDITABLE,
						       OBS_COMBO_FORMAT_STRING);
	std::string current;
	if (s) {
		std::lock_guard<std::mutex> lock(s->mutex);
		current = s->name;
	}
	auto sources = ndi::Sources();
	if (!current.empty() && std::find(sources.begin(), sources.end(), current) == sources.end())
		sources.insert(sources.begin(), current);
	for (const std::string &n : sources)
		obs_property_list_add_string(list, n.c_str(), n.c_str());
	obs_property_set_long_description(list, "同一個區域網路裡的 NDI 來源會自動出現在這裡；也可以直接輸入「電腦名稱 (來源名稱)」。");

	obs_properties_add_button2(props, "refresh", "重新搜尋區網裡的 NDI 來源", RefreshClicked, s);
	obs_properties_add_bool(props, "low_bandwidth", "低頻寬（畫質較低，網路慢或只當預覽時使用）");
	return props;
}

void GetDefaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "ndi_name", "");
	obs_data_set_default_bool(settings, "low_bandwidth", false);
}

} // namespace

void RegisterNdiSource()
{
	obs_source_info info = {};
	info.id = kNdiSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.icon_type = OBS_ICON_TYPE_MEDIA;
	info.get_name = GetName;
	info.create = Create;
	info.destroy = Destroy;
	info.update = Update;
	info.get_properties = GetProperties;
	info.get_defaults = GetDefaults;
	obs_register_source(&info);
}

bool NdiSourceConnected(obs_source_t *source)
{
	if (!source)
		return false;
	const char *id = obs_source_get_unversioned_id(source);
	if (!id || std::string(id) != kNdiSourceId)
		return false;
	auto *s = static_cast<NdiSrc *>(obs_obj_get_data(source));
	return s && s->connected;
}

} // namespace meikou
