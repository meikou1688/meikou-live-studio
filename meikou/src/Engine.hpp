#pragma once

#include "GraphicsRender.hpp"

#include <obs.h>
#include <graphics/vec2.h>
#include <util/platform.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace meikou {


struct Choice {
	std::string id;
	std::string name;
};

// 一個訊號源。影像來源包在自己的場景裡（等比例填滿 1920×1080），
// 純音訊來源掛在 libobs 的輸出聲道上，不產生畫面。
struct Input {
	std::string uid;
	std::string name;
	std::string typeId;
	obs_source_t *source = nullptr;
	obs_scene_t *wrap = nullptr;
	bool audioOnly = false;
	bool isScene = false; // 畫面組合：wrap 裡放多個訊號源圖層（子母畫面、並排等）
	uint32_t channel = 0;
	std::string buttonColor; // 使用者自訂的按鍵顏色（#rrggbb），空字串＝預設
};

// 預覽畫面裡可以直接拖曳、縮放的東西：疊加素材，或預覽畫面裡的圖層
struct EditTarget {
	std::string overlayUid;
	int64_t layerId = 0;
	bool Valid() const { return !overlayUid.empty() || layerId != 0; }
	bool operator==(const EditTarget &o) const { return overlayUid == o.overlayUid && layerId == o.layerId; }
	bool operator!=(const EditTarget &o) const { return !(*this == o); }
};

// 場景裡的一層（給「場景內容」面板用），由上到下排列
struct LayerInfo {
	int64_t id = 0;
	std::string uid; // 訊號源或疊加素材的 uid
	std::string name;
	bool visible = true;
	bool isOverlay = false;
};

struct CanvasRect {
	float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

// 吸附：方框的起點、終點或中線，離某一條線在 tol 以內就吸過去。
// 回傳要移動的距離（沒吸到回傳 0）；guide 填入吸到的那條線，沒吸到時 hit 為 false。
float SnapOffset(float a0, float a1, const std::vector<float> &lines, float tol, float &guide, bool &hit);
// 單一個點（拖曳縮放的邊）吸到最近的線
float SnapPoint(float v, const std::vector<float> &lines, float tol, float &guide, bool &hit);

enum class OverlayState { Off, Preview, Program };

// 疊加素材（台標、人名條、跑馬燈、時鐘、圖片、文字）。
// 同一個來源同時放在「預覽疊加場景」與「播出疊加場景」，用顯示／隱藏切換。
struct Overlay : GraphicSpec {
	std::string uid;
	std::string name;
	obs_source_t *source = nullptr; // 疊加本體：內建圖卡（meikou_graphic）或圖片
	obs_source_t *t1 = nullptr, *t2 = nullptr, *bar = nullptr;
	obs_sceneitem_t *pvwItem = nullptr, *pgmItem = nullptr;
	OverlayState state = OverlayState::Off;
	std::string buttonColor; // 使用者自訂的按鍵顏色（#rrggbb），空字串＝預設
};

struct Target {
	std::string name;
	std::string server;
	std::string key;
	bool enabled = true;
	obs_output_t *output = nullptr;
	obs_service_t *service = nullptr;
	std::string status = "未推流";
	bool active = false;
	bool reconnecting = false;
	int reconnectTries = 0;   // 這次斷線已經重試幾次（接回來歸零）
	int reconnectWaitSec = 0; // 這次重試前要等幾秒
	// 從按下開始到 libobs 通知「已停止」之前都算使用中（連線中 libobs 還不算 active）
	std::shared_ptr<std::atomic<bool>> running = std::make_shared<std::atomic<bool>>(false);
	uint64_t stopRequestNs = 0; // 按下停止的時間，太久沒停就強制停止
	uint64_t lastBytes = 0;
	uint64_t lastTime = 0;
	double kbps = 0.0;
	int dropped = 0;
	int frames = 0;
};

struct EncodeConfig {
	std::string encoderId;
	int videoKbps = 6000;
	int audioKbps = 160;
	bool lowLatency = false; // 開啟時不用 B 幀和前瞻分析，畫面早零點幾秒，但同樣流量畫質明顯較差
	std::string codec = "h264"; // 推流的影像格式：h264、hevc、av1；後兩種只有全部目標都是 YouTube 時才用
	bool dynamicBitrate = true; // 上傳跟不上時先降碼率，不要一直掉格
	int delaySec = 0; // 推流延遲（秒）；WebRTC 不支援
};

// 推流方式由網址決定
enum class StreamProtocol { Rtmp, Srt, Whip };
StreamProtocol ProtocolOf(const std::string &server);
const char *ProtocolName(StreamProtocol p);

// 這個推流目標收不收 hevc／av1（Facebook、Twitch、SRT、WebRTC 和自訂伺服器一律用最通用的 H.264）
bool TargetTakesCodec(const std::string &server, const std::string &codec);
// 介面顯示用：h264 → H.264
const char *CodecName(const std::string &codec);

struct Stats {
	double cpu = 0.0;
	double renderFps = 0.0;
	uint32_t laggedFrames = 0;
	uint32_t totalFrames = 0;
	int skippedFrames = 0;
	bool streaming = false;
	bool recording = false;
	uint64_t recordBytes = 0;
	uint64_t recordStartNs = 0;
	uint64_t streamStartNs = 0;
};

class Engine {
public:
	Engine() = default;
	~Engine();
	Engine(const Engine &) = delete;
	Engine &operator=(const Engine &) = delete;

	bool Startup(const std::string &configDir, int fpsNum, int fpsDen, std::string &error);
	void Shutdown();
	bool ResetVideo(int fpsNum, int fpsDen, std::string &error);
	// 畫面引擎用哪一張顯示卡（libobs adapter 編號）；要在 Startup 之前設定，之後換要重開程式
	void SetAdapter(uint32_t index) { adapter_ = index; }
	uint32_t Adapter() const { return adapter_; }
	bool OutputsActive() const;
	void Tick(); // 每秒由介面呼叫：更新時鐘疊加、碼率統計

	// ---------- 訊號源 ----------
	Input *AddInput(const std::string &typeId, const std::string &name, obs_data_t *settings,
			const std::string &uid = std::string());
	void RemoveInput(const std::string &uid);
	void RenameInput(const std::string &uid, const std::string &name);
	Input *FindInput(const std::string &uid);
	const std::vector<std::unique_ptr<Input>> &Inputs() const { return inputs_; }
	std::vector<Input *> VideoInputs() const; // 單一影像訊號源（不含場景）
	std::vector<Input *> Scenes() const;
	bool HasAudio(const Input *in) const;

	// ---------- 畫面組合（多個訊號源疊在同一個畫面） ----------
	Input *CreateScene(const std::string &name, const std::string &uid = std::string());
	// 把訊號源疊到目前的預覽畫面上；預覽是單一訊號源時，自動建立新的畫面組合
	Input *ComposeOnPreview(Input *src);
	std::string NextSceneName() const;
	Input *DuplicateScene(const std::string &uid);
	// 把疊加素材加進場景（場景送出時一起上播出、撤回時一起撤回）
	obs_sceneitem_t *AddOverlayToScene(Input *scene, Overlay *ov);
	std::vector<LayerInfo> SceneLayers(Input *scene) const;
	void SetLayerVisible(Input *scene, int64_t layerId, bool visible);
	bool LayerVisible(Input *scene, int64_t layerId) const;
	obs_sceneitem_t *AddSourceToScene(Input *scene, Input *src);
	void LayerOrderIn(Input *scene, int64_t layerId, obs_order_movement movement);
	// 上一層／下一層：清單裡同一類（訊號源或疊加）的下一格；已經是同類的第一個／最後一個時，跨過一層另一類。
	// 一定會看得到變化；已經在最上層／最下層時回傳 false
	bool LayerStep(Input *scene, int64_t layerId, bool up);
	// 放到 aboveId 的下面、belowId 的上面（0＝沒有），移動的距離最短；位置沒變回傳 false
	bool LayerMoveBetween(Input *scene, int64_t layerId, int64_t aboveId, int64_t belowId);
	// 場景換到第 index 個（從 0 開始，不算自己）；位置沒變回傳 false
	bool MoveScene(const std::string &uid, int index);
	void LayerResetIn(Input *scene, int64_t layerId); // 訊號源＝填滿畫面；疊加＝回到預設位置
	void LayerRemoveIn(Input *scene, int64_t layerId);
	Overlay *OverlayBySource(obs_source_t *source) const;

	// ---------- 切換 ----------
	void SetPreview(Input *in);
	Input *Preview() const { return pvw_; }
	Input *Program() const { return pgm_; }
	void Cut();  // 直切送出／撤回
	void Auto(); // 轉場送出／撤回
	bool WillWithdraw() const { return !pvw_ && pgm_; } // 下一次按送出是「撤回」
	bool SetTransitionType(const std::string &typeId);
	const std::string &TransitionType() const { return transitionType_; }
	void SetTransitionDuration(int ms) { transitionMs_ = ms; }
	int TransitionDuration() const { return transitionMs_; }
	std::vector<Choice> TransitionTypes() const;

	// ---------- 斷線備用影片（見 BackupCover.hpp） ----------
	// 蓋住播出畫面，但不改變預覽／播出是哪一個；導播自己切換時會自動結束
	std::vector<Input *> OnAirInputs() const; // 播出畫面裡顯示中的訊號源（場景會展開）
	bool PrepareBackup(const std::string &file, const std::string &card, float volume);
	bool BackupReady() const { return backup_ != nullptr; }
	bool ShowBackup();
	void HideBackup();
	bool BackupShowing() const { return backupShowing_; }
	void TickBackup(); // 影片沒有畫面（音樂、檔案打不開）時改顯示圖卡
	void ReleaseBackup();

	// 預覽視窗的繪製（在繪圖執行緒）；handleSize 是控制點大小（1920×1080 座標）
	void RenderPreview(float handleSize);

	// ---------- 預覽畫面裡的編輯（座標都是 1920×1080） ----------
	EditTarget HitPreview(float x, float y);
	std::vector<EditTarget> HitPreviewAll(float x, float y);
	bool TargetRect(const EditTarget &t, CanvasRect &r);
	// 吸附用的線（畫布座標）：畫面四邊與中線、預覽裡其他看得到的圖層的邊與中線
	void SnapLines(const EditTarget &exclude, std::vector<float> &xs, std::vector<float> &ys);
	bool IsLocked(const EditTarget &t); // 填滿整個畫面的圖層不能直接拖動，避免誤觸
	void MoveTarget(const EditTarget &t, float dx, float dy);
	// handle：0 左上、1 右上、2 右下、3 左下（角落），4 上、5 右、6 下、7 左（四邊中間）
	// 角落預設等比例；freeform（按住 Shift）＝自由縮放。四邊中間的控制點只拉寬或只拉高。
	void ResizeTarget(const EditTarget &t, int handle, float mx, float my, bool freeform = false);
	bool IsStretched(const EditTarget &t);     // 已經不是原始比例（被拉寬或拉高）
	void LayerKeepAspect(const EditTarget &t); // 恢復原始比例（留在目前的方框裡）
	void ScaleTarget(const EditTarget &t, float factor);
	void SetSelection(const EditTarget &t);
	EditTarget Selection() const;
	std::string TargetName(const EditTarget &t);
	void LayerOrder(const EditTarget &t, obs_order_movement movement);
	void LayerFill(const EditTarget &t);
	void LayerRemove(const EditTarget &t);
	obs_source_t *PreviewOverlayScene() const { return pvwOverlay_ ? obs_scene_get_source(pvwOverlay_) : nullptr; }

	// ---------- 疊加 ----------
	Overlay *AddOverlay(const GraphicSpec &spec, const std::string &name, const std::string &uid = std::string());
	void UpdateOverlay(Overlay *ov);
	void RemoveOverlay(const std::string &uid);
	void ToggleOverlay(const std::string &uid, bool direct);
	Overlay *FindOverlay(const std::string &uid);
	const std::vector<std::unique_ptr<Overlay>> &Overlays() const { return overlays_; }
	void ResetOverlayPosition(Overlay *ov);
	void SetSelectedOverlay(const std::string &uid);

	// ---------- 輸出 ----------
	std::vector<Choice> VideoEncoders() const;
	// 選了 h264Id 這個編碼器時，編 codec（hevc／av1）要用哪個硬體編碼器；沒有就回傳空字串
	std::string EncoderForCodec(const std::string &h264Id, const std::string &codec) const;
	std::string ActiveCodec() const; // 目前編碼器的格式：h264、hevc、av1；沒有編碼器時是空字串
	std::vector<Target> &Targets() { return targets_; }
	bool StartStreaming(const EncodeConfig &cfg, std::string &error);
	void StopStreaming();
	bool Streaming() const;
	bool StartRecording(const EncodeConfig &cfg, const std::string &path, std::string &error);
	void StopRecording();
	bool Recording() const;

	// ---------- 精彩重播（保留最近 N 秒，按一下存成檔案） ----------
	bool StartReplayBuffer(const EncodeConfig &cfg, int seconds, const std::string &directory, std::string &error);
	void StopReplayBuffer();
	bool ReplayBufferActive() const;
	bool SaveReplay();               // 存檔是非同步的，存好會呼叫 onReplaySaved
	std::string LastReplayPath() const;
	std::function<void(const std::string &path)> onReplaySaved; // 在 libobs 的執行緒呼叫

	// ---------- 虛擬攝影機（Windows：Meikou Virtual Camera） ----------
	bool StartVirtualCam(std::string &error);
	void StopVirtualCam();
	bool VirtualCamActive() const;

	// ---------- NDI 輸出（把播出畫面送到區網） ----------
	bool StartNdiOutput(const std::string &name, std::string &error);
	void StopNdiOutput();
	bool NdiOutputActive() const;
	uint64_t NdiOutputFrameCount() const;
	const std::string &NdiOutputName() const { return ndiName_; }
	std::string RecordingPath() const { return recordPath_; }
	Stats QueryStats();

	std::function<void(int targetIndex, const std::string &kind, const std::string &message)> onOutputEvent;

	// ---------- 專案 ----------
	std::string SaveProjectJson() const;
	void LoadProjectJson(const std::string &json);
	void CreateDefaultAudio();

	std::vector<Choice> ListProperty(const char *sourceId, const char *propName) const;

private:
	bool EnsureEncoders(const EncodeConfig &cfg, std::string &error);
	void ReleaseEncodersIfIdle();
	void ReleaseTarget(Target &t);
	void ApplyOverlayState(Overlay *ov);
	void BuildOverlaySource(Overlay *ov);
	void RefreshGraphic(Overlay *ov);
	uint32_t NextAudioChannel() const;
	std::vector<obs_sceneitem_t *> TargetItems(const EditTarget &t);
	obs_sceneitem_t *AddLayer(Input *scene, Input *src, bool fullscreen);
	void SwapPreviewProgram(bool animated);
	obs_source_t *ProgramSource() const; // 播出的畫面；沒有播出時是黑畫面
	void TransitionTo(obs_source_t *dst, bool animated);
	void RestartMediaOnSend(obs_scene_t *scene);
	std::string NewUid(const char *prefix);

	static void OnOutputStart(void *data, calldata_t *cd);
	static void OnOutputStop(void *data, calldata_t *cd);
	static void OnOutputReconnect(void *data, calldata_t *cd);
	static void OnOutputReconnected(void *data, calldata_t *cd);
	int TargetIndexOf(obs_output_t *out) const;

	bool started_ = false;
	std::vector<std::unique_ptr<Input>> inputs_;
	std::vector<std::unique_ptr<Overlay>> overlays_;
	std::vector<Target> targets_;

	mutable std::mutex previewMutex_;
	Input *pvw_ = nullptr;
	Input *pgm_ = nullptr;
	obs_scene_t *black_ = nullptr;
	obs_source_t *transition_ = nullptr;
	std::string transitionType_ = "fade_transition";
	int transitionMs_ = 500;

	obs_scene_t *backup_ = nullptr;
	obs_source_t *backupMedia_ = nullptr; // 由 backup_ 場景持有
	obs_sceneitem_t *backupCard_ = nullptr;
	bool backupShowing_ = false;
	uint64_t backupShownNs_ = 0;

	obs_scene_t *pvwOverlay_ = nullptr;
	obs_scene_t *pgmOverlay_ = nullptr;
	obs_source_t *overlayFade_ = nullptr;
	EditTarget selection_;

	obs_encoder_t *videoEncoder_ = nullptr;
	bool encoderLowLatency_ = false; // videoEncoder_ 是不是用低延遲設定建立的
	obs_encoder_t *audioEncoder_ = nullptr;
	obs_encoder_t *opusEncoder_ = nullptr; // WebRTC（WHIP）用
	obs_output_t *recordOutput_ = nullptr;
	obs_output_t *ndiOutput_ = nullptr;
	obs_output_t *replayOutput_ = nullptr;
	obs_output_t *vcamOutput_ = nullptr;
	uint32_t adapter_ = 0;
	int replaySeconds_ = 20;
	static void OnReplaySaved(void *param, calldata_t *cd);
	std::string ndiName_;
	std::atomic<bool> recordRunning_{false};
	uint64_t recordStopRequestNs_ = 0;
	void ForceStopStuckOutputs();
	void StopNdiOutputNow();
	std::string recordPath_;
	uint64_t recordStart_ = 0;
	uint64_t streamStart_ = 0;

	os_cpu_usage_info_t *cpu_ = nullptr;
	uint64_t uidCounter_ = 0;
};

} // namespace meikou
