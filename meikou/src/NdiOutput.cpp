#include "NdiOutput.hpp"
#include "NdiRuntime.hpp"

#include <media-io/audio-io.h>
#include <media-io/video-io.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace meikou {

namespace {

struct NdiOut {
	obs_output_t *output = nullptr;
	std::string name;

	std::mutex mutex; // 保護 send：OBS 停止資料擷取是非同步的，回呼可能晚一點才停
	NDIlib_send_instance_t send = nullptr;
	const NDIlib_v6 *lib = nullptr;
	int fpsNum = 30, fpsDen = 1;
	std::vector<float> audio;
	std::atomic<uint64_t> videoFrames{0};
};

const char *GetName(void *)
{
	return "NDI 輸出";
}

void Update(void *data, obs_data_t *settings)
{
	auto *o = static_cast<NdiOut *>(data);
	std::lock_guard<std::mutex> lock(o->mutex);
	o->name = obs_data_get_string(settings, "ndi_name");
	if (o->name.empty())
		o->name = "Meikou Live Studio";
}

void *Create(obs_data_t *settings, obs_output_t *output)
{
	auto *o = new NdiOut;
	o->output = output;
	Update(o, settings);
	return o;
}

void DestroySender(NdiOut *o)
{
	std::lock_guard<std::mutex> lock(o->mutex);
	if (o->send && o->lib)
		o->lib->send_destroy(o->send);
	o->send = nullptr;
}

void Destroy(void *data)
{
	auto *o = static_cast<NdiOut *>(data);
	DestroySender(o);
	delete o;
}

bool Start(void *data)
{
	auto *o = static_cast<NdiOut *>(data);
	const NDIlib_v6 *lib = ndi::Lib();
	if (!lib) {
		obs_output_set_last_error(o->output, ndi::LoadError().c_str());
		return false;
	}
	video_t *video = obs_output_video(o->output);
	audio_t *audio = obs_output_audio(o->output);
	if (!video || !audio)
		return false;
	const video_output_info *vi = video_output_get_info(video);
	if (!vi)
		return false;

	struct video_scale_info conv = {};
	conv.format = VIDEO_FORMAT_BGRA;
	conv.width = vi->width;
	conv.height = vi->height;
	conv.colorspace = VIDEO_CS_709;
	conv.range = VIDEO_RANGE_FULL;
	obs_output_set_video_conversion(o->output, &conv);

	struct audio_convert_info ac = {};
	ac.samples_per_sec = 48000;
	ac.format = AUDIO_FORMAT_FLOAT_PLANAR;
	ac.speakers = SPEAKERS_STEREO;
	obs_output_set_audio_conversion(o->output, &ac);

	if (!obs_output_can_begin_data_capture(o->output, 0))
		return false;

	{
		std::lock_guard<std::mutex> lock(o->mutex);
		if (o->send)
			lib->send_destroy(o->send);
		NDIlib_send_create_t sc;
		sc.p_ndi_name = o->name.c_str();
		sc.p_groups = nullptr;
		sc.clock_video = false; // OBS 自己控制節奏
		sc.clock_audio = false;
		o->lib = lib;
		o->send = lib->send_create(&sc);
		o->fpsNum = (int)vi->fps_num;
		o->fpsDen = (int)vi->fps_den;
		o->videoFrames = 0;
		if (!o->send) {
			obs_output_set_last_error(o->output, "NDI 傳送端建立失敗（名稱可能重複）");
			return false;
		}
	}
	blog(LOG_INFO, "[NDI] output '%s' started %ux%u %d/%d", o->name.c_str(), vi->width, vi->height, o->fpsNum,
	     o->fpsDen);
	return obs_output_begin_data_capture(o->output, 0);
}

void Stop(void *data, uint64_t)
{
	auto *o = static_cast<NdiOut *>(data);
	obs_output_end_data_capture(o->output);
	DestroySender(o);
	blog(LOG_INFO, "[NDI] output '%s' stopped", o->name.c_str());
}

void RawVideo(void *data, struct video_data *frame)
{
	auto *o = static_cast<NdiOut *>(data);
	std::lock_guard<std::mutex> lock(o->mutex);
	if (!o->send || !frame || !frame->data[0])
		return;
	const video_output_info *vi = video_output_get_info(obs_output_video(o->output));
	if (!vi)
		return;
	NDIlib_video_frame_v2_t v;
	v.xres = (int)vi->width;
	v.yres = (int)vi->height;
	v.FourCC = NDIlib_FourCC_video_type_BGRX; // 播出畫面不需要透明度，省頻寬
	v.frame_rate_N = o->fpsNum;
	v.frame_rate_D = o->fpsDen;
	v.picture_aspect_ratio = 0.0f; // 依解析度自動
	v.frame_format_type = NDIlib_frame_format_type_progressive;
	v.timecode = NDIlib_send_timecode_synthesize;
	v.p_data = frame->data[0];
	v.line_stride_in_bytes = (int)frame->linesize[0];
	v.p_metadata = nullptr;
	v.timestamp = 0;
	o->lib->send_send_video_v2(o->send, &v);
	o->videoFrames++;
}

void RawAudio(void *data, struct audio_data *frames)
{
	auto *o = static_cast<NdiOut *>(data);
	std::lock_guard<std::mutex> lock(o->mutex);
	if (!o->send || !frames || !frames->frames)
		return;
	const uint32_t n = frames->frames;
	constexpr int kChannels = 2;
	o->audio.resize((size_t)n * kChannels);
	for (int c = 0; c < kChannels; c++) {
		float *dst = o->audio.data() + (size_t)c * n;
		if (frames->data[c])
			std::memcpy(dst, frames->data[c], (size_t)n * sizeof(float));
		else
			std::memset(dst, 0, (size_t)n * sizeof(float));
	}
	NDIlib_audio_frame_v2_t a;
	a.sample_rate = 48000;
	a.no_channels = kChannels;
	a.no_samples = (int)n;
	a.timecode = NDIlib_send_timecode_synthesize;
	a.p_data = o->audio.data();
	a.channel_stride_in_bytes = (int)(n * sizeof(float));
	a.p_metadata = nullptr;
	a.timestamp = 0;
	o->lib->send_send_audio_v2(o->send, &a);
}

} // namespace

void RegisterNdiOutput()
{
	obs_output_info info = {};
	info.id = kNdiOutputId;
	info.flags = OBS_OUTPUT_AV; // 未編碼的原始畫面與聲音
	info.get_name = GetName;
	info.create = Create;
	info.destroy = Destroy;
	info.update = Update;
	info.start = Start;
	info.stop = Stop;
	info.raw_video = RawVideo;
	info.raw_audio = RawAudio;
	obs_register_output(&info);
}

uint64_t NdiOutputFrames(obs_output_t *output)
{
	if (!output)
		return 0;
	const char *id = obs_output_get_id(output);
	if (!id || std::string(id) != kNdiOutputId)
		return 0;
	auto *o = static_cast<NdiOut *>(obs_obj_get_data(output));
	return o ? o->videoFrames.load() : 0;
}

} // namespace meikou
