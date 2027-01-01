#include "Engine.hpp"

#include "AudioEffects.hpp"
#include "FfmpegLog.hpp"
#include "VideoEffects.hpp"
#include "VirtualCam.hpp"
#include "GraphicSource.hpp"
#include "NdiOutput.hpp"
#include "NdiRuntime.hpp"
#include "NdiSource.hpp"
#include "Platform.hpp"

#include <graphics/matrix4.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <cstring>
#include <functional>
#include <cmath>
#include <chrono>
#include <cstring>
#include <ctime>

namespace meikou {

// OBS 31 起場景要放在「畫布」上；建在主畫布（內部名稱唯一，不會出現在任何清單）
obs_scene_t *CreateCanvasScene(const std::string &name)
{
	obs_canvas_t *main = obs_get_main_canvas();
	obs_scene_t *scene = main ? obs_canvas_scene_create(main, name.c_str()) : nullptr;
	obs_canvas_release(main);
	return scene;
}

// 釋放場景前先從畫布移除：OBS 關閉時會先釋放畫布，背景執行緒才銷毀場景，
// 不先移除的話場景會碰到已經釋放的畫布而當機。
// 用 obs_source_remove 而不是 obs_canvas_scene_remove：前者同一個來源只會移除一次
// （source->removed）。刪除場景時 RemoveInput 已經先 obs_source_remove 過同一個來源，
// 再呼叫 obs_canvas_scene_remove 會把畫布持有的參照多釋放一次。
void ReleaseCanvasScene(obs_scene_t *scene)
{
	if (!scene)
		return;
	obs_source_remove(obs_scene_get_source(scene));
	obs_scene_release(scene);
}



namespace {

const char *kSafeModules[] = {
	"image-source",  "obs-ffmpeg",  "obs-filters",   "obs-outputs", "obs-transitions", "obs-x264",
	"obs-nvenc",     "obs-qsv11",   "rtmp-services", "obs-text",    "text-freetype2",  "win-capture",
	"win-dshow",     "win-wasapi",  "obs-webrtc",    "nv-filters",  "decklink",        "vlc-video",
	"coreaudio-encoder", "obs-libfdk", "mac-capture", "mac-avcapture", "mac-videotoolbox", "mac-syphon",
	"linux-capture", "linux-pulseaudio", "linux-v4l2", "linux-pipewire", "obs-vst",
};

const char *kEncoderPreference[] = {
	"obs_nvenc_h264_tex", "jim_nvenc", "obs_qsv11_v2", "obs_qsv11", "h264_texture_amf",
	"com.apple.videotoolbox.videoencoder.ave.avc", "com.apple.videotoolbox.videoencoder.h264.gva", "obs_x264",
};

constexpr uint32_t kOverlayChannel = 10;

// 推流斷線後的重試：第一次等 2 秒，之後 libobs 每次乘 1.5 倍，最多等 10 秒（OBS 原本會一路加到 15 分鐘，
// 由 tools/patch-obs.py 改成 10 秒）。網路斷很久再恢復，也能在十幾秒內接回來；約一小時都連不上才放棄。
constexpr int kReconnectSec = 2;
constexpr int kReconnectTries = 360;

int PreferenceIndex(const std::string &id)
{
	for (size_t i = 0; i < sizeof(kEncoderPreference) / sizeof(kEncoderPreference[0]); i++)
		if (id == kEncoderPreference[i])
			return (int)i;
	return 100;
}

// 介面用 0xAARRGGBB；libobs 的色彩來源用 0xAABBGGRR
std::string StopMessage(int code, const char *lastError)
{
	std::string msg;
	switch (code) {
	case OBS_OUTPUT_SUCCESS:
		msg = "已停止";
		break;
	case OBS_OUTPUT_BAD_PATH:
		msg = "伺服器網址、串流金鑰或錄影路徑不正確";
		break;
	case OBS_OUTPUT_CONNECT_FAILED:
		msg = "連不上伺服器，請檢查網路或伺服器網址";
		break;
	case OBS_OUTPUT_INVALID_STREAM:
		msg = "平台拒絕連線，請檢查串流金鑰";
		break;
	case OBS_OUTPUT_DISCONNECTED:
		msg = "連線中斷，自動重連失敗";
		break;
	case OBS_OUTPUT_UNSUPPORTED:
		msg = "編碼器或格式不被支援";
		break;
	case OBS_OUTPUT_NO_SPACE:
		msg = "磁碟空間不足";
		break;
	case OBS_OUTPUT_ENCODE_ERROR:
		msg = "編碼器發生錯誤，請改用其他編碼器";
		break;
	default:
		msg = "發生錯誤（代碼 " + std::to_string(code) + "）";
		break;
	}
	if (lastError && *lastError) {
		msg += "：";
		msg += lastError;
	}
	return msg;
}

bool Contains(const std::string &s, const char *part)
{
	return s.find(part) != std::string::npos;
}

// 編碼器屬於哪一家的硬體；0 = 軟體編碼
int EncoderFamily(const std::string &id)
{
	if (Contains(id, "nvenc"))
		return 1;
	if (id.rfind("obs_qsv11", 0) == 0)
		return 2;
	if (Contains(id, "_amf"))
		return 3;
	if (id.rfind("com.apple.", 0) == 0 && (Contains(id, ".ave.") || Contains(id, ".gva")))
		return 4;
	return 0;
}

void ApplyEncoderSettings(obs_data_t *s, const std::string &id, const EncodeConfig &cfg, const char *profile)
{
	obs_data_set_string(s, "rate_control", "CBR");
	obs_data_set_int(s, "bitrate", cfg.videoKbps);
	obs_data_set_int(s, "keyint_sec", 2);
	obs_data_set_string(s, "profile", profile);

	if (id == "obs_x264") {
		obs_data_set_string(s, "preset", "veryfast");
		if (cfg.lowLatency)
			obs_data_set_string(s, "tune", "zerolatency");
	} else if (EncoderFamily(id) == 1) {
		obs_data_set_string(s, "preset", "p5");
		obs_data_set_string(s, "preset2", "p5");
		obs_data_set_string(s, "tune", cfg.lowLatency ? "ll" : "hq");
		obs_data_set_string(s, "multipass", cfg.lowLatency ? "disabled" : "qres");
		obs_data_set_int(s, "bf", cfg.lowLatency ? 0 : 2);
		obs_data_set_bool(s, "psycho_aq", true);
		obs_data_set_bool(s, "lookahead", false);
	} else if (EncoderFamily(id) == 2) {
		obs_data_set_string(s, "latency", cfg.lowLatency ? "ultra-low" : "normal");
		// 這三家的 B 幀預設是開的：低延遲（WebRTC 一定要）時要明確關掉
		if (cfg.lowLatency)
			obs_data_set_int(s, "bframes", 0);
	} else if (EncoderFamily(id) == 3) {
		obs_data_set_string(s, "preset", "quality");
		if (cfg.lowLatency)
			obs_data_set_int(s, "bf", 0);
	} else if (EncoderFamily(id) == 4) {
		obs_data_set_bool(s, "bframes", !cfg.lowLatency);
	}
}

void FitToCanvas(obs_sceneitem_t *item)
{
	struct obs_video_info ovi;
	obs_get_video_info(&ovi);
	struct vec2 bounds, pos;
	vec2_set(&bounds, (float)ovi.base_width, (float)ovi.base_height);
	vec2_set(&pos, 0.0f, 0.0f);
	obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
	obs_sceneitem_set_bounds(item, &bounds);
	obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
	obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
	obs_sceneitem_set_pos(item, &pos);
}

// 把圖層放在指定的方框裡（等比例縮放、置中），以左上角為基準
void SetLayerBox(obs_sceneitem_t *item, float x, float y, float w, float h)
{
	struct vec2 bounds, pos, one;
	vec2_set(&bounds, std::max(w, 8.0f), std::max(h, 8.0f));
	vec2_set(&pos, x, y);
	vec2_set(&one, 1.0f, 1.0f);
	obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
	obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
	obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
	obs_sceneitem_set_scale(item, &one);
	obs_sceneitem_set_bounds(item, &bounds);
	obs_sceneitem_set_pos(item, &pos);
}

CanvasRect ItemRect(obs_sceneitem_t *item)
{
	struct matrix4 box;
	obs_sceneitem_get_box_transform(item, &box);
	struct vec3 a, b;
	vec3_set(&a, 0.0f, 0.0f, 0.0f);
	vec3_set(&b, 1.0f, 1.0f, 0.0f);
	vec3_transform(&a, &a, &box);
	vec3_transform(&b, &b, &box);
	CanvasRect r;
	r.x0 = std::min(a.x, b.x);
	r.x1 = std::max(a.x, b.x);
	r.y0 = std::min(a.y, b.y);
	r.y1 = std::max(a.y, b.y);
	return r;
}

std::vector<obs_sceneitem_t *> SceneItems(obs_scene_t *scene)
{
	std::vector<obs_sceneitem_t *> list; // 由下到上
	if (!scene)
		return list;
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			static_cast<std::vector<obs_sceneitem_t *> *>(param)->push_back(item);
			return true;
		},
		&list);
	return list;
}

// 場景裡的疊加素材：顯示／隱藏時淡入淡出 0.3 秒
void AddLayerFade(obs_sceneitem_t *item)
{
	for (bool show : {true, false}) {
		obs_source_t *fade = obs_source_create_private("fade_transition", "layer fade", nullptr);
		if (fade) {
			obs_sceneitem_set_transition(item, show, fade);
			obs_sceneitem_set_transition_duration(item, show, 300);
			obs_source_release(fade);
		}
	}
}

} // namespace

Engine::~Engine()
{
	Shutdown();
}

std::string Engine::NewUid(const char *prefix)
{
	auto now = std::chrono::system_clock::now().time_since_epoch();
	long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
	return std::string(prefix) + "-" + std::to_string(ms) + "-" + std::to_string(++uidCounter_);
}

bool Engine::Startup(const std::string &configDir, int fpsNum, int fpsDen, std::string &error)
{
	if (started_)
		return true;

	std::string moduleConfig = configDir + "/plugin_config";
	if (!obs_startup("zh-TW", moduleConfig.c_str(), nullptr)) {
		error = "libobs 啟動失敗";
		return false;
	}
	RegisterGraphicSource();
	RegisterNdiSource();
	RegisterNdiOutput();
	vcam::RegisterOutput();
	started_ = true;
	blog(LOG_INFO, "Meikou Live Studio %s, libobs %s", MEIKOU_VERSION, obs_get_version_string());

	struct obs_audio_info ai = {};
	ai.samples_per_sec = 48000;
	ai.speakers = SPEAKERS_STEREO;
	if (!obs_reset_audio(&ai)) {
		error = "音訊引擎初始化失敗";
		return false;
	}
	if (!ResetVideo(fpsNum, fpsDen, error))
		return false;

	for (const char *m : kSafeModules)
		obs_add_safe_module(m);
	if (!obs_load_core_modules())
		blog(LOG_WARNING, "Some core modules failed to load");
	obs_log_loaded_modules();
	obs_post_load_modules();
	InstallFfmpegLogCapture(); // 解碼錯誤（手機畫面花掉）寫進紀錄

	obs_set_audio_monitoring_device("Default", "default");

	black_ = CreateCanvasScene("Meikou Black");
	transition_ = obs_source_create_private(transitionType_.c_str(), "Meikou Transition", nullptr);
	if (!transition_) {
		transitionType_ = "cut_transition";
		transition_ = obs_source_create_private(transitionType_.c_str(), "Meikou Transition", nullptr);
	}
	obs_transition_set(transition_, obs_scene_get_source(black_));
	obs_set_output_source(0, transition_);

	pvwOverlay_ = CreateCanvasScene("Meikou PVW Overlay");
	pgmOverlay_ = CreateCanvasScene("Meikou PGM Overlay");
	obs_set_output_source(kOverlayChannel, obs_scene_get_source(pgmOverlay_));
	// 預覽疊加場景不在輸出上，手動標成「顯示中」讓內容持續更新
	obs_source_inc_showing(obs_scene_get_source(pvwOverlay_));

	cpu_ = os_cpu_usage_info_start();
	return true;
}

bool Engine::ResetVideo(int fpsNum, int fpsDen, std::string &error)
{
	if (OutputsActive()) {
		error = "推流、錄影或精彩重播開啟時不能變更幀率";
		return false;
	}
	// NDI 輸出、虛擬攝影機開著時先暫停，換好幀率再自動接上
	const bool ndiWasOn = NdiOutputActive();
	if (ndiWasOn)
		StopNdiOutputNow();
	const bool vcamWasOn = VirtualCamActive();
	if (vcamWasOn)
		StopVirtualCam();

	struct obs_video_info ovi = {};
	ovi.graphics_module = platform::kGraphicsModule;
	ovi.fps_num = (uint32_t)fpsNum;
	ovi.fps_den = (uint32_t)fpsDen;
	ovi.base_width = 1920;
	ovi.base_height = 1080;
	ovi.output_width = 1920;
	ovi.output_height = 1080;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.adapter = adapter_;
	ovi.gpu_conversion = true;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.scale_type = OBS_SCALE_BICUBIC;

	int rv = obs_reset_video(&ovi);
	if (rv != OBS_VIDEO_SUCCESS) {
		if (rv == OBS_VIDEO_NOT_SUPPORTED)
			error = "顯示卡不支援所需的繪圖功能，請更新顯示卡驅動程式";
		else if (rv == OBS_VIDEO_CURRENTLY_ACTIVE)
			error = "推流或錄影中不能變更幀率";
		else
			error = "畫面引擎初始化失敗（代碼 " + std::to_string(rv) + "）";
		if (ndiWasOn) {
			std::string ignored;
			StartNdiOutput(ndiName_, ignored);
		}
		if (vcamWasOn) {
			std::string ignored;
			StartVirtualCam(ignored);
		}
		return false;
	}
	blog(LOG_INFO, "Video reset: 1920x1080 @ %d/%d", fpsNum, fpsDen);
	if (ndiWasOn) {
		std::string ndiErr;
		if (!StartNdiOutput(ndiName_, ndiErr))
			blog(LOG_WARNING, "[NDI] restart after video reset failed: %s", ndiErr.c_str());
	}
	if (vcamWasOn) {
		std::string vErr;
		if (!StartVirtualCam(vErr))
			blog(LOG_WARNING, "[vcam] restart after video reset failed: %s", vErr.c_str());
	}
	return true;
}

void Engine::Shutdown()
{
	if (!started_)
		return;

	StopNdiOutputNow();
	StopVirtualCam();
	StopReplayBuffer();
	for (auto &t : targets_) {
		if (t.output && obs_output_active(t.output))
			obs_output_force_stop(t.output);
		ReleaseTarget(t);
	}
	if (recordOutput_) {
		if (obs_output_active(recordOutput_))
			obs_output_force_stop(recordOutput_);
		obs_output_release(recordOutput_);
		recordOutput_ = nullptr;
	}
	if (videoEncoder_) {
		obs_encoder_release(videoEncoder_);
		videoEncoder_ = nullptr;
	}
	if (audioEncoder_) {
		obs_encoder_release(audioEncoder_);
		audioEncoder_ = nullptr;
	}
	if (opusEncoder_) {
		obs_encoder_release(opusEncoder_);
		opusEncoder_ = nullptr;
	}

	ReleaseBackup();
	for (uint32_t i = 0; i < MAX_CHANNELS; i++)
		obs_set_output_source(i, nullptr);

	{
		std::lock_guard<std::mutex> lock(previewMutex_);
		pvw_ = nullptr;
		selection_ = EditTarget();
	}
	pgm_ = nullptr;

	std::vector<std::unique_ptr<Overlay>> ovs;
	{
		std::lock_guard<std::mutex> lock(previewMutex_);
		ovs.swap(overlays_);
	}
	for (auto &ov : ovs) {
		if (ov->source)
			obs_source_release(ov->source);
		if (ov->t1)
			obs_source_release(ov->t1);
		if (ov->t2)
			obs_source_release(ov->t2);
		if (ov->bar)
			obs_source_release(ov->bar);
	}

	for (auto &in : inputs_) {
		if (in->wrap)
			ReleaseCanvasScene(in->wrap);
		if (in->source)
			obs_source_release(in->source);
	}
	inputs_.clear();

	if (pvwOverlay_) {
		obs_source_dec_showing(obs_scene_get_source(pvwOverlay_));
		ReleaseCanvasScene(pvwOverlay_);
		pvwOverlay_ = nullptr;
	}
	if (pgmOverlay_) {
		ReleaseCanvasScene(pgmOverlay_);
		pgmOverlay_ = nullptr;
	}
	if (transition_) {
		obs_source_release(transition_);
		transition_ = nullptr;
	}
	if (black_) {
		ReleaseCanvasScene(black_);
		black_ = nullptr;
	}
	if (cpu_) {
		os_cpu_usage_info_destroy(cpu_);
		cpu_ = nullptr;
	}

	obs_shutdown();
	ndi::Shutdown(); // 所有 NDI 來源與輸出都已經釋放
	started_ = false;
}

bool Engine::StartNdiOutput(const std::string &name, std::string &error)
{
	if (!started_) {
		error = "引擎還沒啟動";
		return false;
	}
	if (!ndi::Available()) {
		error = ndi::LoadError();
		return false;
	}
	const std::string useName = name.empty() ? std::string("Meikou Live Studio") : name;
	if (ndiOutput_ && obs_output_active(ndiOutput_) && useName == ndiName_)
		return true;
	StopNdiOutputNow();
	ndiName_ = useName;

	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "ndi_name", ndiName_.c_str());
	ndiOutput_ = obs_output_create(kNdiOutputId, "Meikou NDI", s, nullptr);
	obs_data_release(s);
	if (!ndiOutput_) {
		error = "無法建立 NDI 輸出";
		return false;
	}
	obs_output_set_media(ndiOutput_, obs_get_video(), obs_get_audio());
	obs_output_set_mixers(ndiOutput_, 1); // 第一軌＝播出混音
	if (!obs_output_start(ndiOutput_)) {
		const char *e = obs_output_get_last_error(ndiOutput_);
		error = (e && *e) ? e : "NDI 輸出啟動失敗";
		obs_output_release(ndiOutput_);
		ndiOutput_ = nullptr;
		return false;
	}
	return true;
}

void Engine::StopNdiOutput()
{
	StopNdiOutputNow();
}

void Engine::StopNdiOutputNow()
{
	if (!ndiOutput_)
		return;
	if (obs_output_active(ndiOutput_)) {
		obs_output_stop(ndiOutput_);
		// 等資料擷取真的停下來（最多 3 秒），才能釋放或重設畫面
		for (int i = 0; i < 300 && obs_output_active(ndiOutput_); i++)
			os_sleep_ms(10);
		if (obs_output_active(ndiOutput_))
			obs_output_force_stop(ndiOutput_);
	}
	obs_output_release(ndiOutput_);
	ndiOutput_ = nullptr;
}

// ---------------------------------------------------------------- 虛擬攝影機（Windows）
bool Engine::StartVirtualCam(std::string &error)
{
	if (VirtualCamActive())
		return true;
	if (!vcam::Supported()) {
		error = "這個版本沒有內建虛擬攝影機";
		return false;
	}
	if (!vcam::Installed()) {
		error = "虛擬攝影機還沒安裝（第一次需要系統管理員允許）";
		return false;
	}
	if (vcamOutput_) {
		obs_output_release(vcamOutput_);
		vcamOutput_ = nullptr;
	}
	blog(LOG_INFO, "[vcam] creating output");
	vcamOutput_ = obs_output_create(vcam::kOutputId, "Meikou Virtual Camera", nullptr, nullptr);
	if (!vcamOutput_) {
		error = "無法建立虛擬攝影機輸出";
		return false;
	}
	blog(LOG_INFO, "[vcam] starting output");
	if (!obs_output_start(vcamOutput_)) {
		const char *le = obs_output_get_last_error(vcamOutput_);
		error = (le && *le) ? le : "虛擬攝影機無法開始";
		obs_output_release(vcamOutput_);
		vcamOutput_ = nullptr;
		return false;
	}
	blog(LOG_INFO, "[vcam] started");
	return true;
}

void Engine::StopVirtualCam()
{
	if (!vcamOutput_)
		return;
	if (obs_output_active(vcamOutput_)) {
		obs_output_stop(vcamOutput_);
		for (int i = 0; i < 300 && obs_output_active(vcamOutput_); i++)
			os_sleep_ms(10);
		if (obs_output_active(vcamOutput_))
			obs_output_force_stop(vcamOutput_);
	}
	obs_output_release(vcamOutput_);
	vcamOutput_ = nullptr;
	blog(LOG_INFO, "[vcam] stopped");
}

bool Engine::VirtualCamActive() const
{
	return vcamOutput_ && obs_output_active(vcamOutput_);
}

bool Engine::NdiOutputActive() const
{
	return ndiOutput_ && obs_output_active(ndiOutput_);
}

uint64_t Engine::NdiOutputFrameCount() const
{
	return NdiOutputFrames(ndiOutput_);
}

bool Engine::OutputsActive() const
{
	// 連線中、重新連線中也算使用中，這時候絕對不能釋放輸出與編碼器
	return Streaming() || Recording() || ReplayBufferActive();
}

void Engine::Tick()
{
	for (auto &ov : overlays_) {
		if (ov->kind == "clock") // 時鐘可能在場景裡，所以不管疊加列狀態都要每秒更新
			RefreshGraphic(ov.get());
	}
	ForceStopStuckOutputs();
	ReleaseEncodersIfIdle();
}

// ---------------------------------------------------------------- 訊號源

uint32_t Engine::NextAudioChannel() const
{
	for (uint32_t c = 1; c < MAX_CHANNELS; c++) {
		if (c == kOverlayChannel)
			continue;
		bool used = false;
		for (const auto &in : inputs_)
			if (in->audioOnly && in->channel == c)
				used = true;
		if (!used)
			return c;
	}
	return 0;
}

Input *Engine::AddInput(const std::string &typeId, const std::string &name, obs_data_t *settings,
			const std::string &uid)
{
	uint32_t flags = obs_get_source_output_flags(typeId.c_str());
	if (typeId == "ffmpeg_source" && settings && obs_data_get_bool(settings, "restart_on_activate")) {
		// 舊專案或新加入的影片：改由送出時重播（這樣在預覽就會播放）
		obs_data_set_bool(settings, "restart_on_activate", false);
		obs_data_set_bool(settings, "meikou_restart_on_send", true);
	}
	obs_source_t *src = obs_source_create(typeId.c_str(), name.c_str(), settings, nullptr);
	if (!src)
		return nullptr;

	auto in = std::make_unique<Input>();
	in->uid = uid.empty() ? NewUid("in") : uid;
	in->name = name;
	in->typeId = typeId;
	in->source = src;
	in->audioOnly = !(flags & OBS_SOURCE_VIDEO) && (flags & OBS_SOURCE_AUDIO);

	if (in->audioOnly) {
		in->channel = NextAudioChannel();
		if (in->channel)
			obs_set_output_source(in->channel, src);
	} else {
		in->wrap = CreateCanvasScene(("IN:" + in->uid).c_str());
		obs_sceneitem_t *item = obs_scene_add(in->wrap, src);
		FitToCanvas(item);
	}

	Input *raw = in.get();
	inputs_.push_back(std::move(in));
	return raw;
}

void Engine::RemoveInput(const std::string &uid)
{
	auto it = std::find_if(inputs_.begin(), inputs_.end(), [&](const auto &p) { return p->uid == uid; });
	if (it == inputs_.end())
		return;
	Input *in = it->get();

	if (pvw_ == in)
		SetPreview(nullptr);
	{
		std::lock_guard<std::mutex> lock(previewMutex_);
		selection_.layerId = 0;
	}
	if (pgm_ == in) {
		obs_transition_set(transition_, obs_scene_get_source(black_));
		backupShowing_ = false;
		pgm_ = nullptr;
	}
	if (in->audioOnly && in->channel)
		obs_set_output_source(in->channel, nullptr);

	obs_source_remove(in->source);
	if (in->wrap)
		ReleaseCanvasScene(in->wrap);
	obs_source_release(in->source);
	inputs_.erase(it);
}

void Engine::RenameInput(const std::string &uid, const std::string &name)
{
	Input *in = FindInput(uid);
	if (!in)
		return;
	in->name = name;
	obs_source_set_name(in->source, name.c_str());
}

Input *Engine::FindInput(const std::string &uid)
{
	for (auto &in : inputs_)
		if (in->uid == uid)
			return in.get();
	return nullptr;
}

std::vector<Input *> Engine::VideoInputs() const
{
	std::vector<Input *> list;
	for (const auto &in : inputs_)
		if (!in->audioOnly && !in->isScene)
			list.push_back(in.get());
	return list;
}

std::vector<Input *> Engine::Scenes() const
{
	std::vector<Input *> list;
	for (const auto &in : inputs_)
		if (in->isScene)
			list.push_back(in.get());
	return list;
}

Input *Engine::DuplicateScene(const std::string &uid)
{
	Input *src = FindInput(uid);
	if (!src || !src->isScene)
		return nullptr;
	Input *copy = CreateScene(src->name + " 複本");
	if (!copy)
		return nullptr;
	copy->buttonColor = src->buttonColor;
	for (obs_sceneitem_t *item : SceneItems(src->wrap)) {
		obs_source_t *s = obs_sceneitem_get_source(item);
		if (OverlayBySource(s)) {
			obs_sceneitem_t *n = obs_scene_add(copy->wrap, s);
			AddLayerFade(n);
			struct obs_transform_info info;
			obs_sceneitem_get_info2(item, &info);
			obs_sceneitem_set_info2(n, &info);
			obs_sceneitem_set_visible(n, obs_sceneitem_visible(item));
			continue;
		}
		for (const auto &in : inputs_) {
			if (in->source != s)
				continue;
			const CanvasRect r = ItemRect(item);
			if (obs_sceneitem_t *n = AddLayer(copy, in.get(), true)) {
				SetLayerBox(n, r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0);
				if (obs_sceneitem_get_bounds_type(item) == OBS_BOUNDS_STRETCH)
					obs_sceneitem_set_bounds_type(n, OBS_BOUNDS_STRETCH);
				obs_sceneitem_set_visible(n, obs_sceneitem_visible(item));
			}
			break;
		}
	}
	return copy;
}

bool Engine::HasAudio(const Input *in) const
{
	return in && in->source && !in->isScene && (obs_source_get_output_flags(in->source) & OBS_SOURCE_AUDIO);
}

// ---------------------------------------------------------------- 畫面組合

Input *Engine::CreateScene(const std::string &name, const std::string &uid)
{
	auto in = std::make_unique<Input>();
	in->uid = uid.empty() ? NewUid("scene") : uid;
	in->name = name;
	in->typeId = "scene";
	in->isScene = true;
	in->wrap = CreateCanvasScene(("SC:" + in->uid).c_str());
	if (!in->wrap)
		return nullptr;
	in->source = obs_source_get_ref(obs_scene_get_source(in->wrap));
	Input *raw = in.get();
	inputs_.push_back(std::move(in));
	return raw;
}

std::string Engine::NextSceneName() const
{
	int n = 1;
	for (const auto &in : inputs_)
		if (in->isScene)
			n++;
	return "場景 " + std::to_string(n);
}

Overlay *Engine::OverlayBySource(obs_source_t *source) const
{
	for (const auto &ov : overlays_)
		if (ov->source == source)
			return ov.get();
	return nullptr;
}

obs_sceneitem_t *Engine::AddOverlayToScene(Input *scene, Overlay *ov)
{
	if (!scene || !scene->isScene || !scene->wrap || !ov || !ov->source)
		return nullptr;
	obs_sceneitem_t *item = obs_scene_add(scene->wrap, ov->source);
	if (!item)
		return nullptr;
	// 先用這個疊加素材目前的位置與大小
	struct obs_transform_info info;
	obs_sceneitem_get_info2(ov->pvwItem, &info);
	obs_sceneitem_set_info2(item, &info);
	obs_sceneitem_set_visible(item, true);
	AddLayerFade(item);
	if (scene == pvw_)
		SetSelection({std::string(), obs_sceneitem_get_id(item)});
	return item;
}

std::vector<LayerInfo> Engine::SceneLayers(Input *scene) const
{
	std::vector<LayerInfo> out;
	if (!scene || !scene->wrap)
		return out;
	auto items = SceneItems(scene->wrap);
	for (auto it = items.rbegin(); it != items.rend(); ++it) {
		LayerInfo li;
		li.id = obs_sceneitem_get_id(*it);
		li.visible = obs_sceneitem_visible(*it);
		obs_source_t *src = obs_sceneitem_get_source(*it);
		if (Overlay *ov = OverlayBySource(src)) {
			li.name = ov->name;
			li.uid = ov->uid;
			li.isOverlay = true;
		} else {
			for (const auto &in : inputs_) {
				if (in->source == src) {
					li.name = in->name;
					li.uid = in->uid;
				}
			}
		}
		out.push_back(li);
	}
	return out;
}

bool Engine::LayerVisible(Input *scene, int64_t layerId) const
{
	if (!scene || !scene->wrap)
		return false;
	obs_sceneitem_t *item = obs_scene_find_sceneitem_by_id(scene->wrap, layerId);
	return item && obs_sceneitem_visible(item);
}

obs_sceneitem_t *Engine::AddSourceToScene(Input *scene, Input *src)
{
	obs_sceneitem_t *item = AddLayer(scene, src, false);
	if (item && scene == pvw_)
		SetSelection({std::string(), obs_sceneitem_get_id(item)});
	return item;
}

void Engine::LayerOrderIn(Input *scene, int64_t layerId, obs_order_movement movement)
{
	if (!scene || !scene->wrap)
		return;
	if (obs_sceneitem_t *item = obs_scene_find_sceneitem_by_id(scene->wrap, layerId))
		obs_sceneitem_set_order(item, movement);
}

namespace {
// 第 index 層（0＝最上層）。OBS 的位置是由下往上數
bool PlaceLayer(obs_scene_t *scene, int64_t layerId, int from, int index, int count)
{
	if (index == from || index < 0 || index >= count)
		return false;
	obs_sceneitem_t *item = obs_scene_find_sceneitem_by_id(scene, layerId);
	if (!item)
		return false;
	obs_sceneitem_set_order_position(item, count - 1 - index);
	return true;
}

int LayerIndex(const std::vector<LayerInfo> &layers, int64_t id)
{
	for (size_t i = 0; i < layers.size(); i++)
		if (layers[i].id == id)
			return (int)i;
	return -1;
}
} // namespace

bool Engine::LayerStep(Input *scene, int64_t layerId, bool up)
{
	const auto layers = SceneLayers(scene);
	const int at = LayerIndex(layers, layerId), count = (int)layers.size(), step = up ? -1 : 1;
	if (at < 0)
		return false;
	int to = at + step;
	for (int i = at + step; i >= 0 && i < count; i += step) {
		if (layers[i].isOverlay == layers[at].isOverlay) {
			to = i;
			break;
		}
	}
	return PlaceLayer(scene->wrap, layerId, at, to, count);
}

bool Engine::LayerMoveBetween(Input *scene, int64_t layerId, int64_t aboveId, int64_t belowId)
{
	const auto layers = SceneLayers(scene);
	const int at = LayerIndex(layers, layerId), above = LayerIndex(layers, aboveId), below = LayerIndex(layers, belowId);
	if (at < 0)
		return false;
	// 抽掉自己之後，後面的會往前補一格
	if (above >= 0 && at < above)
		return PlaceLayer(scene->wrap, layerId, at, above, (int)layers.size());
	if (below >= 0 && at > below)
		return PlaceLayer(scene->wrap, layerId, at, below, (int)layers.size());
	return false;
}

bool Engine::MoveScene(const std::string &uid, int index)
{
	// 只在場景之間換位置，訊號源的順序不動。順序就是編號與 F1–F12，也會照這個順序存進專案
	std::vector<size_t> places;
	std::vector<std::unique_ptr<Input>> scenes;
	int at = -1;
	for (size_t i = 0; i < inputs_.size(); i++) {
		if (!inputs_[i]->isScene)
			continue;
		if (inputs_[i]->uid == uid)
			at = (int)places.size();
		places.push_back(i);
	}
	if (at < 0 || index < 0 || index >= (int)places.size() || index == at)
		return false;
	for (size_t place : places)
		scenes.push_back(std::move(inputs_[place]));
	std::unique_ptr<Input> moved = std::move(scenes[(size_t)at]);
	scenes.erase(scenes.begin() + at);
	scenes.insert(scenes.begin() + index, std::move(moved));
	for (size_t i = 0; i < places.size(); i++)
		inputs_[places[i]] = std::move(scenes[i]);
	return true;
}

void Engine::LayerResetIn(Input *scene, int64_t layerId)
{
	if (!scene || !scene->wrap)
		return;
	obs_sceneitem_t *item = obs_scene_find_sceneitem_by_id(scene->wrap, layerId);
	if (!item)
		return;
	if (Overlay *ov = OverlayBySource(obs_sceneitem_get_source(item))) {
		ResetOverlayPosition(ov);
		struct obs_transform_info info;
		obs_sceneitem_get_info2(ov->pvwItem, &info);
		obs_sceneitem_set_info2(item, &info);
	} else {
		SetLayerBox(item, 0, 0, 1920, 1080);
	}
}

void Engine::LayerRemoveIn(Input *scene, int64_t layerId)
{
	if (!scene || !scene->wrap)
		return;
	{
		std::lock_guard<std::mutex> lock(previewMutex_);
		if (selection_.layerId == layerId)
			selection_ = EditTarget();
	}
	if (obs_sceneitem_t *item = obs_scene_find_sceneitem_by_id(scene->wrap, layerId))
		obs_sceneitem_remove(item);
}

void Engine::SetLayerVisible(Input *scene, int64_t layerId, bool visible)
{
	if (!scene || !scene->wrap)
		return;
	if (obs_sceneitem_t *item = obs_scene_find_sceneitem_by_id(scene->wrap, layerId))
		obs_sceneitem_set_visible(item, visible);
}

obs_sceneitem_t *Engine::AddLayer(Input *scene, Input *src, bool fullscreen)
{
	if (!scene || !scene->wrap || !src || !src->source || src->audioOnly || src->isScene || src == scene)
		return nullptr;
	obs_sceneitem_t *item = obs_scene_add(scene->wrap, src->source);
	if (!item)
		return nullptr;
	if (fullscreen || SceneItems(scene->wrap).size() == 1) {
		SetLayerBox(item, 0, 0, 1920, 1080); // 空場景的第一層填滿畫面
	} else {
		// 子母畫面：右下角 1/3 大小，每多一層往左上錯開，避免完全重疊
		int count = (int)SceneItems(scene->wrap).size() - 2;
		float off = 40.0f * (float)std::max(0, count);
		SetLayerBox(item, 1920 - 640 - 40 - off, 1080 - 360 - 40 - off, 640, 360);
	}
	return item;
}

Input *Engine::ComposeOnPreview(Input *src)
{
	if (!src || src->audioOnly || src->isScene)
		return nullptr;
	Input *scene = pvw_;
	if (!scene || !scene->isScene) {
		Input *base = pvw_;
		scene = CreateScene(NextSceneName());
		if (!scene)
			return nullptr;
		if (base && base != src)
			AddLayer(scene, base, true);
		obs_sceneitem_t *item = AddLayer(scene, src, base == nullptr || base == src);
		SetPreview(scene);
		if (item)
			SetSelection({std::string(), obs_sceneitem_get_id(item)});
		return scene;
	}
	if (obs_sceneitem_t *item = AddLayer(scene, src, false))
		SetSelection({std::string(), obs_sceneitem_get_id(item)});
	return scene;
}

// ---------------------------------------------------------------- 切換

void Engine::SetPreview(Input *in)
{
	if (in && in->audioOnly)
		return;
	Input *old = nullptr;
	{
		std::lock_guard<std::mutex> lock(previewMutex_);
		old = pvw_;
		pvw_ = in;
		if (old != in)
			selection_.layerId = 0;
	}
	if (old == in)
		return;
	if (in && in->wrap)
		obs_source_inc_showing(obs_scene_get_source(in->wrap));
	if (old && old->wrap)
		obs_source_dec_showing(obs_scene_get_source(old->wrap));
}

// 送出與撤回是同一個動作：預覽和播出互換。
// 預覽是空的（黑畫面）時按送出＝撤回：播出的畫面回到預覽，播出變黑。
void Engine::SwapPreviewProgram(bool animated)
{
	if (!pvw_ && !pgm_) {
		// 只有疊加素材時也要能送出／撤回
		bool any = false;
		for (auto &ov : overlays_)
			any = any || ov->state != OverlayState::Off;
		if (!any)
			return;
	}
	Input *next = pvw_, *old = pgm_;
	obs_source_t *dst = next ? obs_scene_get_source(next->wrap) : obs_scene_get_source(black_);
	RestartMediaOnSend(next ? next->wrap : nullptr); // 送出時影片從頭播放（直播不重來）
	TransitionTo(dst, animated);
	backupShowing_ = false; // 備用影片播出中，導播自己切換：以導播為準
	pgm_ = next;
	SetPreview(old);
	for (auto &ov : overlays_) {
		if (ov->state == OverlayState::Preview)
			ov->state = OverlayState::Program;
		else if (ov->state == OverlayState::Program)
			ov->state = OverlayState::Preview;
		ApplyOverlayState(ov.get());
	}
}

obs_source_t *Engine::ProgramSource() const
{
	return obs_scene_get_source(pgm_ ? pgm_->wrap : black_);
}

void Engine::TransitionTo(obs_source_t *dst, bool animated)
{
	if (!animated || !obs_transition_start(transition_, OBS_TRANSITION_MODE_AUTO, (uint32_t)transitionMs_, dst))
		obs_transition_set(transition_, dst);
}

// ---------------------------------------------------------------- 斷線備用影片

std::vector<Input *> Engine::OnAirInputs() const
{
	std::vector<Input *> list;
	std::function<void(Input *, int)> walk = [&](Input *in, int depth) {
		if (!in || depth > 4)
			return;
		if (!in->isScene) {
			list.push_back(in);
			return;
		}
		for (const auto &layer : SceneLayers(in)) {
			if (!layer.visible || layer.isOverlay)
				continue;
			for (const auto &other : inputs_)
				if (other->uid == layer.uid)
					walk(other.get(), depth + 1);
		}
	};
	walk(pgm_, 0);
	return list;
}

bool Engine::PrepareBackup(const std::string &file, const std::string &card, float volume)
{
	ReleaseBackup();
	backup_ = CreateCanvasScene("Meikou Backup");
	if (!backup_)
		return false;
	if (!card.empty()) {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "file", card.c_str());
		if (obs_source_t *src = obs_source_create_private("image_source", "Meikou Backup Card", s)) {
			backupCard_ = obs_scene_add(backup_, src);
			FitToCanvas(backupCard_);
			obs_source_release(src);
		}
		obs_data_release(s);
	}
	if (!file.empty() && os_file_exists(file.c_str())) {
		obs_data_t *s = obs_data_create();
		obs_data_set_bool(s, "is_local_file", true);
		obs_data_set_string(s, "local_file", file.c_str());
		obs_data_set_bool(s, "looping", true);
		obs_data_set_bool(s, "restart_on_activate", true); // 每次播出都從頭開始
		obs_data_set_bool(s, "close_when_inactive", false);
		obs_data_set_bool(s, "hw_decode", true);
		if (obs_source_t *src = obs_source_create_private("ffmpeg_source", "Meikou Backup Media", s)) {
			obs_source_set_volume(src, volume);
			FitToCanvas(obs_scene_add(backup_, src));
			backupMedia_ = src;
			obs_source_release(src);
		}
		obs_data_release(s);
	} else if (!file.empty()) {
		blog(LOG_WARNING, "[backup] media file not found, showing the card instead");
	}
	if (backupCard_)
		obs_sceneitem_set_visible(backupCard_, !backupMedia_);
	return true;
}

bool Engine::ShowBackup()
{
	if (!backup_ || !transition_)
		return false;
	TransitionTo(obs_scene_get_source(backup_), true);
	backupShowing_ = true;
	backupShownNs_ = os_gettime_ns();
	return true;
}

void Engine::HideBackup()
{
	if (!backupShowing_)
		return;
	backupShowing_ = false;
	TransitionTo(ProgramSource(), true);
}

void Engine::TickBackup()
{
	if (!backupShowing_ || !backupCard_ || !backupMedia_)
		return;
	const bool picture = obs_source_get_base_width(backupMedia_) > 0;
	// 影片剛開始播時還沒有第一格，等 2 秒再判斷，免得圖卡閃一下
	if (picture || os_gettime_ns() - backupShownNs_ > 2000000000ULL)
		obs_sceneitem_set_visible(backupCard_, !picture);
}

void Engine::ReleaseBackup()
{
	if (!backup_)
		return;
	if (backupShowing_) {
		backupShowing_ = false;
		if (transition_)
			obs_transition_set(transition_, ProgramSource());
	}
	backupMedia_ = nullptr;
	backupCard_ = nullptr;
	ReleaseCanvasScene(backup_);
	backup_ = nullptr;
}

// 影片在預覽就要播放，所以不用 OBS 的「啟用時重新開始」（它會讓影片直到播出才開始）；
// 改成送出的那一刻，把這個場景裡「還沒在播出」的影片從頭播放
void Engine::RestartMediaOnSend(obs_scene_t *scene)
{
	if (!scene)
		return;
	std::vector<obs_source_t *> restart;
	struct Ctx {
		std::vector<obs_source_t *> *out;
		int depth;
	};
	std::function<void(obs_scene_t *, int)> walk = [&](obs_scene_t *sc, int depth) {
		if (depth > 4)
			return;
		Ctx ctx{&restart, depth};
		std::vector<obs_source_t *> nested;
		auto collect = [](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			auto *pair = static_cast<std::pair<Ctx *, std::vector<obs_source_t *> *> *>(param);
			if (!obs_sceneitem_visible(item))
				return true;
			obs_source_t *src = obs_sceneitem_get_source(item);
			if (obs_scene_from_source(src)) {
				pair->second->push_back(src);
				return true;
			}
			if (std::strcmp(obs_source_get_id(src), "ffmpeg_source") != 0 || obs_source_active(src))
				return true;
			obs_data_t *st = obs_source_get_settings(src);
			const bool want = obs_data_get_bool(st, "meikou_restart_on_send");
			obs_data_release(st);
			if (want)
				pair->first->out->push_back(src);
			return true;
		};
		std::pair<Ctx *, std::vector<obs_source_t *> *> param{&ctx, &nested};
		obs_scene_enum_items(sc, collect, &param);
		for (obs_source_t *n : nested)
			walk(obs_scene_from_source(n), depth + 1);
	};
	walk(scene, 0);
	for (obs_source_t *src : restart)
		obs_source_media_restart(src);
}

void Engine::Cut()
{
	SwapPreviewProgram(false);
}

void Engine::Auto()
{
	SwapPreviewProgram(true);
}

std::vector<Choice> Engine::TransitionTypes() const
{
	static const Choice wanted[] = {
		{"fade_transition", "淡入淡出"}, {"cut_transition", "直切"},       {"fade_to_color_transition", "淡出到黑"},
		{"swipe_transition", "推移"},    {"slide_transition", "滑動"},     {"wipe_transition", "擦除"},
	};
	std::vector<Choice> list;
	for (const auto &w : wanted) {
		const char *id = nullptr;
		for (size_t i = 0; obs_enum_transition_types(i, &id); i++) {
			if (id && w.id == id) {
				list.push_back(w);
				break;
			}
		}
	}
	return list;
}

bool Engine::SetTransitionType(const std::string &typeId)
{
	if (typeId == transitionType_)
		return true;
	obs_source_t *nt = obs_source_create_private(typeId.c_str(), "Meikou Transition", nullptr);
	if (!nt)
		return false;
	obs_source_t *cur = backupShowing_ ? obs_scene_get_source(backup_) : ProgramSource();
	obs_transition_set(nt, cur);
	obs_set_output_source(0, nt);
	obs_source_release(transition_);
	transition_ = nt;
	transitionType_ = typeId;
	return true;
}

void Engine::RenderPreview(float handleSize)
{
	obs_source_t *src = nullptr;
	bool haveBox = false, selHidden = false;
	CanvasRect rect;
	{
		std::lock_guard<std::mutex> lock(previewMutex_);
		if (pvw_ && pvw_->wrap)
			src = obs_source_get_ref(obs_scene_get_source(pvw_->wrap));
		obs_sceneitem_t *sel = nullptr;
		if (!selection_.overlayUid.empty()) {
			for (auto &ov : overlays_)
				if (ov->uid == selection_.overlayUid && ov->state == OverlayState::Preview)
					sel = ov->pvwItem;
		} else if (selection_.layerId && pvw_ && pvw_->wrap) {
			sel = obs_scene_find_sceneitem_by_id(pvw_->wrap, selection_.layerId);
		}
		if (sel) {
			rect = ItemRect(sel);
			selHidden = !obs_sceneitem_visible(sel);
			haveBox = true;
		}
	}
	if (src) {
		obs_source_video_render(src);
		obs_source_release(src);
	}
	if (pvwOverlay_)
		obs_source_video_render(obs_scene_get_source(pvwOverlay_));
	if (!haveBox)
		return;

	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_eparam_t *color = gs_effect_get_param_by_name(solid, "color");
	struct vec4 c;
	// 選取框用黃色（和蒂芬尼藍的畫面邊框區分）；隱藏中的圖層用淡黃虛線
	if (selHidden)
		vec4_set(&c, 1.0f, 0.86f, 0.55f, 0.85f);
	else
		vec4_set(&c, 1.0f, 0.79f, 0.25f, 1.0f);
	gs_effect_set_vec4(color, &c);
	const float t = std::max(1.0f, handleSize * 0.25f); // 框線約 2～3 個實際像素
	auto quad = [](float x0, float y0, float x1, float y1) {
		gs_render_start(true);
		gs_vertex2f(x0, y0);
		gs_vertex2f(x1, y0);
		gs_vertex2f(x0, y1);
		gs_vertex2f(x1, y1);
		gs_render_stop(GS_TRISTRIP);
	};
	// 一條邊：實線，或隱藏時的虛線
	auto edge = [&](float x0, float y0, float x1, float y1, bool horizontal) {
		if (!selHidden) {
			quad(x0, y0, x1, y1);
			return;
		}
		const float dash = handleSize * 1.2f, gap = handleSize * 0.8f;
		if (horizontal)
			for (float x = x0; x < x1; x += dash + gap)
				quad(x, y0, std::min(x + dash, x1), y1);
		else
			for (float y = y0; y < y1; y += dash + gap)
				quad(x0, y, x1, std::min(y + dash, y1));
	};
	while (gs_effect_loop(solid, "Solid")) {
		// 外框（畫在圖層邊緣外側，就算圖層在畫面外也看得到）
		edge(rect.x0 - t, rect.y0 - t, rect.x1 + t, rect.y0, true);
		edge(rect.x0 - t, rect.y1, rect.x1 + t, rect.y1 + t, true);
		edge(rect.x0 - t, rect.y0, rect.x0, rect.y1, false);
		edge(rect.x1, rect.y0, rect.x1 + t, rect.y1, false);

		// 縮放控制點：四個角（等比例，按住 Shift 自由縮放）＋四邊中間（只拉寬或拉高）
		const float h = handleSize * 0.5f;
		const float mxp = (rect.x0 + rect.x1) * 0.5f, myp = (rect.y0 + rect.y1) * 0.5f;
		const float cx[8] = {rect.x0, rect.x1, rect.x1, rect.x0, mxp, rect.x1, mxp, rect.x0};
		const float cy[8] = {rect.y0, rect.y0, rect.y1, rect.y1, rect.y0, myp, rect.y1, myp};
		for (int i = 0; i < 8; i++) {
			const float hs = i < 4 ? h : h * 0.8f;
			quad(cx[i] - hs, cy[i] - hs, cx[i] + hs, cy[i] + hs);
		}
	}
}

// ---------------------------------------------------------------- 預覽編輯

std::vector<obs_sceneitem_t *> Engine::TargetItems(const EditTarget &t)
{
	std::vector<obs_sceneitem_t *> items;
	if (!t.overlayUid.empty()) {
		if (Overlay *ov = FindOverlay(t.overlayUid)) {
			items.push_back(ov->pvwItem);
			items.push_back(ov->pgmItem);
		}
	} else if (t.layerId && pvw_ && pvw_->wrap) {
		if (obs_sceneitem_t *item = obs_scene_find_sceneitem_by_id(pvw_->wrap, t.layerId))
			items.push_back(item);
	}
	return items;
}

// 游標底下所有看得到的圖層（最上層在前）；在同一點連續點選可以依序選到下面的圖層
std::vector<EditTarget> Engine::HitPreviewAll(float x, float y)
{
	std::vector<EditTarget> hits;
	auto inside = [x, y](const CanvasRect &r) { return x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1; };
	for (auto it = overlays_.rbegin(); it != overlays_.rend(); ++it) {
		Overlay *ov = it->get();
		if (ov->state == OverlayState::Preview && inside(ItemRect(ov->pvwItem)))
			hits.push_back({ov->uid, 0});
	}
	if (pvw_ && pvw_->wrap) {
		auto items = SceneItems(pvw_->wrap);
		for (auto it = items.rbegin(); it != items.rend(); ++it)
			if (obs_sceneitem_visible(*it) && inside(ItemRect(*it)))
				hits.push_back({std::string(), obs_sceneitem_get_id(*it)});
	}
	return hits;
}

EditTarget Engine::HitPreview(float x, float y)
{
	auto inside = [x, y](const CanvasRect &r) { return x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1; };
	for (auto it = overlays_.rbegin(); it != overlays_.rend(); ++it) {
		Overlay *ov = it->get();
		if (ov->state == OverlayState::Preview && inside(ItemRect(ov->pvwItem)))
			return {ov->uid, 0};
	}
	if (pvw_ && pvw_->wrap) {
		auto items = SceneItems(pvw_->wrap);
		for (auto it = items.rbegin(); it != items.rend(); ++it) {
			if (obs_sceneitem_visible(*it) && inside(ItemRect(*it)))
				return {std::string(), obs_sceneitem_get_id(*it)};
		}
	}
	return {};
}

float SnapPoint(float v, const std::vector<float> &lines, float tol, float &guide, bool &hit)
{
	hit = false;
	float best = 0.0f, bestDist = tol;
	for (float l : lines) {
		const float d = std::fabs(l - v);
		if (d <= bestDist) {
			bestDist = d;
			best = l - v;
			guide = l;
			hit = true;
		}
	}
	return hit ? best : 0.0f;
}

float SnapOffset(float a0, float a1, const std::vector<float> &lines, float tol, float &guide, bool &hit)
{
	hit = false;
	float best = 0.0f, bestDist = tol;
	const float edges[3] = {a0, a1, (a0 + a1) * 0.5f};
	for (float e : edges) {
		for (float l : lines) {
			const float d = std::fabs(l - e);
			if (d <= bestDist) {
				bestDist = d;
				best = l - e;
				guide = l;
				hit = true;
			}
		}
	}
	return hit ? best : 0.0f;
}

void Engine::SnapLines(const EditTarget &exclude, std::vector<float> &xs, std::vector<float> &ys)
{
	xs.clear();
	ys.clear();
	struct obs_video_info ovi;
	float W = 1920.0f, H = 1080.0f;
	if (obs_get_video_info(&ovi) && ovi.base_width && ovi.base_height) {
		W = (float)ovi.base_width;
		H = (float)ovi.base_height;
	}
	xs = {0.0f, W * 0.5f, W};
	ys = {0.0f, H * 0.5f, H};
	auto add = [&](const CanvasRect &r) {
		xs.push_back(r.x0);
		xs.push_back(r.x1);
		xs.push_back((r.x0 + r.x1) * 0.5f);
		ys.push_back(r.y0);
		ys.push_back(r.y1);
		ys.push_back((r.y0 + r.y1) * 0.5f);
	};
	for (auto &ov : overlays_)
		if (ov->state == OverlayState::Preview && ov->uid != exclude.overlayUid)
			add(ItemRect(ov->pvwItem));
	if (pvw_ && pvw_->wrap)
		for (obs_sceneitem_t *item : SceneItems(pvw_->wrap))
			if (obs_sceneitem_visible(item) && obs_sceneitem_get_id(item) != exclude.layerId)
				add(ItemRect(item));
}

bool Engine::TargetRect(const EditTarget &t, CanvasRect &r)
{
	auto items = TargetItems(t);
	if (items.empty() || !items[0])
		return false;
	r = ItemRect(items[0]);
	return true;
}

bool Engine::IsLocked(const EditTarget &t)
{
	if (t.layerId == 0)
		return false;
	CanvasRect r;
	if (!TargetRect(t, r))
		return true;
	return r.x0 <= 1.0f && r.y0 <= 1.0f && r.x1 >= 1919.0f && r.y1 >= 1079.0f;
}

void Engine::MoveTarget(const EditTarget &t, float dx, float dy)
{
	for (obs_sceneitem_t *item : TargetItems(t)) {
		struct vec2 pos;
		obs_sceneitem_get_pos(item, &pos);
		pos.x += dx;
		pos.y += dy;
		obs_sceneitem_set_pos(item, &pos);
	}
}

namespace {
void ScaleItem(obs_sceneitem_t *item, float factor)
{
	if (obs_sceneitem_get_bounds_type(item) != OBS_BOUNDS_NONE) {
		struct vec2 b;
		obs_sceneitem_get_bounds(item, &b);
		vec2_set(&b, std::max(8.0f, b.x * factor), std::max(8.0f, b.y * factor));
		obs_sceneitem_set_bounds(item, &b);
	} else {
		struct vec2 sc;
		obs_sceneitem_get_scale(item, &sc);
		vec2_set(&sc, std::clamp(sc.x * factor, 0.02f, 20.0f), std::clamp(sc.y * factor, 0.02f, 20.0f));
		obs_sceneitem_set_scale(item, &sc);
	}
}

void ScaleItemXY(obs_sceneitem_t *item, float fx, float fy)
{
	if (obs_sceneitem_get_bounds_type(item) != OBS_BOUNDS_NONE) {
		struct vec2 b;
		obs_sceneitem_get_bounds(item, &b);
		vec2_set(&b, std::max(8.0f, b.x * fx), std::max(8.0f, b.y * fy));
		obs_sceneitem_set_bounds(item, &b);
	} else {
		struct vec2 sc;
		obs_sceneitem_get_scale(item, &sc);
		vec2_set(&sc, std::clamp(sc.x * fx, 0.02f, 20.0f), std::clamp(sc.y * fy, 0.02f, 20.0f));
		obs_sceneitem_set_scale(item, &sc);
	}
}

// 畫面內容實際的大小（扣掉裁切）
bool ContentSize(obs_sceneitem_t *item, float &cw, float &ch)
{
	obs_source_t *src = obs_sceneitem_get_source(item);
	struct obs_sceneitem_crop crop;
	obs_sceneitem_get_crop(item, &crop);
	cw = (float)obs_source_get_width(src) - (float)(crop.left + crop.right);
	ch = (float)obs_source_get_height(src) - (float)(crop.top + crop.bottom);
	return cw > 0.0f && ch > 0.0f;
}

// 等比例的方框改成「拉伸」，方框縮到畫面內容實際的位置與大小，所以開始自由縮放時畫面不會跳動
void MakeStretchable(obs_sceneitem_t *item)
{
	const obs_bounds_type type = obs_sceneitem_get_bounds_type(item);
	if (type == OBS_BOUNDS_NONE || type == OBS_BOUNDS_STRETCH)
		return;
	const CanvasRect before = ItemRect(item);
	struct vec2 b;
	obs_sceneitem_get_bounds(item, &b);
	float w = b.x, h = b.y, cw = 0, ch = 0;
	if (ContentSize(item, cw, ch) && (type == OBS_BOUNDS_SCALE_INNER || type == OBS_BOUNDS_MAX_ONLY)) {
		float s = std::min(b.x / cw, b.y / ch);
		if (type == OBS_BOUNDS_MAX_ONLY)
			s = std::min(s, 1.0f);
		w = cw * s;
		h = ch * s;
	}
	vec2_set(&b, std::max(8.0f, w), std::max(8.0f, h));
	obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_STRETCH);
	obs_sceneitem_set_bounds(item, &b);
	// 內容原本在方框中間：移過去
	const CanvasRect after = ItemRect(item);
	const float wantX = before.x0 + ((before.x1 - before.x0) - (after.x1 - after.x0)) * 0.5f;
	const float wantY = before.y0 + ((before.y1 - before.y0) - (after.y1 - after.y0)) * 0.5f;
	struct vec2 pos;
	obs_sceneitem_get_pos(item, &pos);
	pos.x += wantX - after.x0;
	pos.y += wantY - after.y0;
	obs_sceneitem_set_pos(item, &pos);
}

void CornerOf(const CanvasRect &r, int corner, float &x, float &y)
{
	x = (corner == 0 || corner == 3) ? r.x0 : r.x1;
	y = (corner == 0 || corner == 1) ? r.y0 : r.y1;
}
} // namespace

void Engine::ResizeTarget(const EditTarget &t, int handle, float mx, float my, bool freeform)
{
	auto items = TargetItems(t);
	if (items.empty() || !items[0] || handle < 0 || handle > 7)
		return;
	const bool edge = handle >= 4;
	if (edge || freeform)
		for (obs_sceneitem_t *item : items)
			MakeStretchable(item);
	const CanvasRect r = ItemRect(items[0]);
	const float w = r.x1 - r.x0, h = r.y1 - r.y0;
	if (w < 1.0f || h < 1.0f)
		return;

	if (!edge && !freeform) {
		// 對角固定不動，等比例縮放
		const int anchor = (handle + 2) % 4;
		float ax, ay;
		CornerOf(r, anchor, ax, ay);
		float factor = std::max(std::fabs(mx - ax) / w, std::fabs(my - ay) / h);
		factor = std::clamp(factor, 24.0f / std::min(w, h), 8000.0f / std::max(w, h));
		for (obs_sceneitem_t *item : items)
			ScaleItem(item, factor);
		float nx, ny;
		CornerOf(ItemRect(items[0]), anchor, nx, ny);
		MoveTarget(t, ax - nx, ay - ny);
		return;
	}

	// 自由縮放：對邊（或對角）固定，拖到哪裡就到哪裡；最小 24、最大 8000 像素
	const float minSize = 24.0f, maxSize = 8000.0f;
	float x0 = r.x0, y0 = r.y0, x1 = r.x1, y1 = r.y1;
	const bool left = handle == 0 || handle == 3 || handle == 7;
	const bool right = handle == 1 || handle == 2 || handle == 5;
	const bool top = handle == 0 || handle == 1 || handle == 4;
	const bool bottom = handle == 2 || handle == 3 || handle == 6;
	if (left)
		x0 = std::clamp(mx, r.x1 - maxSize, r.x1 - minSize);
	if (right)
		x1 = std::clamp(mx, r.x0 + minSize, r.x0 + maxSize);
	if (top)
		y0 = std::clamp(my, r.y1 - maxSize, r.y1 - minSize);
	if (bottom)
		y1 = std::clamp(my, r.y0 + minSize, r.y0 + maxSize);
	const float fx = (x1 - x0) / w, fy = (y1 - y0) / h;
	for (obs_sceneitem_t *item : items)
		ScaleItemXY(item, fx, fy);
	const CanvasRect n = ItemRect(items[0]);
	MoveTarget(t, x0 - n.x0, y0 - n.y0);
}

bool Engine::IsStretched(const EditTarget &t)
{
	auto items = TargetItems(t);
	if (items.empty() || !items[0])
		return false;
	obs_sceneitem_t *item = items[0];
	const obs_bounds_type type = obs_sceneitem_get_bounds_type(item);
	if (type == OBS_BOUNDS_STRETCH) {
		float cw, ch;
		struct vec2 b;
		obs_sceneitem_get_bounds(item, &b);
		if (!ContentSize(item, cw, ch))
			return true;
		return std::fabs((b.x / b.y) - (cw / ch)) > 0.01f * (cw / ch);
	}
	if (type != OBS_BOUNDS_NONE)
		return false;
	struct vec2 sc;
	obs_sceneitem_get_scale(item, &sc);
	return std::fabs(sc.x - sc.y) > 0.005f * std::max(std::fabs(sc.x), std::fabs(sc.y));
}

void Engine::LayerKeepAspect(const EditTarget &t)
{
	auto items = TargetItems(t);
	if (items.empty() || !items[0])
		return;
	const CanvasRect r = ItemRect(items[0]);
	for (obs_sceneitem_t *item : items) {
		if (obs_sceneitem_get_bounds_type(item) == OBS_BOUNDS_STRETCH) {
			// 等比例放進目前的方框，方框縮成內容大小（選取框貼著畫面，不留空白）
			struct vec2 b;
			obs_sceneitem_get_bounds(item, &b);
			float cw, ch;
			if (ContentSize(item, cw, ch)) {
				const float s = std::min(b.x / cw, b.y / ch);
				vec2_set(&b, std::max(8.0f, cw * s), std::max(8.0f, ch * s));
				obs_sceneitem_set_bounds(item, &b);
			}
			obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
			obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
		} else if (obs_sceneitem_get_bounds_type(item) == OBS_BOUNDS_NONE) {
			struct vec2 sc;
			obs_sceneitem_get_scale(item, &sc);
			const float s = std::min(sc.x, sc.y);
			vec2_set(&sc, s, s);
			obs_sceneitem_set_scale(item, &sc);
		}
	}
	// 用縮小的那一邊，所以中心對齊原本的方框
	const CanvasRect n = ItemRect(items[0]);
	MoveTarget(t, (r.x0 + r.x1 - n.x0 - n.x1) * 0.5f, (r.y0 + r.y1 - n.y0 - n.y1) * 0.5f);
}

void Engine::ScaleTarget(const EditTarget &t, float factor)
{
	auto items = TargetItems(t);
	if (items.empty() || !items[0])
		return;
	// 以中心為基準縮放
	const CanvasRect r = ItemRect(items[0]);
	const float cx = (r.x0 + r.x1) * 0.5f, cy = (r.y0 + r.y1) * 0.5f;
	for (obs_sceneitem_t *item : items)
		ScaleItem(item, factor);
	const CanvasRect n = ItemRect(items[0]);
	MoveTarget(t, cx - (n.x0 + n.x1) * 0.5f, cy - (n.y0 + n.y1) * 0.5f);
}

void Engine::SetSelection(const EditTarget &t)
{
	std::lock_guard<std::mutex> lock(previewMutex_);
	selection_ = t;
}

EditTarget Engine::Selection() const
{
	std::lock_guard<std::mutex> lock(previewMutex_);
	return selection_;
}

std::string Engine::TargetName(const EditTarget &t)
{
	if (!t.overlayUid.empty()) {
		Overlay *ov = FindOverlay(t.overlayUid);
		return ov ? ov->name : std::string();
	}
	auto items = TargetItems(t);
	if (items.empty())
		return std::string();
	obs_source_t *src = obs_sceneitem_get_source(items[0]);
	if (Overlay *ov = OverlayBySource(src))
		return ov->name;
	for (const auto &in : inputs_)
		if (in->source == src)
			return in->name;
	return std::string();
}

void Engine::LayerOrder(const EditTarget &t, obs_order_movement movement)
{
	if (t.layerId == 0)
		return;
	for (obs_sceneitem_t *item : TargetItems(t))
		obs_sceneitem_set_order(item, movement);
}

void Engine::LayerFill(const EditTarget &t)
{
	if (!t.overlayUid.empty()) {
		ResetOverlayPosition(FindOverlay(t.overlayUid));
		return;
	}
	if (pvw_)
		LayerResetIn(pvw_, t.layerId);
}

void Engine::LayerRemove(const EditTarget &t)
{
	if (t.layerId == 0 || !pvw_ || !pvw_->isScene)
		return; // 單一訊號源的畫面只有一層，不能刪
	auto items = TargetItems(t);
	{
		std::lock_guard<std::mutex> lock(previewMutex_);
		if (selection_ == t)
			selection_ = EditTarget();
	}
	for (obs_sceneitem_t *item : items)
		obs_sceneitem_remove(item);
}

// ---------------------------------------------------------------- 疊加

void Engine::BuildOverlaySource(Overlay *ov)
{
	const std::string base = ov->kind + ":" + ov->uid;
	if (ov->kind == "image") {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "file", ov->file.c_str());
		ov->source = obs_source_create_private("image_source", base.c_str(), s);
		obs_data_release(s);
		return;
	}
	ov->source = obs_source_create_private(kGraphicSourceId, base.c_str(), nullptr);
	RefreshGraphic(ov);
}

void Engine::RefreshGraphic(Overlay *ov)
{
	if (!ov || !ov->source || ov->kind == "image")
		return;
	if (ov->kind == "ticker")
		GraphicPushTicker(ov->source, RenderTicker(*ov), ov->speed);
	else
		GraphicPush(ov->source, RenderGraphic(*ov));
}

Overlay *Engine::AddOverlay(const GraphicSpec &spec, const std::string &name, const std::string &uid)
{
	auto ov = std::make_unique<Overlay>();
	static_cast<GraphicSpec &>(*ov) = spec;
	ov->uid = uid.empty() ? NewUid("ov") : uid;
	ov->name = name;
	BuildOverlaySource(ov.get());
	if (!ov->source)
		return nullptr;

	ov->pvwItem = obs_scene_add(pvwOverlay_, ov->source);
	ov->pgmItem = obs_scene_add(pgmOverlay_, ov->source);

	// 播出端：出現／消失都淡入淡出 0.3 秒
	for (bool show : {true, false}) {
		obs_source_t *fade = obs_source_create_private("fade_transition", "overlay fade", nullptr);
		if (fade) {
			obs_sceneitem_set_transition(ov->pgmItem, show, fade);
			obs_sceneitem_set_transition_duration(ov->pgmItem, show, 300);
			obs_source_release(fade);
		}
	}

	Overlay *raw = ov.get();
	{
		std::lock_guard<std::mutex> lock(previewMutex_);
		overlays_.push_back(std::move(ov));
	}
	ResetOverlayPosition(raw);
	ApplyOverlayState(raw);
	return raw;
}

void Engine::UpdateOverlay(Overlay *ov)
{
	if (!ov || !ov->source)
		return;
	if (ov->kind == "image") {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "file", ov->file.c_str());
		obs_source_update(ov->source, s);
		obs_data_release(s);
		return;
	}
	RefreshGraphic(ov);
}

void Engine::RemoveOverlay(const std::string &uid)
{
	auto it = std::find_if(overlays_.begin(), overlays_.end(), [&](const auto &p) { return p->uid == uid; });
	if (it == overlays_.end())
		return;
	std::unique_ptr<Overlay> owned;
	{
		std::lock_guard<std::mutex> lock(previewMutex_);
		if (selection_.overlayUid == uid)
			selection_ = EditTarget();
		owned = std::move(*it);
		overlays_.erase(it);
	}
	Overlay *ov = owned.get();
	obs_sceneitem_remove(ov->pvwItem);
	obs_sceneitem_remove(ov->pgmItem);
	// 也從所有場景拿掉
	for (const auto &in : inputs_) {
		if (!in->isScene || !in->wrap)
			continue;
		for (obs_sceneitem_t *item : SceneItems(in->wrap)) {
			if (obs_sceneitem_get_source(item) == ov->source) {
				if (selection_.layerId == obs_sceneitem_get_id(item))
					selection_ = EditTarget();
				obs_sceneitem_remove(item);
			}
		}
	}
	if (ov->source)
		obs_source_release(ov->source);
	if (ov->t1)
		obs_source_release(ov->t1);
	if (ov->t2)
		obs_source_release(ov->t2);
	if (ov->bar)
		obs_source_release(ov->bar);
}

void Engine::ApplyOverlayState(Overlay *ov)
{
	obs_sceneitem_set_visible(ov->pvwItem, ov->state == OverlayState::Preview);
	obs_sceneitem_set_visible(ov->pgmItem, ov->state == OverlayState::Program);
}

void Engine::ToggleOverlay(const std::string &uid, bool direct)
{
	Overlay *ov = FindOverlay(uid);
	if (!ov)
		return;
	// 規則：關閉 → 預覽（綠）；預覽 → 關閉；播出中（紅）點一下撤回到預覽。
	// 勾「直接送出」時：關閉 → 播出；播出 → 關閉
	if (ov->state == OverlayState::Off)
		ov->state = direct ? OverlayState::Program : OverlayState::Preview;
	else if (ov->state == OverlayState::Program)
		ov->state = direct ? OverlayState::Off : OverlayState::Preview;
	else
		ov->state = OverlayState::Off;
	if (ov->kind == "clock")
		RefreshGraphic(ov);
	ApplyOverlayState(ov);
	if (ov->state == OverlayState::Preview)
		SetSelectedOverlay(uid);
	else if (Selection().overlayUid == uid)
		SetSelection(EditTarget());
}

Overlay *Engine::FindOverlay(const std::string &uid)
{
	for (auto &ov : overlays_)
		if (ov->uid == uid)
			return ov.get();
	return nullptr;
}

void Engine::ResetOverlayPosition(Overlay *ov)
{
	if (!ov)
		return;
	uint32_t align = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
	float x = 0, y = 0, scale = 1.0f;
	if (ov->kind == "logo") {
		align = OBS_ALIGN_RIGHT | OBS_ALIGN_TOP;
		x = 1880;
		y = 40;
		uint32_t w = obs_source_get_width(ov->source);
		if (w > 300)
			scale = 300.0f / (float)w;
	} else if (ov->kind == "lower" && ov->vertical) {
		align = OBS_ALIGN_RIGHT | OBS_ALIGN_TOP; // 直式姓名條放右側，避開右上角的台標
		x = 1870;
		y = 320;
	} else if (ov->kind == "lower") {
		align = OBS_ALIGN_LEFT | OBS_ALIGN_BOTTOM;
		x = 100;
		y = 1000;
	} else if (ov->kind == "ticker") {
		align = OBS_ALIGN_LEFT | OBS_ALIGN_BOTTOM;
		x = 0;
		y = 1080;
	} else if (ov->kind == "clock") {
		x = 40;
		y = 40;
	} else {
		align = OBS_ALIGN_CENTER;
		x = 960;
		y = 540;
		uint32_t w = obs_source_get_width(ov->source);
		if (w > 1600)
			scale = 1600.0f / (float)w;
	}
	struct vec2 pos, sc;
	vec2_set(&pos, x, y);
	vec2_set(&sc, scale, scale);
	for (obs_sceneitem_t *item : {ov->pvwItem, ov->pgmItem}) {
		obs_sceneitem_set_alignment(item, align);
		obs_sceneitem_set_pos(item, &pos);
		obs_sceneitem_set_scale(item, &sc);
	}
}

void Engine::SetSelectedOverlay(const std::string &uid)
{
	std::lock_guard<std::mutex> lock(previewMutex_);
	selection_ = EditTarget{uid, 0};
}

// ---------------------------------------------------------------- 輸出

std::vector<Choice> Engine::VideoEncoders() const
{
	std::vector<Choice> list;
	const char *id = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &id); i++) {
		if (obs_get_encoder_type(id) != OBS_ENCODER_VIDEO)
			continue;
		const char *codec = obs_get_encoder_codec(id);
		if (!codec || strcmp(codec, "h264") != 0)
			continue;
		if (obs_get_encoder_caps(id) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL))
			continue;
		const char *name = obs_encoder_get_display_name(id);
		list.push_back({id, name ? name : id});
	}
	std::stable_sort(list.begin(), list.end(),
			 [](const Choice &a, const Choice &b) { return PreferenceIndex(a.id) < PreferenceIndex(b.id); });
	return list;
}

std::string Engine::EncoderForCodec(const std::string &h264Id, const std::string &codec) const
{
	if (codec == "h264")
		return h264Id;
	// 只用硬體編碼（軟體 H.265／AV1 太吃 CPU）。選了某家的編碼器就用同一家；選 x264 時有哪家用哪家
	const int want = EncoderFamily(h264Id);
	std::string best;
	const char *id = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &id); i++) {
		const char *c = obs_get_encoder_codec(id);
		if (obs_get_encoder_type(id) != OBS_ENCODER_VIDEO || !c || codec != c)
			continue;
		if (obs_get_encoder_caps(id) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL))
			continue;
		const int family = EncoderFamily(id);
		if (!family || (want && family != want))
			continue;
		if (best.empty() || family < EncoderFamily(best))
			best = id;
	}
	return best;
}

std::string Engine::ActiveCodec() const
{
	const char *c = videoEncoder_ ? obs_encoder_get_codec(videoEncoder_) : nullptr;
	return c ? c : "";
}

bool Engine::EnsureEncoders(const EncodeConfig &cfg, std::string &error)
{
	// 有其他輸出正在用：共用同一份編碼
	if (videoEncoder_ && audioEncoder_ && (obs_encoder_active(videoEncoder_) || obs_encoder_active(audioEncoder_)))
		return true;
	// 沒有輸出在用的舊編碼器：一律換新的。重複使用停過的編碼器，在很忙的電腦上會只送出很少的畫面，
	// 而且也才能套用剛改的碼率、編碼器設定
	if (videoEncoder_ && !obs_encoder_active(videoEncoder_)) {
		obs_encoder_release(videoEncoder_);
		videoEncoder_ = nullptr;
	}
	if (audioEncoder_ && !obs_encoder_active(audioEncoder_)) {
		obs_encoder_release(audioEncoder_);
		audioEncoder_ = nullptr;
	}
	if (opusEncoder_ && !obs_encoder_active(opusEncoder_)) {
		obs_encoder_release(opusEncoder_);
		opusEncoder_ = nullptr;
	}
	if (videoEncoder_ && audioEncoder_)
		return true;

	bool facebook = false;
	for (const auto &t : targets_)
		if (t.enabled && t.server.find("facebook") != std::string::npos)
			facebook = true;

	obs_data_t *vs = obs_data_create();
	const char *codec = obs_get_encoder_codec(cfg.encoderId.c_str());
	const bool h264 = !codec || strcmp(codec, "h264") == 0;
	ApplyEncoderSettings(vs, cfg.encoderId, cfg, !h264 || facebook ? "main" : "high");
	encoderLowLatency_ = cfg.lowLatency;
	videoEncoder_ = obs_video_encoder_create(cfg.encoderId.c_str(), "meikou_video", vs, nullptr);
	obs_data_release(vs);

	obs_data_t *as = obs_data_create();
	obs_data_set_int(as, "bitrate", facebook ? std::min(cfg.audioKbps, 128) : cfg.audioKbps);
	audioEncoder_ = obs_audio_encoder_create("ffmpeg_aac", "meikou_audio", as, 0, nullptr);
	obs_data_release(as);

	if (!videoEncoder_ || !audioEncoder_) {
		error = "無法建立編碼器（" + cfg.encoderId + "）";
		if (videoEncoder_)
			obs_encoder_release(videoEncoder_);
		if (audioEncoder_)
			obs_encoder_release(audioEncoder_);
		videoEncoder_ = audioEncoder_ = nullptr;
		return false;
	}
	obs_encoder_set_video(videoEncoder_, obs_get_video());
	obs_encoder_set_audio(audioEncoder_, obs_get_audio());
	blog(LOG_INFO, "Encoders created: %s %d kbps (low latency %d)", cfg.encoderId.c_str(), cfg.videoKbps,
	     cfg.lowLatency ? 1 : 0);
	return true;
}

void Engine::ReleaseTarget(Target &t)
{
	if (t.output) {
		signal_handler_t *sh = obs_output_get_signal_handler(t.output);
		signal_handler_disconnect(sh, "start", OnOutputStart, this);
		signal_handler_disconnect(sh, "stop", OnOutputStop, this);
		signal_handler_disconnect(sh, "reconnect", OnOutputReconnect, this);
		signal_handler_disconnect(sh, "reconnect_success", OnOutputReconnected, this);
		obs_output_release(t.output);
		t.output = nullptr;
	}
	if (t.service) {
		obs_service_release(t.service);
		t.service = nullptr;
	}
	t.active = false;
}

void Engine::ReleaseEncodersIfIdle()
{
	if (OutputsActive())
		return;
	for (auto &t : targets_)
		if (t.output)
			ReleaseTarget(t);
	if (recordOutput_) {
		signal_handler_t *sh = obs_output_get_signal_handler(recordOutput_);
		signal_handler_disconnect(sh, "start", OnOutputStart, this);
		signal_handler_disconnect(sh, "stop", OnOutputStop, this);
		obs_output_release(recordOutput_);
		recordOutput_ = nullptr;
	}
	if (videoEncoder_ && !obs_encoder_active(videoEncoder_)) {
		obs_encoder_release(videoEncoder_);
		videoEncoder_ = nullptr;
	}
	if (audioEncoder_ && !obs_encoder_active(audioEncoder_)) {
		obs_encoder_release(audioEncoder_);
		audioEncoder_ = nullptr;
	}
	if (opusEncoder_ && !obs_encoder_active(opusEncoder_)) {
		obs_encoder_release(opusEncoder_);
		opusEncoder_ = nullptr;
	}
}

int Engine::TargetIndexOf(obs_output_t *out) const
{
	for (size_t i = 0; i < targets_.size(); i++)
		if (targets_[i].output == out)
			return (int)i;
	return -1;
}

StreamProtocol ProtocolOf(const std::string &server)
{
	std::string lower = server;
	std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	if (lower.rfind("srt://", 0) == 0 || lower.rfind("rist://", 0) == 0)
		return StreamProtocol::Srt;
	if (lower.rfind("https://", 0) == 0 || lower.rfind("http://", 0) == 0)
		return StreamProtocol::Whip;
	return StreamProtocol::Rtmp;
}

const char *ProtocolName(StreamProtocol p)
{
	switch (p) {
	case StreamProtocol::Srt:
		return "SRT";
	case StreamProtocol::Whip:
		return "WebRTC（WHIP）";
	default:
		return "RTMP";
	}
}

bool TargetTakesCodec(const std::string &server, const std::string &codec)
{
	if (codec == "h264")
		return true;
	std::string lower = server;
	std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return ProtocolOf(lower) == StreamProtocol::Rtmp && lower.find("youtube.com") != std::string::npos;
}

const char *CodecName(const std::string &codec)
{
	return codec == "hevc" ? "H.265" : codec == "av1" ? "AV1" : "H.264";
}

bool Engine::StartStreaming(const EncodeConfig &cfgIn, std::string &error)
{
	if (Streaming()) {
		error = "已經在推流中";
		return false;
	}
	EncodeConfig cfg = cfgIn;
	bool facebook = false, twitch = false;
	int enabled = 0;
	for (const auto &t : targets_) {
		if (!t.enabled || t.server.empty())
			continue;
		enabled++;
		if (t.server.find("facebook") != std::string::npos)
			facebook = true;
		if (t.server.find("twitch") != std::string::npos)
			twitch = true;
	}
	if (!enabled) {
		error = "請先新增並勾選至少一個推流目標";
		return false;
	}

	// 平台上限（依 OBS rtmp-services）：Facebook 30fps 6000k／60fps 9000k，Twitch 6000k
	struct obs_video_info ovi;
	obs_get_video_info(&ovi);
	double fps = (double)ovi.fps_num / (double)ovi.fps_den;
	int cap = 100000;
	if (facebook)
		cap = std::min(cap, fps > 31 ? 9000 : 6000);
	if (twitch)
		cap = std::min(cap, 6000);
	if (cfg.videoKbps > cap) {
		blog(LOG_INFO, "Bitrate capped from %d to %d by platform limits", cfg.videoKbps, cap);
		cfg.videoKbps = cap;
	}

	// WebRTC（WHIP）不能用 B 幀：有 WHIP 目標時一律用低延遲編碼設定；聲音另外用 Opus 編碼
	bool whip = false;
	for (const auto &t : targets_)
		if (t.enabled && !t.server.empty() && ProtocolOf(t.server) == StreamProtocol::Whip)
			whip = true;
	if (whip && !cfg.lowLatency) {
		blog(LOG_INFO, "WHIP target present: using low-latency encoder settings (no B-frames)");
		cfg.lowLatency = true;
	}

	// H.265／AV1：全部目標都收、顯示卡也能編才用，否則用 H.264
	bool allTake = true;
	for (const auto &t : targets_)
		if (t.enabled && !t.server.empty() && !TargetTakesCodec(t.server, cfg.codec))
			allTake = false;
	const std::string h264Id = cfg.encoderId;
	const std::string newerId = cfg.codec != "h264" && allTake ? EncoderForCodec(h264Id, cfg.codec) : std::string();
	if (!newerId.empty()) {
		cfg.encoderId = newerId;
	} else if (cfg.codec != "h264") {
		blog(LOG_INFO, "%s not usable (%s), streaming in H.264", CodecName(cfg.codec),
		     allTake ? "no hardware encoder" : "not every target accepts it");
		cfg.codec = "h264";
	}

	// 錄影或精彩重播已經在用編碼器時會共用同一份：格式要是這次的目標收得下的
	if (videoEncoder_ && obs_encoder_active(videoEncoder_)) {
		const std::string active = ActiveCodec();
		for (const auto &t : targets_) {
			if (t.enabled && !t.server.empty() && !TargetTakesCodec(t.server, active)) {
				error = std::string("錄影或精彩重播正在使用 ") + CodecName(active) +
					" 編碼，「" + t.name + "」不支援。請先停止錄影和精彩重播，再開始推流";
				return false;
			}
		}
		if (whip && !encoderLowLatency_) {
			error = "WebRTC（WHIP）需要低延遲編碼。請先停止錄影和精彩重播，再開始推流";
			return false;
		}
	}

	if (!EnsureEncoders(cfg, error)) {
		if (cfg.codec == "h264")
			return false;
		blog(LOG_WARNING, "Cannot create the %s encoder, falling back to H.264", CodecName(cfg.codec));
		EncodeConfig retry = cfgIn;
		retry.codec = "h264";
		error.clear();
		return StartStreaming(retry, error);
	}
	if (whip && !opusEncoder_) {
		obs_data_t *os = obs_data_create();
		obs_data_set_int(os, "bitrate", std::min(cfg.audioKbps, 160));
		opusEncoder_ = obs_audio_encoder_create("ffmpeg_opus", "meikou_opus", os, 0, nullptr);
		obs_data_release(os);
		if (opusEncoder_)
			obs_encoder_set_audio(opusEncoder_, obs_get_audio());
		else
			blog(LOG_WARNING, "Cannot create the Opus encoder for WHIP");
	}

	int started = 0;
	for (auto &t : targets_) {
		if (!t.enabled || t.server.empty())
			continue;
		ReleaseTarget(t);

		// 依網址決定推流方式：rtmp(s):// → RTMP；srt:// rist:// → SRT／RIST（MPEG-TS）；http(s):// → WebRTC（WHIP）
		const StreamProtocol proto = ProtocolOf(t.server);
		obs_data_t *ss = obs_data_create();
		obs_data_set_string(ss, "server", t.server.c_str());
		if (proto == StreamProtocol::Whip)
			obs_data_set_string(ss, "bearer_token", t.key.c_str());
		else
			obs_data_set_string(ss, "key", t.key.c_str()); // SRT：金鑰欄當作 streamid
		t.service = obs_service_create(proto == StreamProtocol::Whip ? "whip_custom" : "rtmp_custom",
					       ("svc:" + t.name).c_str(), ss, nullptr);
		obs_data_release(ss);

		obs_data_t *os = obs_data_create();
		const char *outputId = "rtmp_output";
		if (proto == StreamProtocol::Srt) {
			outputId = "ffmpeg_mpegts_muxer";
		} else if (proto == StreamProtocol::Whip) {
			outputId = "whip_output";
		} else {
			obs_data_set_bool(os, "dyn_bitrate", cfg.dynamicBitrate);
			obs_data_set_bool(os, "low_latency_mode_enabled", cfg.lowLatency);
		}
		t.output = obs_output_create(outputId, ("out:" + t.name).c_str(), os, nullptr);
		obs_data_release(os);

		obs_encoder_t *audioEnc = proto == StreamProtocol::Whip ? opusEncoder_ : audioEncoder_;
		if (!t.service || !t.output || !audioEnc) {
			t.status = std::string("無法建立 ") + ProtocolName(proto) + " 推流元件";
			ReleaseTarget(t);
			continue;
		}
		obs_output_set_video_encoder(t.output, videoEncoder_);
		obs_output_set_audio_encoder(t.output, audioEnc, 0);
		obs_output_set_service(t.output, t.service);
		obs_output_set_reconnect_settings(t.output, kReconnectTries, kReconnectSec);
		// 推流延遲：觀眾看到的畫面晚 N 秒；斷線重連時保留延遲，不會跳掉
		if (cfg.delaySec > 0 && proto != StreamProtocol::Whip)
			obs_output_set_delay(t.output, (uint32_t)cfg.delaySec, OBS_OUTPUT_DELAY_PRESERVE);

		signal_handler_t *sh = obs_output_get_signal_handler(t.output);
		signal_handler_connect(sh, "start", OnOutputStart, this);
		signal_handler_connect(sh, "stop", OnOutputStop, this);
		signal_handler_connect(sh, "reconnect", OnOutputReconnect, this);
		signal_handler_connect(sh, "reconnect_success", OnOutputReconnected, this);

		t.lastBytes = 0;
		t.lastTime = os_gettime_ns();
		t.kbps = 0;
		*t.running = true; // 先標記，start 失敗或停止時再清掉
		t.stopRequestNs = 0;
		t.reconnectTries = 0;
		t.reconnectWaitSec = 0;
		if (obs_output_start(t.output)) {
			t.status = "連線中…";
			started++;
		} else {
			*t.running = false;
			const char *le = obs_output_get_last_error(t.output);
			t.status = std::string("無法開始") + (le && *le ? std::string("：") + le : "");
		}
	}
	if (!started && ActiveCodec() != "h264" && !obs_encoder_active(videoEncoder_)) {
		// 顯示卡開不了 H.265／AV1（例如編碼路數已滿）：改用 H.264 再試一次，不要讓直播開不了
		blog(LOG_WARNING, "%s streaming could not start, falling back to H.264", CodecName(ActiveCodec()));
		for (auto &t : targets_)
			ReleaseTarget(t);
		EncodeConfig retry = cfgIn;
		retry.codec = "h264";
		return StartStreaming(retry, error);
	}
	if (!started) {
		error = "所有推流目標都無法開始，請看各目標的狀態";
		return false;
	}
	streamStart_ = os_gettime_ns();
	blog(LOG_INFO, "Streaming to %d target(s), %d kbps, %s", started, cfg.videoKbps, CodecName(ActiveCodec()));
	return true;
}

// libobs 在輸出「還在啟動／連線中」時會忽略 obs_output_stop，這時改用強制停止
static void StopOutput(obs_output_t *out)
{
	if (obs_output_active(out))
		obs_output_stop(out);
	else
		obs_output_force_stop(out);
}

void Engine::StopStreaming()
{
	for (auto &t : targets_) {
		if (t.output && (*t.running || obs_output_active(t.output))) {
			t.stopRequestNs = os_gettime_ns();
			StopOutput(t.output);
		}
	}
}

void Engine::ForceStopStuckOutputs()
{
	// 按下停止 8 秒後還沒停（例如編碼器卡住、網路斷掉），強制停止，介面才不會一直卡在「停止中」
	const uint64_t now = os_gettime_ns(), limit = 8000000000ULL;
	for (auto &t : targets_) {
		if (t.output && *t.running && t.stopRequestNs && now - t.stopRequestNs > limit) {
			blog(LOG_WARNING, "Output for '%s' did not stop in time, forcing stop", t.name.c_str());
			t.stopRequestNs = 0;
			obs_output_force_stop(t.output);
		}
	}
	if (recordOutput_ && recordRunning_ && recordStopRequestNs_ && now - recordStopRequestNs_ > limit) {
		blog(LOG_WARNING, "Recording did not stop in time, forcing stop");
		recordStopRequestNs_ = 0;
		obs_output_force_stop(recordOutput_);
	}
}

bool Engine::Streaming() const
{
	for (const auto &t : targets_)
		if (t.output && (*t.running || obs_output_active(t.output)))
			return true;
	return false;
}

bool Engine::StartRecording(const EncodeConfig &cfg, const std::string &path, std::string &error)
{
	if (Recording()) {
		error = "已經在錄影中";
		return false;
	}
	if (!EnsureEncoders(cfg, error))
		return false;
	if (recordOutput_) {
		obs_output_release(recordOutput_);
		recordOutput_ = nullptr;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "path", path.c_str());
	recordOutput_ = obs_output_create("ffmpeg_muxer", "meikou_record", s, nullptr);
	obs_data_release(s);
	if (!recordOutput_) {
		error = "無法建立錄影輸出";
		return false;
	}
	obs_output_set_video_encoder(recordOutput_, videoEncoder_);
	obs_output_set_audio_encoder(recordOutput_, audioEncoder_, 0);
	signal_handler_t *sh = obs_output_get_signal_handler(recordOutput_);
	signal_handler_connect(sh, "start", OnOutputStart, this);
	signal_handler_connect(sh, "stop", OnOutputStop, this);
	recordRunning_ = true;
	recordStopRequestNs_ = 0;
	if (!obs_output_start(recordOutput_)) {
		recordRunning_ = false;
		const char *le = obs_output_get_last_error(recordOutput_);
		error = std::string("錄影無法開始") + (le && *le ? std::string("：") + le : "");
		return false;
	}
	recordPath_ = path;
	recordStart_ = os_gettime_ns();
	blog(LOG_INFO, "Recording to %s", path.c_str());
	return true;
}

void Engine::StopRecording()
{
	if (recordOutput_ && (recordRunning_ || obs_output_active(recordOutput_))) {
		recordStopRequestNs_ = os_gettime_ns();
		StopOutput(recordOutput_);
	}
}

bool Engine::Recording() const
{
	return recordOutput_ && (recordRunning_ || obs_output_active(recordOutput_));
}

// ---------------------------------------------------------------- 精彩重播
// libobs 的 replay_buffer：一直把最近 N 秒的編碼資料留在記憶體，按「存下」才寫成檔案。
// 跟推流、錄影共用同一份編碼，不會多花編碼的資源。
bool Engine::StartReplayBuffer(const EncodeConfig &cfg, int seconds, const std::string &directory, std::string &error)
{
	if (ReplayBufferActive())
		return true;
	if (!EnsureEncoders(cfg, error))
		return false;
	if (replayOutput_) {
		obs_output_release(replayOutput_);
		replayOutput_ = nullptr;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "directory", directory.c_str());
	obs_data_set_string(s, "format", "精彩重播 %CCYY-%MM-%DD %hh-%mm-%ss");
	obs_data_set_string(s, "extension", "mkv");
	obs_data_set_int(s, "max_time_sec", std::clamp(seconds, 5, 600));
	obs_data_set_int(s, "max_size_mb", 2048);
	replayOutput_ = obs_output_create("replay_buffer", "meikou_replay", s, nullptr);
	obs_data_release(s);
	if (!replayOutput_) {
		error = "無法建立精彩重播";
		return false;
	}
	obs_output_set_video_encoder(replayOutput_, videoEncoder_);
	obs_output_set_audio_encoder(replayOutput_, audioEncoder_, 0);
	signal_handler_connect(obs_output_get_signal_handler(replayOutput_), "saved", OnReplaySaved, this);
	if (!obs_output_start(replayOutput_)) {
		const char *le = obs_output_get_last_error(replayOutput_);
		error = std::string("精彩重播無法開始") + (le && *le ? std::string("：") + le : "");
		signal_handler_disconnect(obs_output_get_signal_handler(replayOutput_), "saved", OnReplaySaved, this);
		obs_output_release(replayOutput_);
		replayOutput_ = nullptr;
		return false;
	}
	replaySeconds_ = std::clamp(seconds, 5, 600);
	blog(LOG_INFO, "Replay buffer started: %d s in %s", replaySeconds_, directory.c_str());
	return true;
}

void Engine::StopReplayBuffer()
{
	if (!replayOutput_)
		return;
	if (obs_output_active(replayOutput_)) {
		obs_output_stop(replayOutput_);
		for (int i = 0; i < 300 && obs_output_active(replayOutput_); i++)
			os_sleep_ms(10);
		if (obs_output_active(replayOutput_))
			obs_output_force_stop(replayOutput_);
	}
	signal_handler_disconnect(obs_output_get_signal_handler(replayOutput_), "saved", OnReplaySaved, this);
	obs_output_release(replayOutput_);
	replayOutput_ = nullptr;
}

bool Engine::ReplayBufferActive() const
{
	return replayOutput_ && obs_output_active(replayOutput_);
}

bool Engine::SaveReplay()
{
	if (!ReplayBufferActive())
		return false;
	calldata_t cd = {};
	proc_handler_call(obs_output_get_proc_handler(replayOutput_), "save", &cd);
	calldata_free(&cd);
	return true;
}

std::string Engine::LastReplayPath() const
{
	if (!replayOutput_)
		return std::string();
	calldata_t cd = {};
	proc_handler_call(obs_output_get_proc_handler(replayOutput_), "get_last_replay", &cd);
	const char *p = calldata_string(&cd, "path");
	std::string out = p ? p : "";
	calldata_free(&cd);
	return out;
}

void Engine::OnReplaySaved(void *param, calldata_t *)
{
	auto *self = static_cast<Engine *>(param);
	const std::string path = self->LastReplayPath();
	blog(LOG_INFO, "Replay saved: %s", path.c_str());
	if (self->onReplaySaved)
		self->onReplaySaved(path);
}

Stats Engine::QueryStats()
{
	Stats s;
	if (cpu_)
		s.cpu = os_cpu_usage_info_query(cpu_);
	s.renderFps = obs_get_active_fps();
	s.laggedFrames = obs_get_lagged_frames();
	s.totalFrames = obs_get_total_frames();
	if (video_t *v = obs_get_video())
		s.skippedFrames = (int)video_output_get_skipped_frames(v);
	s.streaming = Streaming();
	s.recording = Recording();
	s.streamStartNs = streamStart_;
	s.recordStartNs = recordStart_;
	if (s.recording) {
		s.recordBytes = obs_output_get_total_bytes(recordOutput_);
		// 很忙的電腦上，寫檔程式回報的位元數會晚一點才更新：同時看檔案實際大小，取比較大的
		std::error_code ec;
		const auto onDisk = std::filesystem::file_size(std::filesystem::u8path(recordPath_), ec);
		if (!ec && onDisk > s.recordBytes)
			s.recordBytes = onDisk;
	}

	uint64_t now = os_gettime_ns();
	for (auto &t : targets_) {
		if (!t.output || !obs_output_active(t.output)) {
			t.kbps = 0;
			continue;
		}
		t.reconnecting = obs_output_reconnecting(t.output);
		t.dropped = obs_output_get_frames_dropped(t.output);
		t.frames = obs_output_get_total_frames(t.output);
		uint64_t bytes = obs_output_get_total_bytes(t.output);
		double secs = (double)(now - t.lastTime) / 1e9;
		if (secs > 0.2 && bytes >= t.lastBytes) {
			t.kbps = (double)(bytes - t.lastBytes) * 8.0 / 1000.0 / secs;
			t.lastBytes = bytes;
			t.lastTime = now;
		}
	}
	return s;
}

void Engine::OnOutputStart(void *data, calldata_t *cd)
{
	auto *self = static_cast<Engine *>(data);
	auto *out = static_cast<obs_output_t *>(calldata_ptr(cd, "output"));
	if (out == self->recordOutput_) {
		if (self->onOutputEvent)
			self->onOutputEvent(-1, "started", "錄影中");
		return;
	}
	int idx = self->TargetIndexOf(out);
	if (idx >= 0)
		self->targets_[idx].active = true;
	if (self->onOutputEvent)
		self->onOutputEvent(idx, "started", "推流中");
}

void Engine::OnOutputStop(void *data, calldata_t *cd)
{
	auto *self = static_cast<Engine *>(data);
	auto *out = static_cast<obs_output_t *>(calldata_ptr(cd, "output"));
	int code = (int)calldata_int(cd, "code");
	const char *le = out ? obs_output_get_last_error(out) : nullptr;
	std::string msg = StopMessage(code, le);
	blog(LOG_INFO, "Output '%s' stopped: code=%d %s", out ? obs_output_get_name(out) : "?", code, le ? le : "");
	if (out == self->recordOutput_) {
		self->recordRunning_ = false;
		if (self->onOutputEvent)
			self->onOutputEvent(-1, code == OBS_OUTPUT_SUCCESS ? "stopped" : "failed", msg);
		return;
	}
	int idx = self->TargetIndexOf(out);
	if (idx >= 0) {
		*self->targets_[idx].running = false;
		self->targets_[idx].active = false;
		self->targets_[idx].status = code == OBS_OUTPUT_SUCCESS ? "未推流" : msg;
	}
	if (self->onOutputEvent)
		self->onOutputEvent(idx, code == OBS_OUTPUT_SUCCESS ? "stopped" : "failed", msg);
}

void Engine::OnOutputReconnect(void *data, calldata_t *cd)
{
	auto *self = static_cast<Engine *>(data);
	int idx = self->TargetIndexOf(static_cast<obs_output_t *>(calldata_ptr(cd, "output")));
	const int wait = (int)calldata_int(cd, "timeout_sec");
	std::string msg = "連線中斷，正在自動重連…";
	if (idx >= 0) {
		Target &t = self->targets_[idx];
		t.reconnectWaitSec = wait;
		t.reconnectTries++;
		msg = "連線中斷，" + std::to_string(wait) + " 秒後自動重連（第 " + std::to_string(t.reconnectTries) + " 次）";
		t.status = msg;
	}
	if (self->onOutputEvent)
		self->onOutputEvent(idx, "reconnect", msg);
}

void Engine::OnOutputReconnected(void *data, calldata_t *cd)
{
	auto *self = static_cast<Engine *>(data);
	int idx = self->TargetIndexOf(static_cast<obs_output_t *>(calldata_ptr(cd, "output")));
	if (idx >= 0) {
		self->targets_[idx].status = "推流中";
		self->targets_[idx].reconnectTries = 0;
		self->targets_[idx].reconnectWaitSec = 0;
	}
	if (self->onOutputEvent)
		self->onOutputEvent(idx, "reconnected", "已重新連線");
}

// ---------------------------------------------------------------- 專案

void Engine::CreateDefaultAudio()
{
	obs_data_t *da = obs_data_create();
	obs_data_set_string(da, "device_id", "default");
	AddInput(platform::kAudioOut, "桌面音訊", da);
	obs_data_release(da);

	obs_data_t *mic = obs_data_create();
	obs_data_set_string(mic, "device_id", "default");
	if (Input *in = AddInput(platform::kAudioIn, "麥克風", mic))
		obs_source_set_muted(in->source, true);
	obs_data_release(mic);
}

std::string Engine::SaveProjectJson() const
{
	obs_data_t *root = obs_data_create();
	obs_data_set_int(root, "version", 2); // 2：內建圖卡改為自繪，大小等於圖卡本身

	obs_data_array_t *ins = obs_data_array_create();
	auto uidOf = [this](obs_source_t *src) {
		for (const auto &x : inputs_)
			if (x->source == src)
				return x->uid;
		return std::string();
	};
	for (const auto &in : inputs_) {
		obs_data_t *d = obs_data_create();
		obs_data_set_string(d, "uid", in->uid.c_str());
		obs_data_set_string(d, "name", in->name.c_str());
		obs_data_set_string(d, "type", in->typeId.c_str());
		if (!in->buttonColor.empty())
			obs_data_set_string(d, "button_color", in->buttonColor.c_str());

		// 圖層的位置與大小（單一訊號源只有一層；畫面組合有多層，由下到上）
		if (in->wrap) {
			obs_data_array_t *layers = obs_data_array_create();
			for (obs_sceneitem_t *item : SceneItems(in->wrap)) {
				if (Overlay *ov = OverlayBySource(obs_sceneitem_get_source(item))) {
					struct obs_transform_info info;
					obs_sceneitem_get_info2(item, &info);
					obs_data_t *l = obs_data_create();
					obs_data_set_string(l, "overlay", ov->uid.c_str());
					obs_data_set_double(l, "px", info.pos.x);
					obs_data_set_double(l, "py", info.pos.y);
					obs_data_set_double(l, "sx", info.scale.x);
					obs_data_set_double(l, "sy", info.scale.y);
					obs_data_set_int(l, "align", info.alignment);
					obs_data_set_bool(l, "visible", obs_sceneitem_visible(item));
					obs_data_array_push_back(layers, l);
					obs_data_release(l);
					continue;
				}
				const std::string su = uidOf(obs_sceneitem_get_source(item));
				if (su.empty())
					continue;
				const CanvasRect r = ItemRect(item);
				obs_data_t *l = obs_data_create();
				obs_data_set_string(l, "source", su.c_str());
				obs_data_set_double(l, "x", r.x0);
				obs_data_set_double(l, "y", r.y0);
				obs_data_set_double(l, "w", r.x1 - r.x0);
				obs_data_set_double(l, "h", r.y1 - r.y0);
				if (obs_sceneitem_get_bounds_type(item) == OBS_BOUNDS_STRETCH)
					obs_data_set_bool(l, "stretch", true); // 自由縮放過（不保持比例）
				obs_data_set_bool(l, "visible", obs_sceneitem_visible(item));
				obs_data_array_push_back(layers, l);
				obs_data_release(l);
			}
			obs_data_set_array(d, "layers", layers);
			obs_data_array_release(layers);
		}
		if (in->isScene) {
			obs_data_set_bool(d, "scene", true);
			obs_data_array_push_back(ins, d);
			obs_data_release(d);
			continue;
		}

		obs_data_t *st = obs_source_get_settings(in->source);
		obs_data_set_obj(d, "settings", st);
		obs_data_release(st);
		obs_data_set_bool(d, "muted", obs_source_muted(in->source));
		obs_data_set_double(d, "volume", obs_source_get_volume(in->source));
		obs_data_set_bool(d, "monitor", obs_source_get_monitoring_enabled(in->source));
		obs_data_set_bool(d, "enabled", obs_source_enabled(in->source));
		fx::SaveAudio(in->source, d); // 聲音效果與聲音延遲
		fx::SaveVideo(in->source, d); // 畫面效果
		obs_data_array_push_back(ins, d);
		obs_data_release(d);
	}
	obs_data_set_array(root, "inputs", ins);
	obs_data_array_release(ins);

	obs_data_array_t *ovs = obs_data_array_create();
	for (const auto &ov : overlays_) {
		obs_data_t *d = obs_data_create();
		obs_data_set_string(d, "uid", ov->uid.c_str());
		obs_data_set_string(d, "name", ov->name.c_str());
		obs_data_set_string(d, "kind", ov->kind.c_str());
		if (!ov->buttonColor.empty())
			obs_data_set_string(d, "button_color", ov->buttonColor.c_str());
		obs_data_set_string(d, "text1", ov->text1.c_str());
		obs_data_set_string(d, "text2", ov->text2.c_str());
		obs_data_set_string(d, "file", ov->file.c_str());
		obs_data_set_string(d, "style", ov->style.c_str());
		obs_data_set_string(d, "label", ov->label.c_str());
		obs_data_set_int(d, "color", ov->color);
		obs_data_set_int(d, "color2", ov->color2);
		obs_data_set_int(d, "text_color", ov->textColor);
		obs_data_set_bool(d, "seconds", ov->showSeconds);
		obs_data_set_bool(d, "h12", ov->h12);
		obs_data_set_bool(d, "date", ov->showDate);
		obs_data_set_int(d, "speed", ov->speed);
		obs_data_set_int(d, "opacity", ov->opacity);
		obs_data_set_int(d, "size", ov->size);
		obs_data_set_bool(d, "italic", ov->italic);
		obs_data_set_bool(d, "vertical", ov->vertical);
		obs_data_set_string(d, "text_pos", ov->textPos.c_str());
		obs_data_set_string(d, "decor", ov->decor.c_str());
		obs_data_set_int(d, "stroke_color", ov->strokeColor);
		struct vec2 pos, sc;
		obs_sceneitem_get_pos(ov->pvwItem, &pos);
		obs_sceneitem_get_scale(ov->pvwItem, &sc);
		obs_data_set_double(d, "x", pos.x);
		obs_data_set_double(d, "y", pos.y);
		obs_data_set_double(d, "scale", sc.x);
		obs_data_array_push_back(ovs, d);
		obs_data_release(d);
	}
	obs_data_set_array(root, "overlays", ovs);
	obs_data_array_release(ovs);

	obs_data_array_t *tgs = obs_data_array_create();
	for (const auto &t : targets_) {
		obs_data_t *d = obs_data_create();
		obs_data_set_string(d, "name", t.name.c_str());
		obs_data_set_string(d, "server", t.server.c_str());
		obs_data_set_string(d, "key", t.key.c_str());
		obs_data_set_bool(d, "enabled", t.enabled);
		obs_data_array_push_back(tgs, d);
		obs_data_release(d);
	}
	obs_data_set_array(root, "targets", tgs);
	obs_data_array_release(tgs);

	obs_data_set_string(root, "pvw", pvw_ ? pvw_->uid.c_str() : "");
	obs_data_set_string(root, "pgm", pgm_ ? pgm_->uid.c_str() : "");
	obs_data_set_string(root, "transition", transitionType_.c_str());
	obs_data_set_int(root, "transition_ms", transitionMs_);

	std::string json = obs_data_get_json_pretty(root);
	obs_data_release(root);
	return json;
}

void Engine::LoadProjectJson(const std::string &json)
{
	obs_data_t *root = obs_data_create_from_json(json.c_str());
	if (!root)
		return;

	auto applyBox = [](obs_sceneitem_t *item, obs_data_t *l) {
		if (!item || !obs_data_has_user_value(l, "w"))
			return;
		SetLayerBox(item, (float)obs_data_get_double(l, "x"), (float)obs_data_get_double(l, "y"),
			    (float)obs_data_get_double(l, "w"), (float)obs_data_get_double(l, "h"));
		if (obs_data_get_bool(l, "stretch"))
			obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_STRETCH);
		if (obs_data_has_user_value(l, "visible"))
			obs_sceneitem_set_visible(item, obs_data_get_bool(l, "visible"));
	};

	// 第一輪：訊號源；第二輪：畫面組合（圖層要參照已建立的訊號源）
	obs_data_array_t *ins = obs_data_get_array(root, "inputs");
	for (int pass = 0; pass < 1; pass++) { // 場景（第二輪）移到疊加素材建立之後
		for (size_t i = 0; ins && i < obs_data_array_count(ins); i++) {
			obs_data_t *d = obs_data_array_item(ins, i);
			const bool isScene = obs_data_get_bool(d, "scene");
			obs_data_array_t *layers = obs_data_get_array(d, "layers");
			if (pass == 0 && !isScene) {
				obs_data_t *st = obs_data_get_obj(d, "settings");
				Input *in = AddInput(obs_data_get_string(d, "type"), obs_data_get_string(d, "name"), st,
						     obs_data_get_string(d, "uid"));
				if (in) {
					in->buttonColor = obs_data_get_string(d, "button_color");
					obs_source_set_muted(in->source, obs_data_get_bool(d, "muted"));
					if (obs_data_has_user_value(d, "volume"))
						obs_source_set_volume(in->source, (float)obs_data_get_double(d, "volume"));
					if (obs_data_get_bool(d, "monitor"))
						obs_source_set_monitoring_enabled(in->source, true);
					if (obs_data_has_user_value(d, "enabled") && !obs_data_get_bool(d, "enabled"))
						obs_source_set_enabled(in->source, false);
					fx::LoadAudio(in->source, d);
					fx::LoadVideo(in->source, d);
					if (in->wrap && layers && obs_data_array_count(layers) == 1) {
						obs_data_t *l = obs_data_array_item(layers, 0);
						auto items = SceneItems(in->wrap);
						if (!items.empty())
							applyBox(items[0], l);
						obs_data_release(l);
					}
				}
				obs_data_release(st);
			}
			obs_data_array_release(layers);
			obs_data_release(d);
		}
	}

	obs_data_array_t *ovs = obs_data_get_array(root, "overlays");
	for (size_t i = 0; ovs && i < obs_data_array_count(ovs); i++) {
		obs_data_t *d = obs_data_array_item(ovs, i);
		GraphicSpec g;
		g.kind = obs_data_get_string(d, "kind");
		g.text1 = obs_data_get_string(d, "text1");
		g.text2 = obs_data_get_string(d, "text2");
		g.file = obs_data_get_string(d, "file");
		g.style = obs_data_get_string(d, "style");
		g.label = obs_data_get_string(d, "label");
		ApplyGraphicDefaults(g); // 舊專案沒有樣式時補上預設
		if (obs_data_has_user_value(d, "color"))
			g.color = (uint32_t)obs_data_get_int(d, "color");
		if (obs_data_has_user_value(d, "color2"))
			g.color2 = (uint32_t)obs_data_get_int(d, "color2");
		if (obs_data_has_user_value(d, "text_color"))
			g.textColor = (uint32_t)obs_data_get_int(d, "text_color");
		if (obs_data_has_user_value(d, "seconds"))
			g.showSeconds = obs_data_get_bool(d, "seconds");
		g.h12 = obs_data_get_bool(d, "h12");
		g.showDate = obs_data_get_bool(d, "date");
		if (obs_data_has_user_value(d, "speed"))
			g.speed = (int)obs_data_get_int(d, "speed");
		if (obs_data_has_user_value(d, "opacity"))
			g.opacity = (int)obs_data_get_int(d, "opacity");
		if (obs_data_has_user_value(d, "size"))
			g.size = (int)obs_data_get_int(d, "size");
		if (obs_data_has_user_value(d, "italic"))
			g.italic = obs_data_get_bool(d, "italic");
		g.vertical = obs_data_get_bool(d, "vertical");
		if (obs_data_has_user_value(d, "text_pos"))
			g.textPos = obs_data_get_string(d, "text_pos");
		if (obs_data_has_user_value(d, "decor"))
			g.decor = obs_data_get_string(d, "decor");
		if (obs_data_has_user_value(d, "stroke_color"))
			g.strokeColor = (uint32_t)obs_data_get_int(d, "stroke_color");
		Overlay *ov = AddOverlay(g, obs_data_get_string(d, "name"), obs_data_get_string(d, "uid"));
		if (ov)
			ov->buttonColor = obs_data_get_string(d, "button_color");
		// 第 1 版的內建圖卡是 1920×1080 的巢狀場景，舊的縮放比例不能沿用
		const bool oldLayout = obs_data_get_int(root, "version") < 2 && g.kind != "image";
		if (ov && !oldLayout && obs_data_has_user_value(d, "x")) {
			struct vec2 pos, sc;
			vec2_set(&pos, (float)obs_data_get_double(d, "x"), (float)obs_data_get_double(d, "y"));
			float s = (float)obs_data_get_double(d, "scale");
			vec2_set(&sc, s > 0 ? s : 1.0f, s > 0 ? s : 1.0f);
			for (obs_sceneitem_t *item : {ov->pvwItem, ov->pgmItem}) {
				obs_sceneitem_set_pos(item, &pos);
				obs_sceneitem_set_scale(item, &sc);
			}
		}
		obs_data_release(d);
	}
	obs_data_array_release(ovs);

	// 場景：圖層可以是訊號源，也可以是疊加素材
	for (size_t i = 0; ins && i < obs_data_array_count(ins); i++) {
		obs_data_t *d = obs_data_array_item(ins, i);
		if (obs_data_get_bool(d, "scene")) {
			obs_data_array_t *layers = obs_data_get_array(d, "layers");
			Input *sc = CreateScene(obs_data_get_string(d, "name"), obs_data_get_string(d, "uid"));
			if (sc)
				sc->buttonColor = obs_data_get_string(d, "button_color");
			for (size_t k = 0; sc && layers && k < obs_data_array_count(layers); k++) {
				obs_data_t *l = obs_data_array_item(layers, k);
				const char *ovUid = obs_data_get_string(l, "overlay");
				if (ovUid && *ovUid) {
					if (Overlay *ov = FindOverlay(ovUid)) {
						if (obs_sceneitem_t *item = obs_scene_add(sc->wrap, ov->source)) {
							AddLayerFade(item);
							struct vec2 pos, scale;
							vec2_set(&pos, (float)obs_data_get_double(l, "px"), (float)obs_data_get_double(l, "py"));
							vec2_set(&scale, (float)obs_data_get_double(l, "sx"), (float)obs_data_get_double(l, "sy"));
							obs_sceneitem_set_alignment(item, (uint32_t)obs_data_get_int(l, "align"));
							obs_sceneitem_set_pos(item, &pos);
							if (scale.x > 0 && scale.y > 0)
								obs_sceneitem_set_scale(item, &scale);
							obs_sceneitem_set_visible(item, !obs_data_has_user_value(l, "visible") ||
												obs_data_get_bool(l, "visible"));
						}
					}
				} else if (Input *src = FindInput(obs_data_get_string(l, "source"))) {
					applyBox(AddLayer(sc, src, true), l);
				}
				obs_data_release(l);
			}
			obs_data_array_release(layers);
		}
		obs_data_release(d);
	}
	obs_data_array_release(ins);

	targets_.clear();
	obs_data_array_t *tgs = obs_data_get_array(root, "targets");
	for (size_t i = 0; tgs && i < obs_data_array_count(tgs); i++) {
		obs_data_t *d = obs_data_array_item(tgs, i);
		Target t;
		t.name = obs_data_get_string(d, "name");
		t.server = obs_data_get_string(d, "server");
		t.key = obs_data_get_string(d, "key");
		t.enabled = obs_data_get_bool(d, "enabled");
		targets_.push_back(t);
		obs_data_release(d);
	}
	obs_data_array_release(tgs);

	const char *tr = obs_data_get_string(root, "transition");
	if (tr && *tr)
		SetTransitionType(tr);
	if (obs_data_has_user_value(root, "transition_ms"))
		transitionMs_ = (int)obs_data_get_int(root, "transition_ms");

	if (Input *pg = FindInput(obs_data_get_string(root, "pgm")); pg && pg->wrap) {
		obs_transition_set(transition_, obs_scene_get_source(pg->wrap));
		backupShowing_ = false;
		pgm_ = pg;
	}
	if (Input *pv = FindInput(obs_data_get_string(root, "pvw")); pv && pv->wrap)
		SetPreview(pv);
	else if (pvw_ == pgm_)
		SetPreview(nullptr);

	obs_data_release(root);
}

std::vector<Choice> Engine::ListProperty(const char *sourceId, const char *propName) const
{
	std::vector<Choice> list;
	obs_properties_t *props = obs_get_source_properties(sourceId);
	if (!props)
		return list;
	obs_property_t *p = obs_properties_get(props, propName);
	if (p && obs_property_list_format(p) == OBS_COMBO_FORMAT_STRING) {
		size_t count = obs_property_list_item_count(p);
		for (size_t i = 0; i < count; i++) {
			const char *name = obs_property_list_item_name(p, i);
			const char *value = obs_property_list_item_string(p, i);
			if (value && *value)
				list.push_back({value, name ? name : value});
		}
	}
	obs_properties_destroy(props);
	return list;
}

} // namespace meikou
