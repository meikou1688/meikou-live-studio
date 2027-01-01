// 自動巡檢：meikou-live-studio --selftest --report <json> [--shots <資料夾>] [--rtmp <網址>]
// 不開主畫面也能逐項檢查引擎功能，最後再開主視窗截圖。結果寫成 JSON，結束代碼＝失敗項目數。
#include "SelfTest.hpp"
#include "Display.hpp"
#include "StoreEdition.hpp"
#include "Updater.hpp"
#include "NetMedia.hpp"
#include "MediaControl.hpp"
#include "NdiOutput.hpp"
#include "NdiRuntime.hpp"
#include "NdiSource.hpp"

#include "AudioEffects.hpp"
#include "VideoEffects.hpp"
#include "VideoEffectsDialog.hpp"
#include "Projector.hpp"
#include "MeetingDialog.hpp"
#include "VirtualCam.hpp"
#include "Engine.hpp"
#include "Gpu.hpp"
#include "GraphicSource.hpp"
#include "GraphicsRender.hpp"
#include "Log.hpp"
#include "MainWindow.hpp"
#include "OverlayDialog.hpp"
#include "Platform.hpp"
#include "PhoneDialog.hpp"
#include "BackupCover.hpp"
#include "PhoneLink.hpp"
#include "RowButton.hpp"
#include "UiAudit.hpp"
#include "Tailnet.hpp"
#include "FfmpegLog.hpp"
#include "RemoteAccess.hpp"

#include <QApplication>
#include <QDir>
#include <QPainter>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHostAddress>
#include <QGroupBox>
#include <QScreen>
#include <QGuiApplication>
#include <QJsonArray>
#include <QSpinBox>
#include <QLabel>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QNetworkDatagram>
#include <QProcess>
#include <QUrl>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QScrollArea>
#include <QTabWidget>
#include <QPushButton>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QUdpSocket>

#include <util/base.h>
#include <util/platform.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <cstring>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

namespace meikou {

namespace {

struct Report {
	QJsonArray checks;
	int passed = 0, failed = 0, warnings = 0;
	QString section;

	void Section(const QString &s) { section = s; }
	bool Check(const QString &name, bool ok, const QString &detail = QString(), bool warnOnly = false)
	{
		QJsonObject o;
		o["section"] = section;
		o["name"] = name;
		o["result"] = ok ? QStringLiteral("pass") : (warnOnly ? QStringLiteral("warn") : QStringLiteral("fail"));
		if (!detail.isEmpty())
			o["detail"] = detail;
		checks.append(o);
		if (ok)
			passed++;
		else if (warnOnly)
			warnings++;
		else
			failed++;
		blog(ok ? LOG_INFO : LOG_WARNING, "[selftest] %s / %s: %s %s", section.toUtf8().constData(),
		     name.toUtf8().constData(), ok ? "PASS" : (warnOnly ? "WARN" : "FAIL"), detail.toUtf8().constData());
		return ok;
	}
};

// 巡檢用的測試音源：持續送出 1 kHz 正弦波（振幅 0.5），用來量混音台的靜音、音量、關閉
constexpr const char *kToneId = "meikou_selftest_tone";

struct Tone {
	obs_source_t *source = nullptr;
	std::thread thread;
	std::atomic<bool> stop{false};
};

void RegisterToneSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kToneId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_AUDIO;
	info.get_name = [](void *) -> const char * { return "Self-test tone"; };
	info.create = [](obs_data_t *, obs_source_t *source) -> void * {
		auto *t = new Tone;
		t->source = source;
		t->thread = std::thread([t] {
			constexpr uint32_t kFrames = 480; // 10 ms
			std::vector<float> buf(kFrames);
			double phase = 0.0;
			uint64_t ts = os_gettime_ns();
			while (!t->stop) {
				for (uint32_t i = 0; i < kFrames; i++) {
					buf[i] = 0.5f * (float)std::sin(phase);
					phase += 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;
				}
				obs_source_audio a = {};
				a.data[0] = reinterpret_cast<const uint8_t *>(buf.data());
				a.data[1] = reinterpret_cast<const uint8_t *>(buf.data());
				a.frames = kFrames;
				a.speakers = SPEAKERS_STEREO;
				a.format = AUDIO_FORMAT_FLOAT_PLANAR;
				a.samples_per_sec = 48000;
				a.timestamp = ts;
				obs_source_output_audio(t->source, &a);
				ts += 10000000ull;
				if (ts > os_gettime_ns())
					os_sleepto_ns(ts);
			}
		});
		return t;
	};
	info.destroy = [](void *data) {
		auto *t = static_cast<Tone *>(data);
		t->stop = true;
		if (t->thread.joinable())
			t->thread.join();
		delete t;
	};
	obs_register_source(&info);
}

// 量播出混音（第一軌）的音量：左聲道的 RMS
struct AudioMeter {
	std::mutex mutex;
	double sum = 0.0;
	uint64_t count = 0;
	static void Callback(void *param, size_t, struct audio_data *data)
	{
		auto *m = static_cast<AudioMeter *>(param);
		if (!data || !data->data[0])
			return;
		const float *p = reinterpret_cast<const float *>(data->data[0]);
		double s = 0.0;
		for (uint32_t i = 0; i < data->frames; i++)
			s += (double)p[i] * p[i];
		std::lock_guard<std::mutex> lock(m->mutex);
		m->sum += s;
		m->count += data->frames;
	}
	void Reset()
	{
		std::lock_guard<std::mutex> lock(mutex);
		sum = 0.0;
		count = 0;
	}
	double Rms()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return count ? std::sqrt(sum / (double)count) : 0.0;
	}
};

// 專案存檔的「內容」：依 uid 排序、去掉訊號源內部設定、數字取到小數一位，用來比對重新開啟前後是否一樣
QString NormalizedProject(const std::string &json)
{
	const QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(json)).object();
	std::function<QJsonValue(const QJsonValue &)> norm = [&](const QJsonValue &v) -> QJsonValue {
		if (v.isDouble())
			return std::round(v.toDouble() * 10.0) / 10.0;
		if (v.isArray()) {
			QJsonArray out;
			for (const auto &x : v.toArray())
				out.append(norm(x));
			return out;
		}
		if (v.isObject()) {
			QJsonObject out;
			const QJsonObject o = v.toObject();
			for (auto it = o.begin(); it != o.end(); ++it)
				if (it.key() != QLatin1String("settings"))
					out[it.key()] = norm(it.value());
			return out;
		}
		return v;
	};
	auto sorted = [&](const QString &key) {
		QList<QJsonObject> items;
		for (const auto &v : root.value(key).toArray())
			items.append(norm(v).toObject());
		std::sort(items.begin(), items.end(), [](const QJsonObject &a, const QJsonObject &b) {
			return a.value(QStringLiteral("uid")).toString() < b.value(QStringLiteral("uid")).toString();
		});
		QJsonArray out;
		for (const auto &o : items)
			out.append(o);
		return out;
	};
	QJsonObject out;
	out[QStringLiteral("inputs")] = sorted(QStringLiteral("inputs"));
	out[QStringLiteral("overlays")] = sorted(QStringLiteral("overlays"));
	return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
}

// 從輸出端抓畫面（RGBA），用來確認播出畫面的顏色
struct FrameGrab {
	std::mutex mutex;
	std::vector<uint8_t> rgba;
	uint32_t w = 1920, h = 1080, linesize = 0;
	uint64_t frames = 0;

	static void Callback(void *param, struct video_data *frame)
	{
		auto *g = static_cast<FrameGrab *>(param);
		std::lock_guard<std::mutex> lock(g->mutex);
		g->linesize = frame->linesize[0];
		g->rgba.assign(frame->data[0], frame->data[0] + (size_t)g->linesize * g->h);
		g->frames++;
	}

	QColor Average(int x0, int y0, int x1, int y1)
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (rgba.empty())
			return QColor();
		double r = 0, gsum = 0, b = 0;
		int n = 0;
		for (int y = y0; y < y1; y += 4) {
			const uint8_t *row = rgba.data() + (size_t)y * linesize;
			for (int x = x0; x < x1; x += 4) {
				r += row[x * 4 + 0];
				gsum += row[x * 4 + 1];
				b += row[x * 4 + 2];
				n++;
			}
		}
		if (!n)
			return QColor();
		return QColor((int)(r / n), (int)(gsum / n), (int)(b / n));
	}

	QImage Image()
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (rgba.empty())
			return QImage();
		QImage img((int)w, (int)h, QImage::Format_RGBA8888);
		for (uint32_t y = 0; y < h; y++)
			std::memcpy(img.scanLine((int)y), rgba.data() + (size_t)y * linesize, (size_t)w * 4);
		return img.convertToFormat(QImage::Format_RGB32);
	}
};

QString Rgb(const QColor &c)
{
	return QStringLiteral("rgb(%1,%2,%3)").arg(c.red()).arg(c.green()).arg(c.blue());
}

bool Near(const QColor &c, int r, int g, int b, int tol = 60)
{
	return c.isValid() && std::abs(c.red() - r) <= tol && std::abs(c.green() - g) <= tol && std::abs(c.blue() - b) <= tol;
}

QString RectText(const CanvasRect &r)
{
	return QStringLiteral("(%1,%2)-(%3,%4)").arg(r.x0, 0, 'f', 0).arg(r.y0, 0, 'f', 0).arg(r.x1, 0, 'f', 0).arg(r.y1, 0, 'f', 0);
}

size_t LayerCount(Input *scene)
{
	size_t n = 0;
	if (!scene || !scene->wrap)
		return 0;
	obs_scene_enum_items(
		scene->wrap,
		[](obs_scene_t *, obs_sceneitem_t *, void *p) {
			(*static_cast<size_t *>(p))++;
			return true;
		},
		&n);
	return n;
}

Input *AddColor(Engine &e, const char *name, uint32_t abgr)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "color", abgr);
	obs_data_set_int(s, "width", 1920);
	obs_data_set_int(s, "height", 1080);
	Input *in = e.AddInput("color_source_v3", name, s);
	obs_data_release(s);
	return in;
}

} // namespace

int RunSelfTest(QApplication &app, const QString &configDir, const QString &reportPath, const QString &shotsDir,
		const QString &rtmpUrl)
{
	Report rep;
	QDir().mkpath(shotsDir);
	QElapsedTimer clock;
	clock.start();

	Engine engine;
	std::mutex evMutex;
	std::vector<std::pair<int, std::string>> events;
	engine.onOutputEvent = [&](int index, const std::string &kind, const std::string &msg) {
		std::lock_guard<std::mutex> lock(evMutex);
		events.emplace_back(index, kind + (msg.empty() ? std::string() : ": " + msg));
	};
	auto eventSeen = [&](int index, const std::string &prefix) {
		std::lock_guard<std::mutex> lock(evMutex);
		for (const auto &ev : events)
			if (ev.first == index && ev.second.rfind(prefix, 0) == 0)
				return true;
		return false;
	};
	qint64 lastTick = 0;
	auto pump = [&](int ms) {
		QElapsedTimer t;
		t.start();
		while (t.elapsed() < ms) {
			app.processEvents(QEventLoop::AllEvents, 20);
			if (clock.elapsed() - lastTick >= 1000) {
				engine.Tick();
				engine.QueryStats();
				lastTick = clock.elapsed();
			}
			QThread::msleep(10);
		}
	};
	auto waitFor = [&](const std::function<bool()> &cond, int timeoutMs) {
		QElapsedTimer t;
		t.start();
		while (t.elapsed() < timeoutMs) {
			if (cond())
				return true;
			pump(50);
		}
		return cond();
	};

	// ------------------------------------------------ 啟動
	rep.Section(QStringLiteral("啟動"));
	{
		// 顯示卡選擇：筆電的內顯＋獨立顯示卡要選獨立顯示卡（使用者的內顯舊驅動讓轉場出現灰影）
		std::vector<gpu::Adapter> laptop(3);
		laptop[0].index = 0;
		laptop[0].name = "Intel(R) UHD Graphics";
		laptop[0].dedicated = 128ull << 20;
		laptop[0].vendor = 0x8086;
		laptop[1].index = 1;
		laptop[1].name = "NVIDIA GeForce RTX 4060 Laptop GPU";
		laptop[1].dedicated = 8ull << 30;
		laptop[1].vendor = 0x10DE;
		laptop[2].index = 2;
		laptop[2].name = "Microsoft Basic Render Driver";
		laptop[2].software = true;
		std::string why;
		const uint32_t autoPick = gpu::Choose(-1, laptop, why);
		const uint32_t userPick = gpu::Choose(0, laptop, why);
		const uint32_t gonePick = gpu::Choose(7, laptop, why);
		rep.Check(QStringLiteral("顯示卡：自動選獨立顯示卡、可以手動指定、指定的不在就改回自動"),
			  autoPick == 1 && userPick == 0 && gonePick == 1,
			  QStringLiteral("自動 %1、指定 %2、不在 %3").arg(autoPick).arg(userPick).arg(gonePick));
		const auto real = gpu::List();
		const uint32_t realPick = gpu::Choose(-1, real, why);
#ifdef _WIN32
		const bool realOk = !real.empty() && std::any_of(real.begin(), real.end(), [&](const gpu::Adapter &a) {
			return a.index == realPick;
		});
#else
		const bool realOk = real.empty() && realPick == 0;
#endif
		QStringList names;
		for (const auto &a : real)
			names << QString::fromStdString(a.name);
		rep.Check(QStringLiteral("顯示卡：列出這台電腦的顯示卡並選出一張"), realOk,
			  QStringLiteral("%1 → %2").arg(names.join(QStringLiteral("、")), QString::fromStdString(why)));
		engine.SetAdapter(realPick);
	}
	std::string err;
	const bool started = engine.Startup(configDir.toUtf8().toStdString(), 30, 1, err);
	rep.Check(QStringLiteral("引擎啟動（1920×1080 30fps）"), started, QString::fromUtf8(err.c_str()));
	if (!started) {
		QJsonObject root;
		root["checks"] = rep.checks;
		root["failed"] = rep.failed;
		QFile f(reportPath);
		if (f.open(QIODevice::WriteOnly))
			f.write(QJsonDocument(root).toJson());
		return 1;
	}

	struct Need {
		const char *id;
		const char *label;
		bool required;
	};
	const Need needs[] = {
		{"color_source_v3", "純色", true},
		{"image_source", "圖片", true},
		{"ffmpeg_source", "影片／網路串流", true},
		{platform::kText, "文字", true},
		{platform::kCamera, "攝影機／擷取卡", true},
		{platform::kScreen, "螢幕擷取", true},
		{platform::kAudioIn, "麥克風", true},
		{platform::kAudioOut, "系統聲音", true},
		{kGraphicSourceId, "內建圖卡", true},
		{"fade_transition", "淡入淡出轉場", true},
		{"rtmp_output", "RTMP 推流", true},
		{"ffmpeg_muxer", "錄影", true},
	};
	for (const auto &n : needs) {
		const char *dn = obs_source_get_display_name(n.id);
		bool ok = dn != nullptr;
		if (!ok && (std::strcmp(n.id, "rtmp_output") == 0 || std::strcmp(n.id, "ffmpeg_muxer") == 0))
			ok = obs_output_get_display_name(n.id) != nullptr;
		rep.Check(QStringLiteral("模組：%1").arg(QString::fromUtf8(n.label)), ok, QString::fromUtf8(n.id));
	}
	QStringList enc;
	bool haveX264 = false;
	for (const auto &e : engine.VideoEncoders()) {
		enc << QString::fromUtf8(e.name.c_str());
		haveX264 = haveX264 || e.id == "obs_x264";
	}
	rep.Check(QStringLiteral("視訊編碼器"), !enc.isEmpty(), enc.join(QStringLiteral("、")));
	rep.Check(QStringLiteral("x264 軟體編碼器（沒有顯卡時的備援）"), haveX264);
	rep.Check(QStringLiteral("內建字型 思源黑體"),
		  QFontDatabase::families().contains(QStringLiteral("Noto Sans TC")),
		  QStringLiteral("字型資料夾要跟著程式安裝"));

	FrameGrab grab;
	struct video_scale_info conv = {};
	conv.format = VIDEO_FORMAT_RGBA;
	conv.width = 1920;
	conv.height = 1080;
	conv.range = VIDEO_RANGE_FULL;
	conv.colorspace = VIDEO_CS_DEFAULT;
	// 每 5 格取一格。每格都轉成 1080p RGBA 再複製，在很慢的測試機要 70 毫秒以上，比一格（33 毫秒）還久；
	// libobs 會把來不及處理的格數加到佇列最後一格、重複送同一張畫面，越積越多，取樣就停在幾分鐘前的畫面
	// （m2.147 的 Windows 巡檢因此逾時）。libobs 會在轉換前就跳過不取的格，所以重複的格也不花時間。
	obs_add_raw_video_callback2(&conv, 5, FrameGrab::Callback, &grab);
	const bool framesOk = waitFor([&] { return grab.frames > 10; }, 5000);
	rep.Check(QStringLiteral("輸出畫面持續產生"), framesOk, QStringLiteral("%1 格").arg(grab.frames));

	// 等畫面變成指定顏色（測試機較慢時輸出會晚幾格）
	auto waitColor = [&](int x0, int y0, int x1, int y1, int r, int g, int b, int tol) {
		QColor c;
		waitFor([&] {
			c = grab.Average(x0, y0, x1, y1);
			return Near(c, r, g, b, tol);
		}, 3000);
		return c;
	};

	// ------------------------------------------------ 訊號源
	rep.Section(QStringLiteral("訊號源"));
	Input *red = AddColor(engine, "測試紅", 0xFF0000FF);   // ABGR
	Input *blue = AddColor(engine, "測試藍", 0xFFFF0000);
	rep.Check(QStringLiteral("新增純色訊號源"), red && blue);
	obs_data_t *ts = obs_data_create();
	obs_data_set_string(ts, "text", "Meikou 巡檢");
	Input *text = engine.AddInput(platform::kText, "測試文字", ts);
	obs_data_release(ts);
	rep.Check(QStringLiteral("新增文字訊號源"), text != nullptr);
	const QString imgPath = QDir(configDir).filePath(QStringLiteral("selftest-logo.png"));
	QFile::copy(QStringLiteral(":/meikou/round.png"), imgPath);
	obs_data_t *is = obs_data_create();
	obs_data_set_string(is, "file", imgPath.toUtf8().constData());
	Input *image = engine.AddInput("image_source", "測試圖片", is);
	obs_data_release(is);
	pump(300);
	rep.Check(QStringLiteral("新增圖片訊號源並讀到圖"), image && obs_source_get_width(image->source) > 0,
		  image ? QStringLiteral("%1×%2").arg(obs_source_get_width(image->source)).arg(obs_source_get_height(image->source))
			: QString());
	engine.CreateDefaultAudio();
	int audioCount = 0;
	for (const auto &in : engine.Inputs())
		if (in->audioOnly)
			audioCount++;
	rep.Check(QStringLiteral("開啟時自動加入系統聲音與麥克風"), audioCount >= 2, QStringLiteral("%1 軌").arg(audioCount));
	bool audioInBus = false;
	for (Input *in : engine.VideoInputs())
		audioInBus = audioInBus || in->audioOnly;
	rep.Check(QStringLiteral("純音訊來源不會出現在畫面切換列"), !audioInBus);

	// ------------------------------------------------ 場景與圖層
	rep.Section(QStringLiteral("場景"));
	engine.SetPreview(red);
	Input *base = engine.Preview();
	Input *scene = engine.CreateScene(engine.NextSceneName());
	engine.SetPreview(scene);
	engine.ComposeOnPreview(base); // 新增場景時拿預覽中的訊號源當底圖
	engine.ComposeOnPreview(blue); // 再疊一個子母畫面
	rep.Check(QStringLiteral("新增場景並放入兩個訊號源"), scene && LayerCount(scene) == 2,
		  QStringLiteral("%1 層").arg(LayerCount(scene)));
	const std::vector<Input *> sources = engine.VideoInputs();
	rep.Check(QStringLiteral("場景獨立於訊號源列表"),
		  engine.Scenes().size() == 1 && std::find(sources.begin(), sources.end(), scene) == sources.end());

	EditTarget pip = engine.HitPreview(1500, 860);
	CanvasRect r0;
	const bool pipOk = pip.layerId != 0 && engine.TargetRect(pip, r0) && (r0.x1 - r0.x0) < 1000;
	rep.Check(QStringLiteral("子母畫面在右下角、可以點選"), pipOk, RectText(r0));
	EditTarget baseLayer = engine.HitPreview(200, 200);
	{
		// 子母畫面底下還有主畫面：同一點可以依序選到兩層
		const auto stack = engine.HitPreviewAll(1500, 860);
		rep.Check(QStringLiteral("疊在一起的圖層都點得到（上層→下層）"),
			  stack.size() >= 2 && stack.front() == pip && stack.back() == baseLayer,
			  QStringLiteral("這一點有 %1 層").arg(stack.size()));
	}
	rep.Check(QStringLiteral("填滿畫面的底圖鎖定，不會被誤拖"), baseLayer.Valid() && engine.IsLocked(baseLayer));

	engine.MoveTarget(pip, -300, -200);
	CanvasRect r1;
	engine.TargetRect(pip, r1);
	rep.Check(QStringLiteral("拖曳移動圖層"), std::fabs((r1.x0 - r0.x0) + 300) < 2 && std::fabs((r1.y0 - r0.y0) + 200) < 2,
		  RectText(r1));
	engine.ResizeTarget(pip, 2, r1.x1 + 160, r1.y1 + 90); // 拖右下角放大
	CanvasRect r2;
	engine.TargetRect(pip, r2);
	const double ratio1 = (r1.x1 - r1.x0) / std::max(1.0f, r1.y1 - r1.y0), ratio2 = (r2.x1 - r2.x0) / std::max(1.0f, r2.y1 - r2.y0);
	rep.Check(QStringLiteral("拖角落等比例縮放，對角固定"),
		  (r2.x1 - r2.x0) > (r1.x1 - r1.x0) + 100 && std::fabs(ratio1 - ratio2) < 0.02 && std::fabs(r2.x0 - r1.x0) < 2 &&
			  std::fabs(r2.y0 - r1.y0) < 2,
		  RectText(r2));
	engine.ScaleTarget(pip, 0.5f);
	CanvasRect r3;
	engine.TargetRect(pip, r3);
	rep.Check(QStringLiteral("滾輪縮放"), std::fabs((r3.x1 - r3.x0) - (r2.x1 - r2.x0) * 0.5) < 3, RectText(r3));
	{
		// 吸附：畫面邊緣、中線、其他圖層的邊
		std::vector<float> xs, ys;
		engine.SnapLines(baseLayer, xs, ys);
		auto has = [](const std::vector<float> &v, float want) {
			return std::any_of(v.begin(), v.end(), [want](float f) { return std::fabs(f - want) < 0.5f; });
		};
		rep.Check(QStringLiteral("吸附的線：畫面四邊與中線"),
			  has(xs, 0) && has(xs, 960) && has(xs, 1920) && has(ys, 0) && has(ys, 540) && has(ys, 1080));
		rep.Check(QStringLiteral("吸附的線：其他圖層的邊與中線"),
			  has(xs, r3.x0) && has(xs, r3.x1) && has(ys, r3.y0) && has(ys, (r3.y0 + r3.y1) / 2),
			  RectText(r3));
		const std::vector<float> lines = {0.0f, 960.0f, 1920.0f};
		float g = -1;
		bool hit = false;
		const float o1 = SnapOffset(3, 403, lines, 10, g, hit);
		const bool edgeOk = hit && std::fabs(o1 + 3) < 0.01f && g == 0.0f;
		const float o2 = SnapOffset(700, 1215, lines, 10, g, hit); // 中心 957.5
		const bool centerOk = hit && std::fabs(o2 - 2.5f) < 0.01f && g == 960.0f;
		SnapOffset(300, 500, lines, 10, g, hit);
		const bool farOk = !hit;
		const float o3 = SnapPoint(1913, lines, 10, g, hit);
		const bool pointOk = hit && std::fabs(o3 - 7) < 0.01f && g == 1920.0f;
		rep.Check(QStringLiteral("拖到靠近邊緣／中線會吸過去，太遠不吸"), edgeOk && centerOk && farOk && pointOk,
			  QStringLiteral("邊 %1、中線 %2、遠 %3、縮放邊 %4").arg(edgeOk).arg(centerOk).arg(farOk).arg(pointOk));
	}
	engine.LayerOrder(pip, OBS_ORDER_MOVE_BOTTOM);
	rep.Check(QStringLiteral("圖層移到最下層"), engine.HitPreview((r3.x0 + r3.x1) / 2, (r3.y0 + r3.y1) / 2).layerId != pip.layerId);
	engine.LayerOrder(pip, OBS_ORDER_MOVE_TOP);
	rep.Check(QStringLiteral("圖層移到最上層"), engine.HitPreview((r3.x0 + r3.x1) / 2, (r3.y0 + r3.y1) / 2).layerId == pip.layerId);
	Input *dup = engine.DuplicateScene(scene->uid);
	rep.Check(QStringLiteral("複製場景"), dup && LayerCount(dup) == 2);
	engine.SetPreview(dup);
	EditTarget dupPip = engine.HitPreview((r3.x0 + r3.x1) / 2, (r3.y0 + r3.y1) / 2);
	engine.LayerRemove(dupPip);
	rep.Check(QStringLiteral("從場景移除圖層"), LayerCount(dup) == 1);
	EditTarget dupBase = engine.HitPreview(100, 100);
	engine.ScaleTarget(dupBase, 0.5f);
	{
		// 自由縮放（像 OBS 按住 Shift）與四邊中間的控制點
		CanvasRect a;
		engine.TargetRect(dupBase, a);
		engine.ResizeTarget(dupBase, 2, a.x1 + 300, a.y1 - 50, true); // Shift＋拖右下角
		CanvasRect b;
		engine.TargetRect(dupBase, b);
		rep.Check(QStringLiteral("按住 Shift 拖角落：自由縮放（寬高各自跟著滑鼠）"),
			  std::fabs(b.x1 - (a.x1 + 300)) < 2 && std::fabs(b.y1 - (a.y1 - 50)) < 2 && std::fabs(b.x0 - a.x0) < 2 &&
				  std::fabs(b.y0 - a.y0) < 2 && engine.IsStretched(dupBase),
			  RectText(b));
		engine.ResizeTarget(dupBase, 7, b.x0 - 120, b.y0 + 999); // 拖左邊中間
		CanvasRect c;
		engine.TargetRect(dupBase, c);
		rep.Check(QStringLiteral("拖左邊中間：只改寬度，右邊與高度不變"),
			  std::fabs(c.x0 - (b.x0 - 120)) < 2 && std::fabs(c.x1 - b.x1) < 2 && std::fabs(c.y0 - b.y0) < 2 &&
				  std::fabs(c.y1 - b.y1) < 2,
			  RectText(c));
		engine.ResizeTarget(dupBase, 6, c.x0 + 999, c.y1 + 80); // 拖下邊中間
		CanvasRect d;
		engine.TargetRect(dupBase, d);
		rep.Check(QStringLiteral("拖下邊中間：只改高度"),
			  std::fabs(d.y1 - (c.y1 + 80)) < 2 && std::fabs(d.y0 - c.y0) < 2 && std::fabs(d.x0 - c.x0) < 2 &&
				  std::fabs(d.x1 - c.x1) < 2,
			  RectText(d));
		const bool savedStretch = QString::fromStdString(engine.SaveProjectJson()).contains(QStringLiteral("\"stretch\""));
		rep.Check(QStringLiteral("自由縮放後的形狀會存進專案"), savedStretch);
		engine.LayerKeepAspect(dupBase);
		CanvasRect e;
		engine.TargetRect(dupBase, e);
		const float ar = (e.x1 - e.x0) / std::max(1.0f, e.y1 - e.y0);
		rep.Check(QStringLiteral("右鍵「恢復原始比例」：回到原始比例、留在原本的方框裡"),
			  !engine.IsStretched(dupBase) && e.x0 >= d.x0 - 2 && e.x1 <= d.x1 + 2 && e.y0 >= d.y0 - 2 && e.y1 <= d.y1 + 2 &&
				  std::fabs(ar - 16.0f / 9.0f) < 0.02f,
			  QStringLiteral("%1（顯示比例 %2）").arg(RectText(e)).arg(ar, 0, 'f', 3));
	}
	engine.LayerFill(dupBase);
	CanvasRect rf;
	engine.TargetRect(dupBase, rf);
	rep.Check(QStringLiteral("填滿畫面"), rf.x0 <= 1 && rf.y0 <= 1 && rf.x1 >= 1919 && rf.y1 >= 1079, RectText(rf));
	rep.Check(QStringLiteral("複製出的場景不影響原場景"), LayerCount(scene) == 2);

	// ------------------------------------------------ 送出／撤回
	rep.Section(QStringLiteral("送出與撤回"));
	engine.SetPreview(scene);
	engine.Cut();
	rep.Check(QStringLiteral("CUT 送出：場景上播出"), engine.Program() == scene);
	rep.Check(QStringLiteral("送出後按鍵變成「撤回」"), engine.WillWithdraw());
	const QColor bg1 = waitColor(100, 100, 600, 400, 255, 0, 0, 60);
	const QColor pip1 = waitColor((int)r3.x0 + 10, (int)r3.y0 + 10, (int)r3.x1 - 10, (int)r3.y1 - 10, 0, 0, 255, 60);
	rep.Check(QStringLiteral("播出畫面：底圖是紅色"), Near(bg1, 255, 0, 0), Rgb(bg1));
	rep.Check(QStringLiteral("播出畫面：子母畫面是藍色、位置正確"), Near(pip1, 0, 0, 255), Rgb(pip1));
	engine.Cut();
	rep.Check(QStringLiteral("再按一次＝撤回到預覽"), engine.Program() == nullptr && engine.Preview() == scene);
	const QColor black = waitColor(100, 100, 1800, 1000, 0, 0, 0, 25);
	rep.Check(QStringLiteral("撤回後播出畫面變黑"), Near(black, 0, 0, 0, 25), Rgb(black));
	engine.SetTransitionDuration(400);
	engine.Auto();
	const QColor bg2 = waitColor(100, 100, 600, 400, 255, 0, 0, 60);
	rep.Check(QStringLiteral("AUTO 轉場送出"), engine.Program() == scene && Near(bg2, 255, 0, 0), Rgb(bg2));
	engine.SetPreview(text);
	engine.Auto();
	pump(900);
	rep.Check(QStringLiteral("預覽有新畫面時按送出＝互換"), engine.Program() == text && engine.Preview() == scene);
	engine.Auto();
	pump(900);
	rep.Check(QStringLiteral("再按一次換回來"), engine.Program() == scene && engine.Preview() == text);
	bool transitionsOk = true;
	for (const auto &t : engine.TransitionTypes())
		transitionsOk = transitionsOk && engine.SetTransitionType(t.id);
	engine.SetTransitionType("fade_transition");
	rep.Check(QStringLiteral("所有轉場效果都能切換"), transitionsOk,
		  QStringLiteral("%1 種").arg(engine.TransitionTypes().size()));

	{
		// 淡入淡出途中，只在一邊場景出現的圖卡要「半透明的原色」，不能變成灰色影子（使用者回報）
		Input *sceneP = engine.CreateScene("轉場測試 A");
		engine.SetPreview(sceneP);
		engine.ComposeOnPreview(red);
		Input *sceneQ = engine.CreateScene("轉場測試 B");
		engine.SetPreview(sceneQ);
		engine.ComposeOnPreview(red);
		GraphicSpec card;
		card.kind = "lower";
		card.text1 = "轉場";
		card.text2 = "測試";
		ApplyGraphicDefaults(card);
		card.color = 0xFF00FF00;
		card.color2 = 0xFF00FF00;
		card.textColor = 0xFF00FF00;
		Overlay *ovCard = engine.AddOverlay(card, "轉場測試圖卡");
		obs_sceneitem_t *cardItem = ovCard ? engine.AddOverlayToScene(sceneQ, ovCard) : nullptr;
		CanvasRect cr;
		const bool cardOk = cardItem && engine.TargetRect({std::string(), obs_sceneitem_get_id(cardItem)}, cr);
		const int w = (int)(cr.x1 - cr.x0), h = (int)(cr.y1 - cr.y0);
		const int sx0 = (int)cr.x0 + w / 3, sx1 = (int)cr.x1 - w / 3, sy0 = (int)cr.y0 + h / 3, sy1 = (int)cr.y1 - h / 3;
		// 播出 A（紅），預覽 B（紅＋綠色圖卡）
		engine.SetPreview(sceneP);
		engine.Cut();
		engine.SetPreview(sceneQ);
		waitColor(100, 100, 600, 400, 255, 0, 0, 60);
		const QColor full = [&] {
			// 先確認圖卡本身是綠色：CUT 到 B 取樣，再切回 A
			engine.Cut();
			const QColor c = waitColor(sx0, sy0, sx1, sy1, 0, 255, 0, 90);
			engine.Cut();
			waitColor(sx0, sy0, sx1, sy1, 255, 0, 0, 60);
			return c;
		}();
		auto notGray = [](const QColor &c) {
			// 紅與綠混合：藍色應該很低，紅或綠至少一個明顯比藍高；灰色是三個值差不多
			return c.blue() < 70 && std::max(c.red(), c.green()) > c.blue() + 60;
		};
		engine.SetTransitionDuration(3000);
		engine.Auto(); // 淡入：圖卡出現
		pump(1500);
		const QColor midIn = grab.Average(sx0, sy0, sx1, sy1);
		pump(2200);
		engine.Auto(); // 淡出：圖卡消失
		pump(1500);
		const QColor midOut = grab.Average(sx0, sy0, sx1, sy1);
		pump(2200);
		// 圖片疊加（PNG，有透明邊）與圖片訊號源圖層：使用者的姓名條、「直播準備中」都是圖片
		const QString pngPath = QDir(configDir).filePath(QStringLiteral("selftest-fade.png"));
		{
			QImage png(600, 300, QImage::Format_ARGB32);
			png.fill(Qt::transparent);
			QPainter pt(&png);
			pt.setRenderHint(QPainter::Antialiasing);
			pt.setBrush(QColor(0, 255, 0));
			pt.setPen(Qt::NoPen);
			pt.drawRoundedRect(QRectF(20, 20, 560, 260), 40, 40);
			pt.end();
			png.save(pngPath);
		}
		GraphicSpec imgSpec;
		imgSpec.kind = "image";
		imgSpec.file = pngPath.toStdString();
		ApplyGraphicDefaults(imgSpec);
		imgSpec.file = pngPath.toStdString();
		Overlay *ovImg = engine.AddOverlay(imgSpec, "轉場測試圖片");
		Input *sceneI = engine.CreateScene("轉場測試 D");
		engine.SetPreview(sceneI);
		engine.ComposeOnPreview(red);
		obs_sceneitem_t *imgItem = ovImg ? engine.AddOverlayToScene(sceneI, ovImg) : nullptr;
		pump(300);
		CanvasRect ir;
		const bool imgOk = imgItem && engine.TargetRect({std::string(), obs_sceneitem_get_id(imgItem)}, ir);
		const int iw = (int)(ir.x1 - ir.x0), ih = (int)(ir.y1 - ir.y0);
		const int ix0 = (int)ir.x0 + iw / 3, ix1 = (int)ir.x1 - iw / 3, iy0 = (int)ir.y0 + ih / 3, iy1 = (int)ir.y1 - ih / 3;
		engine.Auto(); // 播出 D（紅＋綠色圖片）淡入
		pump(1500);
		const QColor imgMid = grab.Average(ix0, iy0, ix1, iy1);
		pump(2200);
		const QColor imgFull = grab.Average(ix0, iy0, ix1, iy1);
		engine.SetPreview(sceneP);
		engine.Auto(); // 淡出
		pump(1500);
		const QColor imgOut = grab.Average(ix0, iy0, ix1, iy1);
		pump(2200);
		blog(LOG_INFO, "[selftest] fade image overlay: full %s in %s out %s", Rgb(imgFull).toUtf8().constData(),
		     Rgb(imgMid).toUtf8().constData(), Rgb(imgOut).toUtf8().constData());
		rep.Check(QStringLiteral("淡入淡出途中，圖片疊加（PNG）是半透明的原色"),
			  imgOk && notGray(imgMid) && notGray(imgOut),
			  QStringLiteral("圖片 %1；淡入中 %2；淡出中 %3").arg(Rgb(imgFull), Rgb(imgMid), Rgb(imgOut)));

		// 對照組：一般的純色訊號源圖層（藍色子母畫面）
		Input *sceneR = engine.CreateScene("轉場測試 C");
		engine.SetPreview(sceneR);
		engine.ComposeOnPreview(red);
		engine.ComposeOnPreview(blue);
		CanvasRect br;
		{
			EditTarget bt = engine.HitPreview(1500, 860);
			engine.TargetRect(bt, br);
		}
		const int bx0 = (int)br.x0 + 40, bx1 = (int)br.x1 - 40, by0 = (int)br.y0 + 40, by1 = (int)br.y1 - 40;
		engine.Auto(); // 播出 C（紅＋藍）淡入
		pump(1500);
		const QColor pipMid = grab.Average(bx0, by0, bx1, by1);
		pump(2200);
		{
			// 播出中換圖層：藍色往下一層就被紅色蓋住，往上一層再出現（看真正播出去的畫面）
			const auto ls = engine.SceneLayers(sceneR);
			bool ok = ls.size() == 2;
			QColor under, over;
			if (ok) {
				ok = !engine.LayerStep(sceneR, ls[0].id, true) && !engine.LayerStep(sceneR, ls[1].id, false); // 已經在兩端
				ok = engine.LayerStep(sceneR, ls[0].id, false) && ok;
				under = waitColor(bx0, by0, bx1, by1, 255, 0, 0, 60);
				ok = engine.LayerMoveBetween(sceneR, ls[0].id, 0, ls[1].id) && ok;
				over = waitColor(bx0, by0, bx1, by1, 0, 0, 255, 60);
				ok = ok && Near(under, 255, 0, 0) && Near(over, 0, 0, 255);
			}
			rep.Check(QStringLiteral("播出中換圖層：下一層被蓋住、上一層蓋回來"), ok,
				  QStringLiteral("下一層 %1、上一層 %2").arg(Rgb(under), Rgb(over)));
		}
		engine.SetTransitionDuration(400);
		blog(LOG_INFO, "[selftest] fade colors: card %s in %s out %s; color layer %s", Rgb(full).toUtf8().constData(),
		     Rgb(midIn).toUtf8().constData(), Rgb(midOut).toUtf8().constData(), Rgb(pipMid).toUtf8().constData());
		rep.Check(QStringLiteral("淡入淡出途中，一般圖層是半透明的原色（紅藍混合）"),
			  pipMid.green() < 70 && std::max(pipMid.red(), pipMid.blue()) > pipMid.green() + 60 &&
				  pipMid.blue() > pipMid.green() + 15,
			  Rgb(pipMid));
		rep.Check(QStringLiteral("淡入淡出途中，圖卡是半透明的原色（不是灰色影子）"),
			  cardOk && notGray(midIn) && notGray(midOut),
			  QStringLiteral("圖卡 %1；淡入中 %2；淡出中 %3").arg(Rgb(full), Rgb(midIn), Rgb(midOut)));
		// 還原：播出 scene、預覽 text
		engine.SetPreview(scene);
		engine.Cut();
		engine.SetPreview(text);
		if (ovCard)
			engine.RemoveOverlay(ovCard->uid);
		if (ovImg)
			engine.RemoveOverlay(ovImg->uid);
		engine.RemoveInput(sceneI->uid);
		engine.RemoveInput(sceneR->uid);
		engine.RemoveInput(sceneQ->uid);
		engine.RemoveInput(sceneP->uid);
		pump(300);
	}

	// ------------------------------------------------ 圖卡
	rep.Section(QStringLiteral("疊加圖卡"));
	int styleCount = 0, badStyles = 0;
	QStringList bad;
	for (const char *kind : {"lower", "clock", "ticker", "logo", "text"}) {
		for (const auto &st : GraphicStyles(kind)) {
			for (bool vertical : {false, true}) {
				if (vertical && std::string(kind) != "lower")
					continue;
				for (bool italic : {false, true}) {
					GraphicSpec g;
					g.kind = kind;
					g.text1 = std::string(kind) == "ticker" ? "巡檢跑馬燈 Meikou Live Studio 123" : "王小明";
					g.text2 = "主持人 Host";
					g.file = std::string(kind) == "logo" && st.id != "text" ? imgPath.toUtf8().toStdString() : "";
					g.style = st.id;
					ApplyGraphicDefaults(g);
					g.style = st.id;
					ApplyStyleColors(g);
					g.vertical = vertical;
					g.italic = italic;
					Overlay *ov = engine.AddOverlay(g, "test");
					styleCount++;
					const uint32_t w = ov ? obs_source_get_width(ov->source) : 0, h = ov ? obs_source_get_height(ov->source) : 0;
					const bool ok = ov && w > 20 && h > 20 && h < 1000 && (std::string(kind) == "ticker" || w < 1900);
					if (!ok) {
						badStyles++;
						bad << QStringLiteral("%1/%2%3 %4×%5")
							       .arg(QString::fromUtf8(kind), QString::fromUtf8(st.id.c_str()),
								    vertical ? QStringLiteral("/直") : QString())
							       .arg(w)
							       .arg(h);
					}
					if (ov)
						engine.RemoveOverlay(ov->uid);
				}
			}
		}
	}
	rep.Check(QStringLiteral("所有版型（含直式、斜體）都畫得出來，大小等於圖卡本身"), badStyles == 0,
		  QStringLiteral("共 %1 種組合%2").arg(styleCount).arg(bad.isEmpty() ? QString() : QStringLiteral("；有問題：") + bad.join(u'、')));

	// 圖片台標加上文字：每種版型的文字都要畫出來（畫面變寬）
	{
		QStringList noText;
		for (const auto &st : GraphicStyles("logo")) {
			if (st.id == "text" || st.id == "textonly") // 這兩種沒有圖片
				continue;
			GraphicSpec g;
			g.kind = "logo";
			g.file = imgPath.toUtf8().toStdString();
			ApplyGraphicDefaults(g);
			g.style = st.id;
			ApplyStyleColors(g);
			const int w0 = RenderGraphic(g).width();
			g.text1 = "MEIKOU LIVE";
			if (RenderGraphic(g).width() <= w0 + 50)
				noText << QString::fromUtf8(st.id.c_str());
		}
		rep.Check(QStringLiteral("圖片台標可以同時顯示台標文字"), noText.isEmpty(), noText.join(u'、'));
		QStringList badPos;
		for (const char *styleId : {"plain", "circle", "card", "rounded", "frame", "watermark"}) {
			GraphicSpec g;
			g.kind = "logo";
			g.file = imgPath.toUtf8().toStdString();
			ApplyGraphicDefaults(g);
			g.style = styleId;
			ApplyStyleColors(g);
			g.text1 = "MEIKOU LIVE";
			g.text2 = "網路直播台";
			g.textPos = "right";
			const QImage right = RenderGraphic(g);
			g.textPos = "left";
			const QImage left = RenderGraphic(g);
			g.textPos = "top";
			const QImage top = RenderGraphic(g);
			g.textPos = "bottom";
			const QImage bottom = RenderGraphic(g);
			const bool ok = left.size() == right.size() && left != right && top.size() == bottom.size() && top != bottom &&
					top.height() > right.height() && top.width() < right.width();
			if (!ok)
				badPos << QString::fromUtf8(styleId);
		}
		rep.Check(QStringLiteral("台標文字可以放在圖片右、左、上、下"), badPos.isEmpty(), badPos.join(u'、'));
	}

	// 純文字（透明背景）：四種裝飾、邊框顏色
	{
		QStringList badPlain;
		for (const char *kind : {"text", "clock", "lower", "logo", "ticker"}) {
			int prevW = 0;
			for (const char *decor : {"none", "shadow", "stroke", "both"}) {
				GraphicSpec g;
				g.kind = kind;
				ApplyGraphicDefaults(g);
				g.style = "textonly";
				ApplyStyleColors(g);
				g.text1 = "直播 LIVE 123";
				g.text2 = "主持人";
				g.decor = decor;
				g.strokeColor = 0xFF0ABAB5;
				const QImage img = std::string(kind) == "ticker" ? RenderTicker(g).text : RenderGraphic(g);
				const bool transparentCorner = !img.isNull() && qAlpha(img.pixel(0, 0)) == 0 &&
							       qAlpha(img.pixel(img.width() - 1, img.height() - 1)) == 0;
				bool hasBorderColor = std::string(decor) != "stroke" && std::string(decor) != "both";
				for (int y = 0; !hasBorderColor && y < img.height(); y += 2)
					for (int x = 0; !hasBorderColor && x < img.width(); x += 2) {
						const QColor c = QColor::fromRgba(img.pixel(x, y));
						hasBorderColor = c.alpha() > 200 && c.green() > 150 && c.red() < 60;
					}
				if (img.isNull() || !transparentCorner || !hasBorderColor || img.width() < prevW)
					badPlain << QStringLiteral("%1/%2").arg(QString::fromLatin1(kind), QString::fromLatin1(decor));
				prevW = std::string(decor) == "none" ? img.width() : prevW;
			}
		}
		rep.Check(QStringLiteral("純文字透明背景：無裝飾／陰影／邊框／邊框＋陰影（邊框顏色）"), badPlain.isEmpty(),
			  badPlain.isEmpty() ? QStringLiteral("文字、時鐘、姓名條、台標、跑馬燈 × 4 種") : badPlain.join(u'、'));
	}

	// 疊加屬於場景：每個場景有自己的訊號源與疊加
	rep.Section(QStringLiteral("場景裡的疊加"));
	GraphicSpec lower;
	lower.kind = "lower";
	lower.text1 = "王小明";
	lower.text2 = "Meikou Live Studio 主持人";
	ApplyGraphicDefaults(lower);
	Overlay *ovLower = engine.AddOverlay(lower, "姓名條");
	engine.SetPreview(dup);
	obs_sceneitem_t *lowerItem = engine.AddOverlayToScene(dup, ovLower);
	const int64_t lowerId = lowerItem ? obs_sceneitem_get_id(lowerItem) : 0;
	auto layersOf = [&](Input *sc, bool overlays) {
		int n = 0;
		for (const auto &l : engine.SceneLayers(sc))
			n += l.isOverlay == overlays ? 1 : 0;
		return n;
	};
	bool tagged = false;
	for (const auto &l : engine.SceneLayers(dup))
		tagged = tagged || (l.id == lowerId && l.isOverlay && l.uid == ovLower->uid);
	rep.Check(QStringLiteral("疊加加進場景，列表只顯示這個場景的內容"), lowerId != 0 && tagged && layersOf(dup, true) == 1 &&
										    layersOf(dup, false) == 1,
		  QStringLiteral("訊號源 %1、疊加 %2").arg(layersOf(dup, false)).arg(layersOf(dup, true)));
	rep.Check(QStringLiteral("其他場景不會出現這個疊加"), layersOf(scene, true) == 0);
	rep.Check(QStringLiteral("疊加不再全域疊在所有畫面上"), ovLower->state == OverlayState::Off);

	const EditTarget lowerT{std::string(), lowerId};
	CanvasRect lr;
	engine.TargetRect(lowerT, lr);
	rep.Check(QStringLiteral("姓名條預設在左下、大小合理"), lr.x0 > 50 && lr.x0 < 300 && lr.y1 > 900 && (lr.x1 - lr.x0) < 1000,
		  RectText(lr));
	CanvasRect lr2;
	engine.ResizeTarget(lowerT, 2, lr.x1 + 200, lr.y1 + 100);
	engine.TargetRect(lowerT, lr2);
	rep.Check(QStringLiteral("姓名條可以拖角落放大（不會變成整個畫面）"), (lr2.x1 - lr2.x0) > (lr.x1 - lr.x0) && (lr2.x1 - lr2.x0) < 1600,
		  RectText(lr2));
	{
		CanvasRect lr4;
		engine.ResizeTarget(lowerT, 5, lr2.x1 + 150, lr2.y1, false); // 拖右邊中間：只拉寬
		engine.TargetRect(lowerT, lr4);
		rep.Check(QStringLiteral("疊加圖卡拖右邊中間：只拉寬，高度不變"),
			  std::fabs(lr4.x1 - (lr2.x1 + 150)) < 2 && std::fabs((lr4.y1 - lr4.y0) - (lr2.y1 - lr2.y0)) < 2 &&
				  engine.IsStretched(lowerT),
			  RectText(lr4));
		engine.LayerKeepAspect(lowerT);
		rep.Check(QStringLiteral("疊加圖卡恢復原始比例"), !engine.IsStretched(lowerT));
	}
	engine.LayerResetIn(dup, lowerId);
	CanvasRect lr3;
	engine.TargetRect(lowerT, lr3);
	rep.Check(QStringLiteral("疊加回到預設位置"), std::fabs(lr3.x0 - lr.x0) < 2 && std::fabs((lr3.x1 - lr3.x0) - (lr.x1 - lr.x0)) < 2,
		  RectText(lr3));

	engine.SetLayerVisible(dup, lowerId, false);
	const bool hidden = !engine.LayerVisible(dup, lowerId);
	engine.SetLayerVisible(dup, lowerId, true);
	rep.Check(QStringLiteral("點按鈕在場景裡顯示／隱藏"), hidden && engine.LayerVisible(dup, lowerId));
	engine.Cut();
	rep.Check(QStringLiteral("送出場景時疊加一起上播出"), engine.Program() == dup && engine.LayerVisible(dup, lowerId));
	engine.SetLayerVisible(dup, lowerId, false);
	pump(500);
	const bool liveHidden = !engine.LayerVisible(dup, lowerId);
	engine.SetLayerVisible(dup, lowerId, true);
	rep.Check(QStringLiteral("播出中的場景可以直接開關疊加"), liveHidden && engine.LayerVisible(dup, lowerId));
	Input *dup2 = engine.DuplicateScene(dup->uid);
	rep.Check(QStringLiteral("複製場景時疊加一起複製"), dup2 && layersOf(dup2, true) == 1);
	engine.RemoveOverlay(ovLower->uid);
	rep.Check(QStringLiteral("刪除疊加素材會從所有場景移除"), layersOf(dup, true) == 0 && dup2 && layersOf(dup2, true) == 0);
	if (dup2)
		engine.RemoveInput(dup2->uid);

	// 截圖：播出畫面＋各種圖卡
	auto addShow = [&](const char *kind, const char *style, const char *t1, const char *t2, bool vertical = false) {
		GraphicSpec g;
		g.kind = kind;
		g.style = style;
		g.text1 = t1;
		g.text2 = t2;
		g.file = std::string(kind) == "logo" ? imgPath.toUtf8().toStdString() : "";
		ApplyGraphicDefaults(g);
		g.style = style;
		ApplyStyleColors(g);
		g.vertical = vertical;
		Overlay *ov = engine.AddOverlay(g, kind);
		engine.AddOverlayToScene(engine.Program(), ov); // 放進播出中的場景
		return ov;
	};
	Overlay *ovClock = addShow("clock", "dark", "LIVE", "");
	addShow("ticker", "news", "Meikou Live Studio 自動巡檢　推流、錄影、場景、圖卡逐項檢查", "");
	addShow("logo", "circle", "", "");
	addShow("lower", "pill", "直式測試", "主持人", true);
	pump(1500);
	const QImage program = grab.Image();
	program.save(QDir(shotsDir).filePath(QStringLiteral("program.png")));
	rep.Check(QStringLiteral("播出畫面截圖"), !program.isNull(), QStringLiteral("program.png"));
	CanvasRect cr;
	engine.TargetRect({ovClock->uid, 0}, cr);
	const QColor clockBg = grab.Average((int)cr.x0 + 30, (int)cr.y0 + 30, (int)cr.x1 - 30, (int)cr.y1 - 30);
	rep.Check(QStringLiteral("時鐘真的出現在播出畫面"), clockBg.isValid() && !Near(clockBg, 255, 0, 0, 40), Rgb(clockBg));

	// ------------------------------------------------ 畫面效果（實際看播出畫面的顏色）
	rep.Section(QStringLiteral("畫面效果"));
	{
		Input *oldPgm = engine.Program(), *oldPvw = engine.Preview();
		Input *green = AddColor(engine, "測試綠", 0xFF00FF00); // ABGR
		engine.SetPreview(green);
		engine.Cut();
		const QColor g0 = waitColor(800, 400, 1100, 600, 0, 255, 0, 60);
		rep.Check(QStringLiteral("播出畫面是綠色（測試準備）"), engine.Program() == green && Near(g0, 0, 255, 0), Rgb(g0));
		if (green) {
			obs_source_t *src = green->source;
			auto setV = [&](fx::Video k, bool on, std::function<void(obs_data_t *)> fill) {
				obs_data_t *st = obs_data_create();
				if (fill)
					fill(st);
				fx::Set(src, k, on, st);
				obs_data_release(st);
			};
			// 雲端 Mac 沒有顯示卡、畫面很慢：效果套上後最多等 8 秒才看得到
			auto waitFx = [&](int r, int g, int b, int tol) {
				QColor c;
				waitFor([&] {
					c = grab.Average(800, 400, 1100, 600);
					return Near(c, r, g, b, tol);
				}, 8000);
				return c;
			};
			setV(fx::Video::ChromaKey, true, [](obs_data_t *st) { obs_data_set_string(st, "key_color_type", "green"); });
			const QColor ck = waitFx(0, 0, 0, 40);
			rep.Check(QStringLiteral("綠幕去背：綠色變透明（露出底下的黑色）"), Near(ck, 0, 0, 0, 40), Rgb(ck));
			setV(fx::Video::ChromaKey, false, nullptr);
			waitFx(0, 255, 0, 60); // 等去背真的拿掉，畫面回到綠色

			setV(fx::Video::Color, true, [](obs_data_t *st) { obs_data_set_double(st, "saturation", -1.0); });
			QColor gray;
			waitFor([&] {
				gray = grab.Average(800, 400, 1100, 600);
				return std::abs(gray.red() - gray.green()) < 30 && std::abs(gray.green() - gray.blue()) < 30 &&
				       gray.green() > 40;
			}, 8000);
			rep.Check(QStringLiteral("色彩校正：飽和度 −1 變成灰階"),
				  std::abs(gray.red() - gray.green()) < 30 && std::abs(gray.green() - gray.blue()) < 30 && gray.green() > 40,
				  Rgb(gray));
			setV(fx::Video::Color, false, nullptr);

			std::string invert;
			for (const auto &l : fx::BundledLuts())
				if (l.name == "invert")
					invert = l.path;
			rep.Check(QStringLiteral("找到 OBS 附的 LUT 調色檔"), !invert.empty(),
				  QStringLiteral("%1 個").arg(fx::BundledLuts().size()));
			if (!invert.empty()) {
				setV(fx::Video::Lut, true, [&](obs_data_t *st) {
					obs_data_set_string(st, "image_path", invert.c_str());
					obs_data_set_double(st, "clut_amount", 1.0);
				});
				const QColor inv = waitFx(255, 0, 255, 70);
				rep.Check(QStringLiteral("LUT 套色（反相）：綠色變洋紅色"), Near(inv, 255, 0, 255, 70), Rgb(inv));
				setV(fx::Video::Lut, false, nullptr);
				waitFx(0, 255, 0, 60);
			}

			setV(fx::Video::Crop, true, [](obs_data_t *st) {
				obs_data_set_bool(st, "relative", true);
				obs_data_set_int(st, "right", 960);
			});
			const bool cropped = waitFor([&] { return obs_source_get_width(src) == 960; }, 3000);
			rep.Check(QStringLiteral("裁切：右邊切掉 960 px"), cropped, QStringLiteral("寬 %1").arg(obs_source_get_width(src)));
			setV(fx::Video::Crop, false, nullptr);
			waitFor([&] { return obs_source_get_width(src) == 1920; }, 3000);

			setV(fx::Video::Sharpen, true, [](obs_data_t *st) { obs_data_set_double(st, "sharpness", 0.3); });
			setV(fx::Video::Delay, true, [](obs_data_t *st) { obs_data_set_int(st, "delay_ms", 200); });
			const QColor sd = waitFx(0, 255, 0, 70);
			rep.Check(QStringLiteral("銳化與畫面延遲：畫面正常、不當機"), Near(sd, 0, 255, 0, 70), Rgb(sd));

			// 全部開啟時處理順序固定：裁切 → 去背 → 色彩 → LUT → 銳化 → 延遲
			for (fx::Video k : fx::kAllVideo)
				fx::Set(src, k, true);
			std::vector<std::string> order;
			obs_source_enum_filters(
				src, [](obs_source_t *, obs_source_t *f, void *p) {
					static_cast<std::vector<std::string> *>(p)->push_back(obs_source_get_name(f));
				},
				&order);
			std::vector<std::string> expect;
			for (fx::Video k : fx::kAllVideo)
				expect.push_back(fx::Info(k).name);
			rep.Check(QStringLiteral("畫面效果的順序固定（裁切→去背→色彩→LUT→銳化→延遲）"), order == expect);
			for (fx::Video k : fx::kAllVideo)
				fx::Set(src, k, false);
			const QColor back = waitFx(0, 255, 0, 60);
			rep.Check(QStringLiteral("畫面效果全部關閉：恢復原本畫面"), Near(back, 0, 255, 0), Rgb(back));

			// 存檔與讀回：畫面效果寫進專案
			fx::Set(src, fx::Video::Color, true);
			obs_data_t *d = obs_data_create();
			fx::SaveVideo(src, d);
			fx::Set(src, fx::Video::Color, false);
			fx::LoadVideo(src, d);
			obs_data_release(d);
			rep.Check(QStringLiteral("畫面效果存進專案、讀回後還在"), fx::Enabled(src, fx::Video::Color));
			fx::Set(src, fx::Video::Color, false);
		}
		if (oldPgm) {
			engine.SetPreview(oldPgm);
			engine.Cut();
		}
		engine.SetPreview(oldPvw);
		if (green)
			engine.RemoveInput(green->uid);
		pump(300);
	}

	// 繪圖效能（雲端測試機沒有實體顯示卡，只當參考）
	{
		const uint32_t total = obs_get_total_frames(), lagged = obs_get_lagged_frames();
		const double pct = total ? 100.0 * lagged / total : 0.0;
		rep.Check(QStringLiteral("繪圖跟得上幀率（掉格率 < 10%）"), pct < 10.0,
			  QStringLiteral("掉格 %1 / %2（%3%）").arg(lagged).arg(total).arg(pct, 0, 'f', 1), true);
	}

	// 截圖完成，拿掉抓畫面（每格都轉成 RGBA 很吃 CPU，會影響後面的編碼測試）
	obs_remove_raw_video_callback(FrameGrab::Callback, &grab);

	// ------------------------------------------------ 錄影
	rep.Section(QStringLiteral("錄影"));
	auto record = [&](const std::string &encoderId, const QString &label, bool warnOnly) {
		const QString path = QDir(configDir).filePath(QStringLiteral("selftest-%1.mkv").arg(QString::fromUtf8(encoderId.c_str())));
		QFile::remove(path);
		EncodeConfig cfg;
		cfg.encoderId = encoderId;
		cfg.videoKbps = 4000;
		{
			std::lock_guard<std::mutex> lock(evMutex);
			events.clear();
		}
		std::string e;
		const bool ok = engine.StartRecording(cfg, path.toUtf8().toStdString(), e);
		if (!rep.Check(QStringLiteral("開始錄影（%1）").arg(label), ok, QString::fromUtf8(e.c_str()), warnOnly))
			return;
		// 很忙的機器上，寫檔程式要一段時間才回報寫了多少（程式也會看檔案實際大小）：最多等 20 秒
		uint64_t bytesWhileRecording = 0;
		waitFor([&] { return (bytesWhileRecording = engine.QueryStats().recordBytes) > 0; }, 20000);
		pump(4500); // 錄長一點：這段影片後面還要拿來測播放控制
		rep.Check(QStringLiteral("錄影中有寫入資料（%1）").arg(label), bytesWhileRecording > 0,
			  QStringLiteral("%1 KB").arg(bytesWhileRecording / 1024), warnOnly);
		engine.StopRecording();
		rep.Check(QStringLiteral("停止錄影（%1）").arg(label), waitFor([&] { return !engine.Recording(); }, 15000),
			  QString(), warnOnly);
		pump(500);
		const qint64 size = QFileInfo(path).size();
		rep.Check(QStringLiteral("錄影檔案（%1）").arg(label), size > 200 * 1024, QStringLiteral("%1 KB").arg(size / 1024),
			  warnOnly);
	};
	record("obs_x264", QStringLiteral("x264"), false);
	const auto encoders = engine.VideoEncoders();
	if (!encoders.empty() && encoders.front().id != "obs_x264")
		record(encoders.front().id, QString::fromUtf8(encoders.front().name.c_str()), true); // 雲端測試機沒有顯示卡，只當參考

	// ------------------------------------------------ 精彩重播
	rep.Section(QStringLiteral("精彩重播"));
	{
		EncodeConfig rcfg;
		rcfg.encoderId = "obs_x264";
		rcfg.videoKbps = 4000;
		std::mutex rpMutex;
		std::string savedPath;
		engine.onReplaySaved = [&](const std::string &p) {
			std::lock_guard<std::mutex> lock(rpMutex);
			savedPath = p;
		};
		std::string re;
		const bool rok = engine.StartReplayBuffer(rcfg, 10, configDir.toUtf8().toStdString(), re);
		rep.Check(QStringLiteral("開啟精彩重播（保留最近 10 秒）"), rok && engine.ReplayBufferActive(), QString::fromStdString(re));
		if (rok) {
			std::string ferr;
			rep.Check(QStringLiteral("精彩重播開啟時不能換幀率（會提示）"), !engine.ResetVideo(30, 1, ferr) && !ferr.empty(),
				  QString::fromStdString(ferr));
			pump(5000);
			engine.SaveReplay();
			// libobs 要等「按下存檔之後」編碼出來的下一個封包才開始寫檔。GitHub 的 Mac 測試機沒有顯示卡
			// （畫面延遲常超過 60%），編碼器偶爾落後二十幾秒才送到；最多等 60 秒，檔案大小標準不變。
			const bool saved = waitFor([&] {
				std::lock_guard<std::mutex> lock(rpMutex);
				return !savedPath.empty();
			}, 60000);
			std::string path;
			{
				std::lock_guard<std::mutex> lock(rpMutex);
				path = savedPath;
			}
			const qint64 size = QFileInfo(QString::fromStdString(path)).size();
			rep.Check(QStringLiteral("存下精彩重播：寫出影片檔"), saved && size > 100 * 1024,
				  QStringLiteral("%1（%2 KB）").arg(QFileInfo(QString::fromStdString(path)).fileName()).arg(size / 1024));
			engine.StopReplayBuffer();
			rep.Check(QStringLiteral("關閉精彩重播"), !engine.ReplayBufferActive());
		}
		engine.onReplaySaved = nullptr;
	}

	// ------------------------------------------------ 推流
	rep.Section(QStringLiteral("推流"));
	if (!rtmpUrl.isEmpty()) {
		Target t;
		t.name = "巡檢";
		t.server = rtmpUrl.toUtf8().toStdString();
		t.key = "selftest-key";
		engine.Targets().clear();
		engine.Targets().push_back(t);
		Target t2 = t; // 第二個目標：同時推兩個平台，只編碼一次
		t2.name = "巡檢 2";
		t2.key = "selftest-key-2";
		engine.Targets().push_back(t2);
		EncodeConfig cfg;
		cfg.encoderId = "obs_x264";
		cfg.videoKbps = 3000;
		{
			std::lock_guard<std::mutex> lock(evMutex);
			events.clear();
		}
		std::string e;
		const bool ok = engine.StartStreaming(cfg, e);
		rep.Check(QStringLiteral("開始推流"), ok, QString::fromUtf8(e.c_str()));
		if (ok) {
			const bool connected = waitFor([&] { return eventSeen(0, "started"); }, 15000);
			rep.Check(QStringLiteral("連上 RTMP 伺服器"), connected);
			// 等畫面開始送出再量碼率。GitHub 的 Mac 測試機沒有顯示卡（畫面延遲常超過 60%），
			// 新的編碼器暖機加上等第一個關鍵幀，偶爾 6 秒內只送出幾幀；最多等 30 秒，標準不變（>30 幀或 >100 kbps）。
			waitFor([&] {
				engine.QueryStats();
				const auto &ts = engine.Targets();
				return ts.size() >= 2 && ts[0].frames > 30 && ts[1].frames > 30;
			}, 30000);
			pump(4000);
			engine.QueryStats(); // 碼率是兩次查詢之間的差，先量一次當基準
			pump(2500);
			engine.QueryStats();
			const Target &tt = engine.Targets()[0];
			rep.Check(QStringLiteral("推流中有送出資料"), tt.active && (tt.kbps > 100 || tt.frames > 30),
				  QStringLiteral("%1 kbps，已送出 %2 幀，網路掉格 %3").arg(tt.kbps, 0, 'f', 0).arg(tt.frames).arg(tt.dropped));
			const Target &t2b = engine.Targets()[1];
			rep.Check(QStringLiteral("同時推第二個目標（共用同一份編碼）"),
				  eventSeen(1, "started") && t2b.active && (t2b.kbps > 100 || t2b.frames > 30),
				  QStringLiteral("%1 kbps，已送出 %2 幀").arg(t2b.kbps, 0, 'f', 0).arg(t2b.frames));
			engine.StopStreaming();
			rep.Check(QStringLiteral("停止推流"), waitFor([&] { return !engine.Streaming(); }, 15000));
		}
		engine.Targets().clear();

		// 伺服器位址錯誤：要顯示失敗原因、不能當機、狀態要回到未推流
		Target badTarget;
		badTarget.name = "錯誤位址";
		badTarget.server = "rtmp://127.0.0.1:1/live";
		badTarget.key = "x";
		engine.Targets().push_back(badTarget);
		{
			std::lock_guard<std::mutex> lock(evMutex);
			events.clear();
		}
		std::string be;
		if (engine.StartStreaming(cfg, be)) {
			const bool failedReported = waitFor([&] { return eventSeen(0, "failed") || eventSeen(0, "stopped"); }, 20000);
			pump(1500);
			rep.Check(QStringLiteral("伺服器連不上時回報失敗、不當機"), failedReported && !engine.Streaming(),
				  QString::fromUtf8(engine.Targets()[0].status.c_str()));
		} else {
			rep.Check(QStringLiteral("伺服器連不上時回報失敗、不當機"), true, QString::fromUtf8(be.c_str()));
		}
		engine.Targets().clear();

		// 伺服器斷線一段時間再恢復：重試的間隔不能越拉越長，恢復後要很快接回來。
		// 中間放一個轉送站，關掉它就等於網路斷線，不用動到收流伺服器
		{
			const QUrl sink(rtmpUrl);
			QTcpServer relay;
			std::vector<QTcpSocket *> links;
			QObject::connect(&relay, &QTcpServer::newConnection, &relay, [&] {
				while (QTcpSocket *in = relay.nextPendingConnection()) {
					auto *out = new QTcpSocket(&relay);
					in->setParent(&relay);
					links.push_back(in);
					links.push_back(out);
					QObject::connect(in, &QTcpSocket::readyRead, out, [in, out] { out->write(in->readAll()); });
					QObject::connect(out, &QTcpSocket::connected, in, [in, out] { out->write(in->readAll()); });
					QObject::connect(out, &QTcpSocket::readyRead, in, [in, out] { in->write(out->readAll()); });
					out->connectToHost(sink.host(), (quint16)sink.port(1935));
				}
			});
			const bool listening = relay.listen(QHostAddress::LocalHost, 0);
			const quint16 port = relay.serverPort();
			Target rt;
			rt.name = "斷線重連";
			rt.server = "rtmp://127.0.0.1:" + std::to_string(port) + sink.path().toStdString();
			rt.key = "selftest-reconnect";
			engine.Targets().push_back(rt);
			{
				std::lock_guard<std::mutex> lock(evMutex);
				events.clear();
			}
			std::string re;
			const bool rok = listening && engine.StartStreaming(cfg, re);
			const bool up = rok && waitFor([&] { return eventSeen(0, "started"); }, 20000);
			if (up)
				pump(3000);
			relay.close();
			for (QTcpSocket *s : links)
				s->abort();
			// 第 7 次重試時，OBS 原本的間隔已經拉長到 20 秒以上
			int longest = 0;
			const bool retried = up && waitFor([&] {
				longest = std::max(longest, engine.Targets()[0].reconnectWaitSec);
				return engine.Targets()[0].reconnectTries >= 7;
			}, 120000);
			rep.Check(QStringLiteral("推流斷線：一直重試，間隔最多 10 秒"), retried && longest <= 10,
				  QStringLiteral("重試 %1 次，最長間隔 %2 秒%3").arg(engine.Targets()[0].reconnectTries).arg(longest)
					  .arg(re.empty() ? QString() : QStringLiteral("；") + QString::fromStdString(re)));
			const bool back = relay.listen(QHostAddress::LocalHost, port);
			QElapsedTimer rc;
			rc.start();
			const bool again = retried && back && waitFor([&] { return eventSeen(0, "reconnected"); }, 30000);
			const double took = rc.elapsed() / 1000.0;
			const uint64_t bytes0 = again ? obs_output_get_total_bytes(engine.Targets()[0].output) : 0;
			// 雲端 Mac 沒有顯示卡，關鍵幀可能要等很久，所以送出資料最多等 60 秒
			const bool flowing = again && waitFor([&] {
				return obs_output_get_total_bytes(engine.Targets()[0].output) > bytes0 + 20000;
			}, 60000);
			rep.Check(QStringLiteral("推流斷線：網路恢復後自動接回來、繼續送出"), flowing,
				  QStringLiteral("恢復後 %1 秒接回來").arg(took, 0, 'f', 1));
			engine.StopStreaming();
			rep.Check(QStringLiteral("推流斷線：重連後可以正常停止"), waitFor([&] { return !engine.Streaming(); }, 20000));
			engine.Targets().clear();
		}

		// 推流延遲 2 秒：輸出端回報延遲、資料照樣送出
		{
			Target dt;
			dt.name = "延遲";
			dt.server = rtmpUrl.toUtf8().toStdString();
			dt.key = "selftest-delay";
			engine.Targets().push_back(dt);
			EncodeConfig dcfg = cfg;
			dcfg.delaySec = 2;
			{
				std::lock_guard<std::mutex> lock(evMutex);
				events.clear();
			}
			std::string de;
			const bool dok = engine.StartStreaming(dcfg, de);
			const uint32_t delay = dok && engine.Targets()[0].output ? obs_output_get_active_delay(engine.Targets()[0].output) : 0;
			// 有延遲時，要等延遲時間過了才真正連線送出（libobs 那時才發出 started）
			const bool dStarted = dok && waitFor([&] { return eventSeen(0, "started"); }, 20000);
			const uint64_t t0 = os_gettime_ns();
			// 有延遲時，輸出是從播到一半才開始收：要等下一個關鍵幀（2 秒一個「編碼畫面」）才送得出去。
			// 沒有顯示卡的雲端 Mac 每秒只編得出 1～2 格，關鍵幀可能要等幾十秒，所以這裡最多等 60 秒、有送出就算數
			const bool flowing = dStarted && waitFor([&] {
				obs_output_t *o = engine.Targets()[0].output;
				return o && obs_output_get_total_frames(o) > 0;
			}, 60000);
			engine.QueryStats();
			const double secs = (os_gettime_ns() - t0) / 1e9;
			blog(LOG_INFO, "[selftest] delayed stream: %d frames in %.1f s, %llu bytes", engine.Targets()[0].frames, secs,
			     (unsigned long long)(engine.Targets()[0].output ? obs_output_get_total_bytes(engine.Targets()[0].output) : 0));
			rep.Check(QStringLiteral("推流延遲 2 秒：設定生效、資料照樣送出"), dok && delay == 2 && flowing,
				  QStringLiteral("延遲 %1 秒，%2，已送出 %3 幀%4").arg(delay)
					  .arg(dStarted ? QStringLiteral("已連線") : QStringLiteral("沒有連線"))
					  .arg(engine.Targets()[0].frames)
					  .arg(de.empty() ? QString() : QStringLiteral("；") + QString::fromStdString(de)));
			engine.StopStreaming();
			waitFor([&] { return !engine.Streaming(); }, 20000);
			engine.Targets().clear();
		}

		// 推流格式：只有全部目標都是 YouTube 才用 H.265／AV1，其他情況一律 H.264
		rep.Check(QStringLiteral("H.265／AV1 只給 YouTube"),
			  TargetTakesCodec("rtmps://a.rtmps.youtube.com/live2", "hevc") &&
				  TargetTakesCodec("rtmp://a.rtmp.youtube.com/live2", "av1") &&
				  !TargetTakesCodec("rtmps://live-api-s.facebook.com:443/rtmp/", "hevc") &&
				  !TargetTakesCodec("rtmp://live.twitch.tv/app", "hevc") && !TargetTakesCodec("srt://x:1", "hevc") &&
				  TargetTakesCodec("rtmp://live.twitch.tv/app", "h264"));
		auto codecTest = [&](const QString &label, const std::string &encoderId, const std::string &server,
				     const std::string &expect, bool warnOnly) {
			Target ct;
			ct.name = "格式巡檢";
			ct.server = server;
			ct.key = "selftest-codec";
			engine.Targets().clear();
			engine.Targets().push_back(ct);
			EncodeConfig ccfg;
			ccfg.encoderId = encoderId;
			ccfg.videoKbps = 3000;
			ccfg.codec = "hevc";
			std::string ce;
			const bool cok = engine.StartStreaming(ccfg, ce);
			const std::string used = engine.ActiveCodec();
			const bool sent = cok && waitFor([&] {
				engine.QueryStats();
				return engine.Targets()[0].frames > 30;
			}, 45000);
			rep.Check(label, sent && used == expect,
				  QStringLiteral("用 %1，已送出 %2 幀%3")
					  .arg(QString::fromUtf8(CodecName(used)))
					  .arg(engine.Targets()[0].frames)
					  .arg(ce.empty() ? QString() : QStringLiteral("；") + QString::fromStdString(ce)),
				  warnOnly);
			engine.StopStreaming();
			waitFor([&] { return !engine.Streaming(); }, 20000);
			engine.Targets().clear();
		};
		const std::string sink = rtmpUrl.toUtf8().toStdString();
		codecTest(QStringLiteral("選 H.265 但目標不是 YouTube：自動用 H.264 推流"), "obs_x264", sink, "h264", false);
		// 網址帶 youtube.com 只是讓程式當成 YouTube，實際還是推到本機的測試伺服器
		if (!engine.EncoderForCodec("obs_x264", "hevc").empty())
			codecTest(QStringLiteral("H.265 推流（顯示卡編碼）"), "obs_x264", sink + "/youtube.com", "hevc", true);
		else
			codecTest(QStringLiteral("沒有 H.265 顯示卡編碼器：自動用 H.264 推流"), "obs_x264", sink + "/youtube.com",
				  "h264", false);
	} else {
		rep.Check(QStringLiteral("推流（沒有指定測試伺服器，略過）"), false, QString(), true);
	}

	// ------------------------------------------------ SRT／WebRTC 推流
	rep.Section(QStringLiteral("SRT／WebRTC 推流"));
	{
		rep.Check(QStringLiteral("網址決定推流方式"),
			  ProtocolOf("srt://x:1") == StreamProtocol::Srt && ProtocolOf("RIST://x:1") == StreamProtocol::Srt &&
				  ProtocolOf("https://x/whip") == StreamProtocol::Whip &&
				  ProtocolOf("rtmps://x/app") == StreamProtocol::Rtmp &&
				  ProtocolOf("rtmp://x/app") == StreamProtocol::Rtmp);
		bool haveMpegts = false, haveWhip = false;
		const char *oid = nullptr;
		for (size_t i = 0; obs_enum_output_types(i, &oid); i++) {
			haveMpegts = haveMpegts || (oid && std::strcmp(oid, "ffmpeg_mpegts_muxer") == 0);
			haveWhip = haveWhip || (oid && std::strcmp(oid, "whip_output") == 0);
		}
		rep.Check(QStringLiteral("SRT 與 WebRTC（WHIP）推流元件都在"), haveMpegts && haveWhip,
			  QStringLiteral("SRT %1、WHIP %2").arg(haveMpegts ? "有" : "無").arg(haveWhip ? "有" : "無"));

		// SRT 自己推、自己收：本機開一個 SRT 接收端，再推流過去，接收端要收到 1920×1080
		const int port = 9871;
		obs_data_t *rs = obs_data_create();
		obs_data_set_bool(rs, "is_local_file", false);
		obs_data_set_string(rs, "input", ("srt://0.0.0.0:" + std::to_string(port) + "?mode=listener&latency=200000").c_str());
		obs_data_set_string(rs, "input_format", "mpegts");
		obs_data_set_bool(rs, "close_when_inactive", false);
		obs_data_set_bool(rs, "restart_on_activate", false); // 一建立就開始收（不要等送出）
		obs_data_set_int(rs, "reconnect_delay_sec", 1);
		Input *rx = engine.AddInput("ffmpeg_source", "SRT 接收（巡檢）", rs);
		obs_data_release(rs);
		pump(1000);
		Target st;
		st.name = "SRT 巡檢";
		st.server = "srt://127.0.0.1:" + std::to_string(port) + "?mode=caller&latency=200000";
		engine.Targets().clear();
		engine.Targets().push_back(st);
		EncodeConfig scfg;
		scfg.encoderId = "obs_x264";
		scfg.videoKbps = 3000;
		{
			std::lock_guard<std::mutex> lock(evMutex);
			events.clear();
		}
		std::string se;
		const bool sok = engine.StartStreaming(scfg, se);
		const bool sStarted = sok && waitFor([&] { return eventSeen(0, "started"); }, 15000);
		rep.Check(QStringLiteral("SRT 推流連上接收端"), sStarted,
			  QString::fromStdString(se.empty() ? engine.Targets()[0].status : se));
		const bool sGot = sStarted && rx && waitFor([&] {
			return obs_source_get_width(rx->source) == 1920 && obs_source_get_height(rx->source) == 1080;
		}, 20000);
		rep.Check(QStringLiteral("SRT 接收端收到 1920×1080 畫面"), sGot,
			  rx ? QStringLiteral("%1×%2").arg(obs_source_get_width(rx->source)).arg(obs_source_get_height(rx->source))
			     : QStringLiteral("無法建立接收端"));
		engine.StopStreaming();
		rep.Check(QStringLiteral("停止 SRT 推流"), waitFor([&] { return !engine.Streaming(); }, 20000));
		engine.Targets().clear();
		if (rx)
			engine.RemoveInput(rx->uid);

		// WebRTC（WHIP）伺服器連不上：要回報失敗、不能當機
		Target wt;
		wt.name = "WHIP 巡檢";
		wt.server = "http://127.0.0.1:9/whip";
		wt.key = "token";
		engine.Targets().push_back(wt);
		{
			std::lock_guard<std::mutex> lock(evMutex);
			events.clear();
		}
		std::string we;
		if (engine.StartStreaming(scfg, we)) {
			const bool reported = waitFor([&] { return eventSeen(0, "failed") || eventSeen(0, "stopped"); }, 20000);
			if (engine.Streaming())
				engine.StopStreaming();
			waitFor([&] { return !engine.Streaming(); }, 20000);
			rep.Check(QStringLiteral("WebRTC（WHIP）伺服器連不上時回報失敗、不當機"), reported && !engine.Streaming(),
				  QString::fromUtf8(engine.Targets()[0].status.c_str()));
		} else {
			rep.Check(QStringLiteral("WebRTC（WHIP）伺服器連不上時回報失敗、不當機"), !we.empty(),
				  QString::fromUtf8(we.c_str()));
		}
		engine.Targets().clear();
	}

	// ------------------------------------------------ 虛擬攝影機（Windows）
	rep.Section(QStringLiteral("虛擬攝影機"));
#ifdef _WIN32
	{
		const bool required = qEnvironmentVariableIntValue("MEIKOU_REQUIRE_VCAM") == 1;
		const bool sup = vcam::Supported();
		if (IsStoreEdition())
			rep.Check(QStringLiteral("商店版：沒有虛擬攝影機元件（會議模式用 NDI）"), !sup);
		else
			rep.Check(QStringLiteral("內建虛擬攝影機元件（Meikou Virtual Camera）"), sup,
			  QString::fromStdString(vcam::ModulePath()), !required);
		if (sup) {
			std::string ie;
			const bool inst = vcam::Installed() || vcam::Install(true, ie, 60000);
			rep.Check(QStringLiteral("註冊虛擬攝影機（系統管理員允許）"), inst, QString::fromStdString(ie), !required);
			if (inst) {
				std::string ve;
				const bool on = engine.StartVirtualCam(ve);
				rep.Check(QStringLiteral("開啟虛擬攝影機"), on && engine.VirtualCamActive(), QString::fromStdString(ve));

				// 會議軟體列攝影機的方式（DirectShow 的視訊輸入裝置清單）
				std::string sysNames;
				const bool listed = waitFor([&] { return vcam::ListedAsCamera(sysNames); }, 10000);
				blog(LOG_INFO, "[vcam] Windows camera list: %s", sysNames.empty() ? "(empty)" : sysNames.c_str());
				rep.Check(QStringLiteral("Windows 攝影機清單裡有「Meikou Virtual Camera」（會議軟體看得到）"), listed,
					  sysNames.empty() ? QStringLiteral("清單是空的") : QString::fromStdString(sysNames));

				// 用 DirectShow 攝影機來源當作「會議軟體」：找得到 Meikou Virtual Camera，而且收到播出畫面
				std::string devId;
				std::string dshowNames;
				waitFor([&] {
					dshowNames.clear();
					if (obs_properties_t *props = obs_get_source_properties(platform::kCamera)) {
						if (obs_property_t *list = obs_properties_get(props, "video_device_id")) {
							for (size_t i = 0; i < obs_property_list_item_count(list); i++) {
								const char *name = obs_property_list_item_name(list, i);
								if (!name)
									continue;
								if (!dshowNames.empty())
									dshowNames += "、";
								dshowNames += name;
								if (std::string(name).rfind(vcam::kDeviceName, 0) == 0)
									devId = obs_property_list_item_string(list, i);
							}
						}
						obs_properties_destroy(props);
					}
					return !devId.empty();
				}, 10000);
				blog(LOG_INFO, "[vcam] camera source list: %s", dshowNames.empty() ? "(empty)" : dshowNames.c_str());
				rep.Check(QStringLiteral("攝影機來源清單裡有「Meikou Virtual Camera」"), !devId.empty(),
					  devId.empty() ? QStringLiteral("看到：%1").arg(dshowNames.empty() ? QStringLiteral("（空的）")
												 : QString::fromStdString(dshowNames))
							: QString::fromStdString(devId));
				if (!devId.empty() && on) {
					obs_data_t *cs = obs_data_create();
					obs_data_set_string(cs, "video_device_id", devId.c_str());
					Input *cam = engine.AddInput(platform::kCamera, "虛擬攝影機接收（巡檢）", cs);
					obs_data_release(cs);
					const bool got = cam && waitFor([&] {
						return obs_source_get_width(cam->source) == 1920 && obs_source_get_height(cam->source) == 1080;
					}, 20000);
					rep.Check(QStringLiteral("從虛擬攝影機收到 1920×1080 播出畫面"), got,
						  cam ? QStringLiteral("%1×%2").arg(obs_source_get_width(cam->source))
								.arg(obs_source_get_height(cam->source))
						      : QStringLiteral("無法建立"));
					if (cam)
						engine.RemoveInput(cam->uid);
				}
				engine.StopVirtualCam();
				rep.Check(QStringLiteral("關閉虛擬攝影機"), !engine.VirtualCamActive());
			}
		}
	}
#else
	rep.Check(QStringLiteral("macOS 沒有內建虛擬攝影機（會議模式改用 NDI Virtual Input）"), !vcam::Supported());
#endif

	// ------------------------------------------------ NDI
	rep.Section(QStringLiteral("NDI"));
	{
		bool haveOut = false;
		const char *oid = nullptr;
		for (size_t i = 0; obs_enum_output_types(i, &oid); i++)
			haveOut = haveOut || (oid && std::strcmp(oid, kNdiOutputId) == 0);
		rep.Check(QStringLiteral("NDI 訊號源與 NDI 輸出已註冊"),
			  obs_source_get_display_name(kNdiSourceId) != nullptr && haveOut);

		// CI 有裝 NDI Runtime 時會設 MEIKOU_REQUIRE_NDI=1，這時候一定要載入成功
		const bool required = qEnvironmentVariableIntValue("MEIKOU_REQUIRE_NDI") == 1;
		const bool avail = ndi::Available();
		rep.Check(QStringLiteral("載入 NDI Runtime"), avail,
			  avail ? QString::fromStdString(ndi::Version() + "｜" + ndi::LoadedPath())
				: QString::fromStdString(ndi::LoadError()) + QStringLiteral("（沒裝時 NDI 功能關閉，其他功能不受影響）"),
			  !required);
		if (avail) {
			const std::string outName = "Meikou SelfTest " + std::to_string(QCoreApplication::applicationPid());
			std::string nerr;
			const bool started = engine.StartNdiOutput(outName, nerr);
			rep.Check(QStringLiteral("開啟 NDI 輸出（送出播出畫面）"), started && engine.NdiOutputActive(),
				  QString::fromStdString(nerr));
			const bool sending = started && waitFor([&] { return engine.NdiOutputFrameCount() > 15; }, 8000);
			rep.Check(QStringLiteral("NDI 輸出持續送出畫面"), sending,
				  QStringLiteral("%1 格").arg((qulonglong)engine.NdiOutputFrameCount()));

			// 自己送、自己收：在區網名單裡找到剛剛送出的來源，再用 NDI 訊號源接回來
			std::string found;
			waitFor([&] {
				found = ndi::WaitForSourceNamed(outName, 10);
				return !found.empty();
			}, 15000);
			rep.Check(QStringLiteral("在區網名單裡找到自己送出的 NDI 來源"), !found.empty(),
				  QString::fromStdString(found.empty() ? std::string("（這台機器的網路不允許 NDI 搜尋）") : found),
				  found.empty());
			if (!found.empty()) {
				obs_data_t *ns = obs_data_create();
				obs_data_set_string(ns, "ndi_name", found.c_str());
				Input *nin = engine.AddInput(kNdiSourceId, "NDI 巡檢", ns);
				obs_data_release(ns);
				const bool gotVideo =
					nin && waitFor([&] { return obs_source_get_width(nin->source) == 1920 &&
								    obs_source_get_height(nin->source) == 1080; },
						       15000);
				rep.Check(QStringLiteral("NDI 訊號源收到 1920×1080 畫面"), gotVideo,
					  nin ? QStringLiteral("%1×%2").arg(obs_source_get_width(nin->source))
							.arg(obs_source_get_height(nin->source))
					      : QStringLiteral("無法建立"));
				rep.Check(QStringLiteral("NDI 訊號源連線狀態"), nin && NdiSourceConnected(nin->source));
				// 換來源名稱（換到不存在的來源）不當機、畫面清掉
				if (nin) {
					obs_data_t *ch = obs_data_create();
					obs_data_set_string(ch, "ndi_name", "NOBODY (none)");
					obs_source_update(nin->source, ch);
					obs_data_release(ch);
					// 換來源由接收執行緒處理，忙碌的機器可能超過 1 秒；等到斷開，再確認沒有又連回舊來源
					QElapsedTimer switchTimer;
					switchTimer.start();
					const bool left = waitFor([&] { return !NdiSourceConnected(nin->source); }, 5000);
					const qint64 leftMs = switchTimer.elapsed();
					pump(800);
					rep.Check(QStringLiteral("NDI 訊號源換來源不當機"), left && !NdiSourceConnected(nin->source),
						  QStringLiteral("%1 毫秒後離開舊來源").arg(leftMs));
					engine.RemoveInput(nin->uid);
				}
			}
			engine.StopNdiOutput();
			rep.Check(QStringLiteral("關閉 NDI 輸出"), !engine.NdiOutputActive());
			// 開著 NDI 輸出時換幀率：會先暫停再自動接回
			if (engine.StartNdiOutput(outName, nerr)) {
				std::string verr;
				const bool reset = engine.ResetVideo(60, 1, verr) && engine.ResetVideo(30, 1, verr);
				rep.Check(QStringLiteral("NDI 輸出中換幀率，輸出自動接回"), reset && engine.NdiOutputActive(),
					  QString::fromStdString(verr));
				engine.StopNdiOutput();
			}
		}
	}

	// ------------------------------------------------ 專案
	rep.Section(QStringLiteral("網路影片"));
	{
		const bool urlOk = IsPageUrl(QStringLiteral("https://www.youtube.com/watch?v=jNQXAC9IVRw")) &&
				   IsPageUrl(QStringLiteral("https://www.facebook.com/watch/?v=1")) &&
				   IsPageUrl(QStringLiteral("https://fb.watch/abc/")) && !IsPageUrl(QStringLiteral("rtmp://a/live")) &&
				   !IsPageUrl(QStringLiteral("https://cdn.example.com/live/index.m3u8"));
		rep.Check(QStringLiteral("分辨網頁網址（YouTube、Facebook）與串流網址"), urlOk);
		QElapsedTimer tt;
		tt.start();
		QString terr;
		const bool tools = InstallToolsSync(terr);
		if (IsStoreEdition())
			rep.Check(QStringLiteral("商店版：不下載 yt-dlp／Deno，會說明原因"), !tools && !ToolsReady() && !terr.isEmpty(), terr);
		else
			rep.Check(QStringLiteral("下載解析工具 yt-dlp＋Deno 並核對 SHA-256"), tools && ToolsReady(),
			  tools ? QStringLiteral("%1 秒").arg(tt.elapsed() / 1000.0, 0, 'f', 1) : terr);
		if (tools) {
			ResolvedMedia m;
			QString rerr;
			tt.restart();
			const bool r = ResolveSync(QStringLiteral("https://www.youtube.com/watch?v=jNQXAC9IVRw"), m, rerr, 150000);
			// 雲端測試機的 IP 常被 YouTube 當成機器人擋下，所以只當提醒
			rep.Check(QStringLiteral("解析 YouTube 影片網址"), r,
				  r ? QStringLiteral("「%1」%2 秒").arg(m.title).arg(tt.elapsed() / 1000.0, 0, 'f', 1) : rerr, true);
			if (r) {
				obs_data_t *ns = obs_data_create();
				obs_data_set_bool(ns, "is_local_file", false);
				obs_data_set_string(ns, "input", m.url.toUtf8().constData());
				obs_data_set_bool(ns, "restart_on_activate", !m.live);
				Input *yt = engine.AddInput("ffmpeg_source", "YouTube 測試", ns);
				obs_data_release(ns);
				Input *ysc = engine.CreateScene("YouTube 測試場景");
				bool shown = false;
				if (yt && ysc) {
					engine.AddSourceToScene(ysc, yt);
					engine.SetPreview(ysc);
					shown = waitFor([&] { return obs_source_get_width(yt->source) > 0; }, 20000);
				}
				rep.Check(QStringLiteral("YouTube 影片在預覽播放"), shown,
					  yt ? QStringLiteral("%1×%2").arg(obs_source_get_width(yt->source)).arg(obs_source_get_height(yt->source))
					     : QString(),
					  true);
				if (yt)
					engine.RemoveInput(yt->uid);
				if (ysc)
					engine.RemoveInput(ysc->uid);
			}
		}
	}

	rep.Section(QStringLiteral("OBS 核心相容性"));
	rep.Check(QStringLiteral("沒有使用 OBS 即將淘汰的功能（升級 OBS 新版時比較順）"), DeprecationWarningCount() == 0,
		  QStringLiteral("OBS 核心 %1，提醒 %2 次").arg(QString::fromUtf8(obs_get_version_string())).arg(DeprecationWarningCount()));

	rep.Section(QStringLiteral("專案存檔"));
	const QByteArray json = QByteArray::fromStdString(engine.SaveProjectJson());
	QJsonParseError pe;
	const QJsonObject proj = QJsonDocument::fromJson(json, &pe).object();
	rep.Check(QStringLiteral("專案檔是正確的 JSON"), pe.error == QJsonParseError::NoError);
	int scenesSaved = 0, layersSaved = 0, overlayLayersSaved = 0;
	for (const auto &v : proj.value(QStringLiteral("inputs")).toArray()) {
		const QJsonObject o = v.toObject();
		if (o.value(QStringLiteral("scene")).toBool()) {
			scenesSaved++;
			for (const auto &l : o.value(QStringLiteral("layers")).toArray()) {
				if (l.toObject().contains(QStringLiteral("overlay")))
					overlayLayersSaved++;
				else
					layersSaved++;
			}
		}
	}
	rep.Check(QStringLiteral("場景與圖層有存進專案"), scenesSaved == 2 && layersSaved == 3,
		  QStringLiteral("%1 個場景、%2 層").arg(scenesSaved).arg(layersSaved));
	rep.Check(QStringLiteral("場景裡的疊加有存進專案"), overlayLayersSaved == 4, QStringLiteral("%1 個").arg(overlayLayersSaved));
	bool fieldsOk = false;
	for (const auto &v : proj.value(QStringLiteral("overlays")).toArray()) {
		const QJsonObject o = v.toObject();
		if (o.value(QStringLiteral("kind")).toString() == QLatin1String("lower") && o.contains(QStringLiteral("vertical")) &&
		    o.contains(QStringLiteral("italic")) && o.contains(QStringLiteral("style")) && o.contains(QStringLiteral("color2")))
			fieldsOk = true;
	}
	rep.Check(QStringLiteral("圖卡的版型、配色、直式、斜體有存進專案"), fieldsOk);
	rep.Check(QStringLiteral("專案格式版本 2"), proj.value(QStringLiteral("version")).toInt() == 2);

	// ------------------------------------------------ 幀率
	rep.Section(QStringLiteral("輸出設定"));
	pump(300);
	std::string fe;
	const bool fps60 = engine.ResetVideo(60, 1, fe);
	struct obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	rep.Check(QStringLiteral("切換到 60fps"), fps60 && ovi.fps_num == 60, QString::fromUtf8(fe.c_str()));
	const bool fps2997 = engine.ResetVideo(30000, 1001, fe);
	rep.Check(QStringLiteral("切換到 29.97fps"), fps2997);
	engine.ResetVideo(30, 1, fe);
	rep.Check(QStringLiteral("輸出固定 1920×1080"), ovi.base_width == 1920 && ovi.base_height == 1080 &&
								   ovi.output_width == 1920 && ovi.output_height == 1080);

	// ------------------------------------------------ 說明與更新
	rep.Section(QStringLiteral("說明與更新"));
	{
		const bool cmpOk = CompareVersions(QStringLiteral("2.0.0-m2.23"), QStringLiteral("2.0.0-m2.22")) > 0 &&
				   CompareVersions(QStringLiteral("2.0.0-m2.9"), QStringLiteral("2.0.0-m2.10")) < 0 &&
				   CompareVersions(QStringLiteral("2.0.0"), QStringLiteral("2.0.0-m2.99")) > 0 &&
				   CompareVersions(QStringLiteral("v2.0.0-m2.22"), QStringLiteral("2.0.0-m2.22")) == 0;
		rep.Check(QStringLiteral("版本比較（m2.9 < m2.10、正式版 > 測試版）"), cmpOk);

		const QByteArray sample = R"([
		  {"tag_name":"v2.0.0-m2.9","draft":false,"name":"old","body":"a","html_url":"u9",
		   "assets":[{"name":"MeikouLiveStudio-2.0.0-m2.9-Windows-x64-Setup.exe","size":10,"browser_download_url":"d9","digest":"sha256:AA"},
			     {"name":"MeikouLiveStudio-2.0.0-m2.9-macOS-AppleSilicon.pkg","size":11,"browser_download_url":"m9"}]},
		  {"tag_name":"v2.0.0-m2.30","draft":true,"assets":[{"name":"MeikouLiveStudio-2.0.0-m2.30-Windows-x64-Setup.exe"}]},
		  {"tag_name":"v2.0.0-m2.12","draft":false,"name":"new","body":"b","html_url":"u12",
		   "assets":[{"name":"MeikouLiveStudio-2.0.0-m2.12-Windows-x64-Setup.exe","size":12,"browser_download_url":"d12","digest":"sha256:BB"},
			     {"name":"MeikouLiveStudio-2.0.0-m2.12-macOS-AppleSilicon.pkg","size":13,"browser_download_url":"m12","digest":"sha256:CC"}]},
		  {"tag_name":"v2.0.0-m2.15","draft":false,"name":"win only","body":"c","html_url":"u15",
		   "assets":[{"name":"MeikouLiveStudio-2.0.0-m2.15-Windows-x64-Setup.exe","size":15,"browser_download_url":"d15","digest":"sha256:DD"}]}
		])";
		ReleaseInfo win, mac;
		QString perr;
		const bool pw = ParseLatestRelease(sample, QStringLiteral("-Windows-x64-Setup.exe"), win, perr);
		const bool pm = ParseLatestRelease(sample, QStringLiteral("-macOS-AppleSilicon.pkg"), mac, perr);
		rep.Check(QStringLiteral("找出最新版（跳過草稿、只看這個平台的安裝檔）"),
			  pw && win.version == QLatin1String("2.0.0-m2.12") && win.sha256 == QLatin1String("bb") && pm &&
				  mac.version == QLatin1String("2.0.0-m2.12") && mac.sha256 == QLatin1String("cc"),
			  win.version + QStringLiteral("／") + mac.version);
		rep.Check(QStringLiteral("只有單一平台的版本不會被當成更新（兩版要一起發布）"),
			  win.version != QLatin1String("2.0.0-m2.15") && mac.version != QLatin1String("2.0.0-m2.15"));

		const QString log = ChangelogText();
		rep.Check(QStringLiteral("更新歷程有內建在程式裡"), log.count(QStringLiteral("\n## ")) >= 5,
			  QStringLiteral("%1 個版本段落").arg(log.count(QStringLiteral("\n## "))));
		rep.Check(QStringLiteral("更新歷程有這一版的說明"), log.contains(QStringLiteral("## ") + QString::fromUtf8(MEIKOU_VERSION)),
			  QString::fromUtf8(MEIKOU_VERSION), true);

		// 手機 SRT 連線紀錄（內建 Tailscale 元件寫的）也要附進報告；測試機上沒有就先放一份假的
		QDir().mkpath(Tailnet::StateDir());
		const QString phoneLog = QDir(Tailnet::StateDir()).filePath(QStringLiteral("phone-srt.log"));
		const bool fakePhoneLog = !QFile::exists(phoneLog);
		if (fakePhoneLog) {
			QFile f(phoneLog);
			if (f.open(QIODevice::WriteOnly))
				f.write("2026-12-22 12:00:00 [self-test] 開始收到手機的 SRT\n");
		}
		QString rerr;
		const QString reportDir = ExportProblemReport(configDir, rerr, QDir(configDir).filePath(QStringLiteral("reports")));
		const QStringList reportFiles = QDir(reportDir).entryList(QDir::Files);
		if (fakePhoneLog)
			QFile::remove(phoneLog);
		rep.Check(QStringLiteral("匯出問題報告（紀錄檔＋系統資訊）"),
			  !reportDir.isEmpty() && reportFiles.contains(QStringLiteral("系統資訊.txt")) && reportFiles.size() >= 2,
			  reportFiles.join(u'、'));
		rep.Check(QStringLiteral("問題報告附上手機 SRT 連線紀錄"),
			  reportFiles.contains(QStringLiteral("手機 SRT 連線紀錄.txt")), reportFiles.join(u'、'));
		rep.Check(QStringLiteral("FFmpeg 的解碼／網路錯誤會寫進紀錄"), FfmpegLogCaptureWorks(),
			  QStringLiteral("已收到 %1 行").arg(FfmpegLogLines()));

		// 連到正式的 GitHub Releases：找版本、下載這個平台的安裝檔、核對雜湊（不執行安裝）
		QByteArray json;
		QString ferr;
		ReleaseInfo live;
		const bool fetched = FetchReleasesSync(json, ferr) && ParseLatestRelease(json, PlatformAssetSuffix(), live, ferr);
		rep.Check(QStringLiteral("連線檢查更新（GitHub Releases）"), fetched,
			  fetched ? QStringLiteral("線上最新 %1").arg(live.version) : ferr, true);
		if (fetched) {
			const QString path = QDir(configDir).filePath(QStringLiteral("update/") + live.assetName);
			QString derr;
			QElapsedTimer dt;
			dt.start();
			const bool dl = DownloadSync(live.url, path, derr);
			const bool sizeOk = dl && QFileInfo(path).size() == live.size;
			const bool hashOk = sizeOk && VerifySha256(path, live.sha256, derr);
			rep.Check(QStringLiteral("下載安裝檔並核對完整性"), dl && sizeOk && hashOk && !live.sha256.isEmpty(),
				  dl ? QStringLiteral("%1 MB、%2 秒、SHA-256 %3")
					       .arg(QFileInfo(path).size() / 1048576.0, 0, 'f', 1)
					       .arg(dt.elapsed() / 1000.0, 0, 'f', 1)
					       .arg(hashOk ? QStringLiteral("相符") : QStringLiteral("不符"))
				     : derr,
				  !dl); // 網路問題只提醒；下載成功但核對不符就是失敗
			QString herr;
			rep.Check(QStringLiteral("檔案被改過時拒絕安裝"), dl && !VerifySha256(path, QString(64, u'0'), herr));
			QFile::remove(path);
		}
	}

	// ------------------------------------------------ 介面截圖
	rep.Section(QStringLiteral("介面"));
	{
		const QString projectPath = QDir(configDir).filePath(QStringLiteral("selftest-project.json"));
		{
			// 推流目標：一個填好（應該收合成摘要）、一個還沒填金鑰（應該展開）
			engine.Targets().clear();
			Target yt;
			yt.name = "YouTube";
			yt.server = "rtmp://a.rtmp.youtube.com/live2";
			yt.key = "abcd-efgh-ijkl-mnop-qrst";
			Target custom;
			custom.name = "自訂 RTMP／RTMPS";
			custom.server = "rtmps://live-api-s.facebook.com:443/rtmp/";
			engine.Targets().push_back(yt);
			engine.Targets().push_back(custom);
		}
		auto *window = new MainWindow(engine, projectPath);
		window->resize(1600, 940);
		window->show();
		pump(2500);
		const QImage ui = window->grab().toImage();
		ui.save(QDir(shotsDir).filePath(QStringLiteral("ui.png")));
		rep.Check(QStringLiteral("主視窗開啟"), !ui.isNull() && ui.width() > 800, QStringLiteral("ui.png"));
		{
			// 視窗放到最大：下方左右各半，功能分頁不能消失
			window->showMaximized();
			pump(800);
			auto *bs = window->findChild<QSplitter *>(QStringLiteral("bottomSplit"));
			QList<int> sz = bs ? bs->sizes() : QList<int>();
			const bool half = sz.size() == 2 && sz[0] > 300 && sz[1] > 300 && std::abs(sz[0] - sz[1]) < (sz[0] + sz[1]) / 4;
			window->grab().toImage().save(QDir(shotsDir).filePath(QStringLiteral("ui-maximized.png")));
			rep.Check(QStringLiteral("最大化時下方左右各半（場景列｜功能分頁）"), half && bs->widget(1)->isVisible(),
				  sz.size() == 2 ? QStringLiteral("%1 ｜ %2").arg(sz[0]).arg(sz[1]) : QStringLiteral("找不到分隔"));
			// 把右邊功能區拉到最窄：每個分頁的內容都要縮得進去，不能被切掉
			QStringList clipped;
			if (bs) {
				bs->setSizes({4000, 10});
				pump(400);
				auto *tw = bs->widget(1)->findChild<QTabWidget *>() ? bs->widget(1)->findChild<QTabWidget *>()
										     : qobject_cast<QTabWidget *>(bs->widget(1));
				for (int i = 0; tw && i < tw->count(); i++) {
					tw->setCurrentIndex(i);
					pump(200);
					auto *sa = qobject_cast<QScrollArea *>(tw->widget(i));
					if (sa && sa->widget() && sa->widget()->minimumSizeHint().width() > sa->viewport()->width() + 4)
						clipped << QStringLiteral("%1（需要 %2、只有 %3）")
								   .arg(tw->tabText(i))
								   .arg(sa->widget()->minimumSizeHint().width())
								   .arg(sa->viewport()->width());
				}
				window->grab().toImage().save(QDir(shotsDir).filePath(QStringLiteral("ui-narrow-panel.png")));
				bs->setSizes({800, 800});
				pump(200);
			}
			rep.Check(QStringLiteral("功能區拉到最窄時內容等比例縮小、不被切掉"), bs && clipped.isEmpty(),
				  clipped.isEmpty() ? QStringLiteral("混音台、推流／錄影、疊加素材、訊號源") : clipped.join(u'、'));
			window->showNormal();
			pump(500);
		}
		{
			// 省電：縮到最小時監看畫面停止繪製，輸出照常；還原後繼續畫
			const auto displays = window->findChildren<Display *>();
			auto drawn = [&] {
				uint64_t n = 0;
				for (Display *d : displays)
					n += d->DrawnFrames();
				return n;
			};
			const uint64_t d0 = drawn();
			const bool before = waitFor([&] { return drawn() > d0 + 4; }, 15000);
			window->showMinimized();
			const bool minimized = waitFor([&] { return window->isMinimized(); }, 10000);
			pump(500);
			const uint64_t d1 = drawn();
			const uint32_t out1 = obs_get_total_frames();
			pump(2000);
			const uint64_t whileMin = drawn() - d1;
			const uint32_t outMin = obs_get_total_frames() - out1;
			window->showNormal();
			const uint64_t d2 = drawn();
			const bool after = waitFor([&] { return !window->isMinimized() && drawn() > d2 + 4; }, 15000);
			rep.Check(QStringLiteral("縮到最小時監看畫面停止繪製、輸出照常，還原後恢復"),
				  before && minimized && whileMin == 0 && outMin > 0 && after,
				  QStringLiteral("%1 個監看畫面；縮小 2 秒：監看畫 %2 格、輸出 %3 格；還原後%4")
					  .arg(displays.size())
					  .arg(whileMin)
					  .arg(outMin)
					  .arg(after ? QStringLiteral("有畫面") : QStringLiteral("沒有畫面")));
			pump(500);
		}
		{
			// 鎖定版面：分隔線拖不動、記住鎖定當下的版面；解除後可以再調整
			QAction *lock = nullptr;
			for (QAction *act : window->findChildren<QAction *>())
				if (act->isCheckable() && act->text().startsWith(QStringLiteral("鎖定版面")))
					lock = act;
			auto *ms = window->findChild<QSplitter *>(QStringLiteral("mainSplit"));
			bool lockedOk = false, unlockedOk = false;
			if (lock && ms) {
				lock->setChecked(true);
				pump(200);
				lockedOk = !ms->handle(1)->isEnabled() && QSettings().value("window/layoutLocked").toBool() &&
					   !QSettings().value("window/lockedMainSplit").toByteArray().isEmpty();
				lock->setChecked(false);
				pump(200);
				unlockedOk = ms->handle(1)->isEnabled() && !QSettings().value("window/layoutLocked").toBool();
			}
			rep.Check(QStringLiteral("鎖定版面（固定分隔線、記住大小位置）與解除鎖定"), lockedOk && unlockedOk);
		}
		bool helpOk = false;
		for (QPushButton *b : window->findChildren<QPushButton *>()) {
			if (b->text() == QStringLiteral("說明") && b->menu()) {
				QStringList items;
				for (QAction *act : b->menu()->actions())
					items << act->text();
				helpOk = items.contains(QStringLiteral("更新歷程…")) && items.contains(QStringLiteral("檢查更新…")) != IsStoreEdition() &&
					 items.contains(QStringLiteral("匯出問題報告…"));
			}
		}
		rep.Check(QStringLiteral("說明選單（更新歷程、檢查更新、問題報告）"), helpOk);
		if (!IsStoreEdition()) { // 商店版由 Microsoft Store 更新，沒有這個視窗
			auto *ud = new UpdateDialog(window, false);
			ud->StartCheck();
			waitFor([&] { return !ud->findChild<QProcess *>(); }, 30000);
			pump(300);
			ud->show();
			pump(400);
			ud->grab().toImage().save(QDir(shotsDir).filePath(QStringLiteral("update-dialog.png")));
			delete ud;
		}

		// 推流目標：網址、金鑰上下排列、完整寬度；填好的收合，點摘要展開
		if (auto *tabs = window->findChild<QTabWidget *>()) {
			for (int i = 0; i < tabs->count(); i++)
				if (tabs->tabText(i).contains(QStringLiteral("推流")))
					tabs->setCurrentIndex(i);
		}
		pump(400);
		int cards = 0, summaries = 0, wideFields = 0;
		for (QFrame *f : window->findChildren<QFrame *>())
			cards += f->objectName() == QLatin1String("targetCard") ? 1 : 0;
		QPushButton *firstSummary = nullptr;
		for (QPushButton *b : window->findChildren<QPushButton *>()) {
			if (b->objectName() == QLatin1String("targetSummary") && b->isVisible()) {
				summaries++;
				if (!firstSummary)
					firstSummary = b;
			}
		}
		for (QLineEdit *e : window->findChildren<QLineEdit *>())
			wideFields += (e->isVisible() && e->width() >= 280) ? 1 : 0;
		window->grab().toImage().save(QDir(shotsDir).filePath(QStringLiteral("ui-targets.png")));
		{
			QStringList cut;
			for (QPushButton *pb : window->findChildren<QPushButton *>())
				if (pb->isVisible() && pb->text().startsWith(QStringLiteral("＋")) && pb->width() + 2 < pb->sizeHint().width())
					cut << QStringLiteral("%1（%2／%3）").arg(pb->text()).arg(pb->width()).arg(pb->sizeHint().width());
			rep.Check(QStringLiteral("按鈕文字完整顯示（＋ 新增目標等）"), cut.isEmpty(), cut.join(u'、'));
			QStringList outside;
			for (QFrame *card : window->findChildren<QFrame *>(QStringLiteral("targetCard"))) {
				for (QPushButton *pb : card->findChildren<QPushButton *>()) {
					if (!pb->isVisible())
						continue;
					const QRect r(pb->mapTo(card, QPoint(0, 0)), pb->size());
					if (!card->rect().contains(r))
						outside << pb->text();
				}
			}
			rep.Check(QStringLiteral("推流目標卡片的按鈕（移除、顯示…）都在卡片內"), outside.isEmpty(), outside.join(u'、'));
		}
		rep.Check(QStringLiteral("推流目標：填好的收合、沒填完的展開，欄位夠寬"), cards == 2 && summaries == 1 && wideFields >= 2,
			  QStringLiteral("%1 張卡片、%2 個收合、%3 個寬欄位").arg(cards).arg(summaries).arg(wideFields));
		if (firstSummary) {
			emit firstSummary->clicked();
			pump(300);
		}
		int stillCollapsed = 0;
		for (QPushButton *b : window->findChildren<QPushButton *>())
			stillCollapsed += (b->objectName() == QLatin1String("targetSummary") && b->isVisible()) ? 1 : 0;
		window->grab().toImage().save(QDir(shotsDir).filePath(QStringLiteral("ui-targets-open.png")));
		rep.Check(QStringLiteral("點摘要展開完整網址與金鑰"), stillCollapsed == 0);
		engine.Targets().clear();

		// 點不同場景，來源清單只顯示該場景的訊號源與疊加
		auto countButtons = [window](const char *name) {
			int n = 0;
			for (QPushButton *b : window->findChildren<QPushButton *>())
				n += b->objectName() == QLatin1String(name) ? 1 : 0;
			return n;
		};
		auto clickScene = [&](Input *sc) {
			for (QPushButton *b : window->findChildren<QPushButton *>(QStringLiteral("sceneButton")))
				if (b->property("uid").toString() == QString::fromUtf8(sc->uid.c_str())) {
					emit b->clicked();
					break;
				}
			pump(400);
		};
		clickScene(scene);
		const int aSrc = countButtons("busButton"), aOvl = countButtons("ovlButton");
		clickScene(dup);
		const int bSrc = countButtons("busButton"), bOvl = countButtons("ovlButton");
		window->grab().toImage().save(QDir(shotsDir).filePath(QStringLiteral("ui-scene2.png")));
		rep.Check(QStringLiteral("點場景只顯示該場景的訊號源與疊加"), aSrc == 2 && aOvl == 0 && bSrc == 1 && bOvl == 4,
			  QStringLiteral("場景一：%1 訊號源／%2 疊加；場景二：%3／%4").arg(aSrc).arg(aOvl).arg(bSrc).arg(bOvl));
		{
			// 場景、來源左右並排，各自可以選清單（一列一項）或表格（兩欄，由左到右再往下）；拉到最窄也不能被切掉
			auto *rs = window->findChild<QSplitter *>(QStringLiteral("rowsSplit"));
			auto *rowScroll = window->findChild<QScrollArea *>(QStringLiteral("rowScroll"));
			auto *sceneScroll = window->findChild<QScrollArea *>(QStringLiteral("sceneScroll"));
			auto *bs = window->findChild<QSplitter *>(QStringLiteral("bottomSplit"));
			// 依照建立順序檢查每個按鍵的位置：第 i 個要在第 i / 欄數 列、第 i % 欄數 欄
			auto order = [](QScrollArea *area, const char *name, int cols, const QString &when) {
				QStringList out;
				QList<QPushButton *> cells = area->findChildren<QPushButton *>(QString::fromLatin1(name));
				QList<QRect> at;
				for (QPushButton *b : cells) {
					const QRect r(b->mapTo(area->widget(), QPoint(0, 0)), b->size());
					const int i = (int)at.size();
					const bool left = i % cols == 0;
					const bool ok = i == 0 || (left ? r.top() > at[i - 1].bottom() && r.left() == at[0].left()
									: r.top() == at[i - 1].top() && r.left() > at[i - 1].right());
					if (!ok || std::abs(r.width() - (at.isEmpty() ? r.width() : at[0].width())) > 2) // 寬度除不盡時兩欄差 1 像素
						out << QStringLiteral("%1：第 %2 個按鍵位置不對").arg(when).arg(i + 1);
					if (r.right() > area->viewport()->width())
						out << QStringLiteral("%1：第 %2 個按鍵超出欄位").arg(when).arg(i + 1);
					at << r;
				}
				if (cells.isEmpty())
					out << QStringLiteral("%1：沒有按鍵").arg(when);
				return out;
			};
			auto setView = [&](bool grid) {
				for (QPushButton *b : window->findChildren<QPushButton *>(QStringLiteral("viewBtn")))
					if (b->property("grid").toBool() == grid)
						b->click();
				pump(300);
			};
			QStringList bad;
			if (rs && rowScroll && sceneScroll && bs && rs->count() == 2) {
				for (const bool grid : {false, true}) {
					setView(grid);
					const int cols = grid ? 2 : 1;
					auto both = [&](const QString &when) {
						bad += order(sceneScroll, "sceneButton", cols, when + QStringLiteral("場景"));
						bad += order(rowScroll, "busButton", cols, when + QStringLiteral("訊號源"));
						bad += order(rowScroll, "ovlButton", cols, when + QStringLiteral("疊加"));
					};
					const QString view = grid ? QStringLiteral("表格／") : QStringLiteral("清單／");
					both(view);
					const QList<int> before = bs->sizes(), rowsBefore = rs->sizes();
					bs->setSizes({10, 4000});
					pump(300);
					rs->setSizes({4000, 10}); // 來源欄最窄
					pump(300);
					both(view + QStringLiteral("最窄／"));
					window->grab().toImage().save(QDir(shotsDir).filePath(
						grid ? QStringLiteral("ui-grid-narrow.png") : QStringLiteral("ui-rows-narrow.png")));
					bs->setSizes(before);
					rs->setSizes(rowsBefore);
					pump(300);
					if (grid)
						window->grab().toImage().save(QDir(shotsDir).filePath(QStringLiteral("ui-grid.png")));
				}
				const bool remembered = QSettings().value("ui/sceneGrid").toBool() && QSettings().value("ui/sourceGrid").toBool();
				setView(false);
				if (!remembered || QSettings().value("ui/sceneGrid").toBool() || QSettings().value("ui/sourceGrid").toBool())
					bad << QStringLiteral("沒有記住選的排列方式");
			} else {
				bad << QStringLiteral("找不到場景或來源區塊");
			}
			rep.Check(QStringLiteral("場景、來源可選清單或表格（順序正確、拉到最窄也完整、會記住）"), bad.isEmpty(), bad.join(u'、'));

			// 直播中、預覽中用外框和燈號表示，按鍵底色是使用者自己選的
			{
				QStringList wrong;
				for (QPushButton *b : window->findChildren<QPushButton *>(QStringLiteral("sceneButton"))) {
					const std::string uid = b->property("uid").toString().toStdString();
					const QString want = engine.Program() && engine.Program()->uid == uid    ? QStringLiteral("pgm")
							     : engine.Preview() && engine.Preview()->uid == uid ? QStringLiteral("pvw")
														 : QString();
					if (b->property("state").toString() != want)
						wrong << QStringLiteral("場景狀態應該是「%1」").arg(want);
				}
				// 換一個明顯的底色，外框仍然是狀態的顏色、底色是選的顏色
				RowButton probe(QStringLiteral("1"), QStringLiteral("測試"), false);
				probe.resize(200, RowButton::kHeight);
				probe.setColor(QColor(0x25, 0x63, 0xa8));
				probe.setProperty("state", QStringLiteral("pgm"));
				const QImage img = probe.grab().toImage();
				const qreal d = img.devicePixelRatio();
				const QColor edge = img.pixelColor((int)(100 * d), (int)(2 * d)), face = img.pixelColor((int)(150 * d), (int)(16 * d)),
					     lamp = img.pixelColor((int)(18 * d), (int)(16 * d));
				if (edge.red() < 180 || edge.blue() > 150)
					wrong << QStringLiteral("直播中沒有紅外框（%1）").arg(edge.name());
				if (lamp.red() < 180 || lamp.blue() > 180)
					wrong << QStringLiteral("直播中沒有亮紅燈（%1）").arg(lamp.name());
				if (face.blue() < 120 || face.red() > 90)
					wrong << QStringLiteral("沒有保留自訂底色（%1）").arg(face.name());
				rep.Check(QStringLiteral("直播紅框紅燈、預覽綠框綠燈，底色保留自訂顏色"), wrong.isEmpty(), wrong.join(u'、'));
			}
			scene->buttonColor = "#2563a8"; // 後面「專案重新開啟」會檢查顏色有沒有存進專案

			// 「加入既有」同時列出其他場景的訊號源與疊加
			clickScene(scene);
			bool listed = false;
			const auto overlays = engine.SceneLayers(dup);
			for (QPushButton *b : window->findChildren<QPushButton *>()) {
				if (b->text() != QStringLiteral("＋ 加入既有") || !b->menu())
					continue;
				emit b->menu()->aboutToShow();
				for (QAction *act : b->menu()->actions())
					for (const auto &l : overlays)
						listed = listed || (l.isOverlay && act->isEnabled() && act->text() == QString::fromStdString(l.name));
			}
			rep.Check(QStringLiteral("「加入既有」列出其他場景的疊加"), listed);
			clickScene(dup);
		}
		// 每個視窗、分頁、選單：文字有沒有被切掉、元件有沒有互相蓋住或超出外框
		rep.Section(QStringLiteral("介面版面"));
		RunUiAudit(engine, window, shotsDir, [&rep](const QString &item, bool ok, const QString &detail) { rep.Check(item, ok, detail); });
		rep.Section(QStringLiteral("介面"));
		clickScene(dup);
		// 影片：主視窗開著（預覽畫面持續在畫）時才測，跟實際使用一樣
		rep.Section(QStringLiteral("影片播放"));
		{
			const QString clip = QDir(configDir).filePath(QStringLiteral("selftest-obs_x264.mkv"));
			obs_data_t *ms = obs_data_create();
			obs_data_set_bool(ms, "is_local_file", true);
			obs_data_set_string(ms, "local_file", clip.toUtf8().constData());
			obs_data_set_bool(ms, "looping", true);
			obs_data_set_bool(ms, "restart_on_activate", true);
			Input *mv = engine.AddInput("ffmpeg_source", "測試影片", ms);
			obs_data_release(ms);
			Input *mscene = engine.CreateScene("影片測試場景");
			if (mv && mscene) {
				engine.AddSourceToScene(mscene, mv);
				engine.SetPreview(mscene);
				obs_source_t *src = mv->source;
				const bool playing = waitFor(
					[&] { return obs_source_get_width(src) > 0 && obs_source_media_get_state(src) == OBS_MEDIA_STATE_PLAYING; },
					10000);
				rep.Check(QStringLiteral("影片放在預覽就開始播放"), playing,
					  QStringLiteral("%1×%2").arg(obs_source_get_width(src)).arg(obs_source_get_height(src)));
				{
					// 選到畫面外的圖層：預覽自動放大範圍，把圖層和邊框一起顯示出來
					Display *pd = nullptr;
					for (Display *d : window->findChildren<Display *>())
						if (d->IsPreview())
							pd = d;
					const auto ls = engine.SceneLayers(mscene);
					bool viewOk = false;
					QString detail = QStringLiteral("找不到預覽視窗或圖層");
					if (pd && !ls.empty()) {
						const EditTarget lt{std::string(), ls.front().id};
						engine.SetSelection(lt);
						engine.MoveTarget(lt, 2600.0f, 0.0f);
						pump(300);
						CanvasRect r;
						engine.TargetRect(lt, r);
						const QRectF v = pd->CurrentView();
						viewOk = v.contains(QRectF(QPointF(r.x0, r.y0), QPointF(r.x1, r.y1))) &&
							 v.contains(QRectF(0, 0, 1920, 1080));
						detail = QStringLiteral("圖層 %1～%2，顯示範圍 %3～%4")
								 .arg(r.x0, 0, 'f', 0)
								 .arg(r.x1, 0, 'f', 0)
								 .arg(v.left(), 0, 'f', 0)
								 .arg(v.right(), 0, 'f', 0);
						engine.MoveTarget(lt, -2600.0f, 0.0f);
						engine.SetSelection(EditTarget());
						pump(200);
					}
					rep.Check(QStringLiteral("選到畫面外的圖層時，預覽自動放大範圍顯示邊框"), viewOk, detail);
				}
				pump(2500);
				obs_source_media_play_pause(src, true);
				pump(500);
				const int64_t tp = obs_source_media_get_time(src);
				pump(1000);
				const int64_t tp2 = obs_source_media_get_time(src);
				rep.Check(QStringLiteral("暫停"), obs_source_media_get_state(src) == OBS_MEDIA_STATE_PAUSED && std::llabs(tp2 - tp) < 300,
					  QStringLiteral("%1 → %2 ms").arg(tp).arg(tp2));
				obs_source_media_play_pause(src, false);
				pump(800);
				rep.Check(QStringLiteral("繼續播放"), obs_source_media_get_state(src) == OBS_MEDIA_STATE_PLAYING);
				// 先暫停在影片 70% 的位置，送出後應該從頭開始播（測試影片很短會循環，這樣才看得出來）
				// 等影片長度讀出來，再讓它播到 50%–90% 之間暫停（慢的測試機上「跳到某個時間」不一定馬上生效，改用播到那裡）
				waitFor([&] { return obs_source_media_get_duration(src) > 500; }, 3000);
				const int64_t dur = obs_source_media_get_duration(src);
				waitFor([&] {
					const int64_t t = obs_source_media_get_time(src);
					return t > dur / 2 && t < dur * 9 / 10;
				}, 6000);
				obs_source_media_play_pause(src, true);
				pump(300);
				const int64_t before = obs_source_media_get_time(src);
				engine.Cut();
				int64_t after = -1;
				const bool restarted = waitFor([&] {
					after = obs_source_media_get_time(src);
					return obs_source_media_get_state(src) == OBS_MEDIA_STATE_PLAYING && after + 200 < before;
				}, 2000);
				rep.Check(QStringLiteral("送出時影片自動從頭播放"), engine.Program() == mscene && restarted,
					  QStringLiteral("影片長 %1 ms：送出前停在 %2 ms、送出後 %3 ms").arg(dur).arg(before).arg(after));
				obs_source_media_stop(src);
				rep.Check(QStringLiteral("停止"),
					  waitFor([&] { return obs_source_media_get_state(src) == OBS_MEDIA_STATE_STOPPED; }, 3000));
				MediaTogglePlay(&app, src); // 停止後馬上按「播放」要從頭播（含 OBS 停止較慢時的補送）
				rep.Check(QStringLiteral("停止後按播放會從頭播放"),
					  waitFor([&] { return obs_source_media_get_state(src) == OBS_MEDIA_STATE_PLAYING; }, 5000));
				MediaTogglePlay(&app, src); // 再按一次＝暫停
				rep.Check(QStringLiteral("播放中按播放鍵＝暫停"),
					  waitFor([&] { return obs_source_media_get_state(src) == OBS_MEDIA_STATE_PAUSED; }, 3000));
				MediaTogglePlay(&app, src); // 再按一次＝繼續
				waitFor([&] { return obs_source_media_get_state(src) == OBS_MEDIA_STATE_PLAYING; }, 3000);
				obs_source_media_stop(src);
				waitFor([&] { return obs_source_media_get_state(src) == OBS_MEDIA_STATE_STOPPED; }, 3000);
				MediaPlayFromStart(&app, src);
				rep.Check(QStringLiteral("重播"),
					  waitFor([&] { return obs_source_media_get_state(src) == OBS_MEDIA_STATE_PLAYING; }, 5000));
				engine.Cut(); // 撤回，播出換回原本的場景
				pump(300);
			} else {
				rep.Check(QStringLiteral("影片放在預覽就開始播放"), false, QStringLiteral("無法建立影片訊號源"));
			}
			if (mv)
				engine.RemoveInput(mv->uid);
			if (mscene)
				engine.RemoveInput(mscene->uid);
		}
		// ------------------------------------------------ 快捷鍵
		rep.Section(QStringLiteral("快捷鍵"));
		{
			if (QWidget *f = QApplication::focusWidget())
				f->clearFocus();
			auto fire = [&](const QKeySequence &seq) {
				for (QShortcut *sc : window->findChildren<QShortcut *>()) {
					if (sc->key() == seq) {
						QMetaObject::invokeMethod(sc, "activated");
						pump(250);
						return true;
					}
				}
				return false;
			};
			const auto scenes = engine.Scenes();
			int idx = -1;
			for (int i = 0; i < (int)scenes.size() && i < 12; i++)
				if (scenes[i] != engine.Program()) {
					idx = i;
					break;
				}
			if (idx >= 0) {
				Input *target = scenes[idx];
				const bool fk = fire(QKeySequence(Qt::Key_F1 + idx)) && engine.Preview() == target;
				rep.Check(QStringLiteral("F%1：場景放到預覽").arg(idx + 1), fk);

				// 1：目前場景的第一個訊號源顯示／隱藏
				int64_t firstLayer = 0;
				for (const auto &l : engine.SceneLayers(target))
					if (!l.isOverlay) {
						firstLayer = l.id;
						break;
					}
				if (firstLayer) {
					const bool before = engine.LayerVisible(target, firstLayer);
					fire(QKeySequence(Qt::Key_1));
					const bool toggled = engine.LayerVisible(target, firstLayer) != before;
					fire(QKeySequence(Qt::Key_1));
					rep.Check(QStringLiteral("1：訊號源顯示／隱藏，再按一次恢復"),
						  toggled && engine.LayerVisible(target, firstLayer) == before);
				}

				Input *oldProgram = engine.Program();
				fire(QKeySequence(Qt::Key_Return));
				const bool cut1 = engine.Program() == target;
				fire(QKeySequence(Qt::Key_Return));
				rep.Check(QStringLiteral("Enter：直切送出，再按一次換回"), cut1 && engine.Program() == oldProgram);

				fire(QKeySequence(Qt::Key_Space));
				const bool auto1 = waitFor([&] { return engine.Program() == target; }, 3000);
				pump(800); // 等轉場跑完
				fire(QKeySequence(Qt::Key_Space));
				const bool auto2 = waitFor([&] { return engine.Program() == oldProgram; }, 3000);
				pump(800);
				rep.Check(QStringLiteral("空白鍵：轉場送出，再按一次換回"), auto1 && auto2);

				// 在輸入框打字時，快捷鍵不能觸發
				auto *edit = new QLineEdit(window);
				edit->move(0, 0);
				edit->show();
				window->activateWindow();
				edit->setFocus();
				pump(200);
				if (QApplication::focusWidget() == edit) {
					Input *pg = engine.Program();
					fire(QKeySequence(Qt::Key_Return));
					rep.Check(QStringLiteral("在輸入框打字時快捷鍵不會誤觸送出"), engine.Program() == pg);
				} else {
					rep.Check(QStringLiteral("在輸入框打字時快捷鍵不會誤觸送出"), false,
						  QStringLiteral("測試機無法讓視窗取得鍵盤焦點，略過"), true);
				}
				delete edit;
				pump(100);
			} else {
				rep.Check(QStringLiteral("快捷鍵（找不到可以放到預覽的場景）"), false, QString(), true);
			}
		}

		// ------------------------------------------------ 畫面輸出（獨立視窗／全螢幕）
		rep.Section(QStringLiteral("畫面輸出"));
		{
			window->OpenProjector(nullptr);
			pump(500);
			ProjectorWindow *pw = nullptr;
			for (QWidget *tw : QApplication::topLevelWidgets())
				if (tw->objectName() == QLatin1String("projector") && tw->isVisible())
					pw = qobject_cast<ProjectorWindow *>(tw);
			rep.Check(QStringLiteral("播出畫面獨立視窗"), pw && window->ProjectorCount() == 1);
			if (pw)
				pw->grab().save(QDir(shotsDir).filePath(QStringLiteral("projector.png")));
			window->OpenProjector(QGuiApplication::primaryScreen());
			pump(800);
			int fulls = 0;
			for (QWidget *tw : QApplication::topLevelWidgets())
				if (tw->objectName() == QLatin1String("projector") && tw->isVisible() && tw->isFullScreen())
					fulls++;
			rep.Check(QStringLiteral("播出畫面全螢幕到螢幕"), fulls == 1 && window->ProjectorCount() == 2,
				  QStringLiteral("全螢幕 %1 個").arg(fulls), true); // 雲端測試機的虛擬螢幕不一定支援全螢幕
			window->OpenProjector(QGuiApplication::primaryScreen()); // 同一個螢幕不會重複開
			pump(200);
			rep.Check(QStringLiteral("同一個螢幕只開一個全螢幕輸出"), window->ProjectorCount() == 2);
			window->CloseProjectors();
			pump(500);
			int left = 0;
			for (QWidget *tw : QApplication::topLevelWidgets())
				if (tw->objectName() == QLatin1String("projector") && tw->isVisible())
					left++;
			rep.Check(QStringLiteral("關閉所有畫面輸出"), left == 0 && window->ProjectorCount() == 0);
		}

		// ------------------------------------------------ 會議模式
		rep.Section(QStringLiteral("會議模式"));
		{
			window->OpenMeetingDialog();
			pump(400);
			QDialog *md = nullptr;
			for (QWidget *tw : QApplication::topLevelWidgets())
				if (tw->objectName() == QLatin1String("meetingDialog") && tw->isVisible())
					md = qobject_cast<QDialog *>(tw);
			rep.Check(QStringLiteral("開啟會議模式視窗"), md != nullptr);
			const QString tool = MeetingDialog::FindNdiWebcamTool();
			rep.Check(QStringLiteral("檢查 NDI Tools 的 Webcam／Virtual Input"), true,
				  tool.isEmpty() ? QStringLiteral("這台沒有安裝（會顯示下載按鈕）") : tool);
			QPushButton *nb = md ? md->findChild<QPushButton *>(QStringLiteral("meetingNdiBtn")) : nullptr;
			if (md && nb && ndi::Available()) {
				const bool before = engine.NdiOutputActive();
				nb->click();
				const bool toggled = waitFor([&] { return engine.NdiOutputActive() != before; }, 5000);
				nb->click();
				const bool back = waitFor([&] { return engine.NdiOutputActive() == before; }, 5000);
				rep.Check(QStringLiteral("會議模式：一鍵開關 NDI 輸出"), toggled && back);
			} else {
				rep.Check(QStringLiteral("會議模式：一鍵開關 NDI 輸出"), false,
					  QStringLiteral("沒有 NDI Runtime，按鈕停用"), !ndi::Available() ? true : false);
			}
#ifdef _WIN32
			QPushButton *vb = md ? md->findChild<QPushButton *>(QStringLiteral("vcamOnBtn")) : nullptr;
			if (vb && vcam::Installed()) {
				vb->click();
				const bool vOn = waitFor([&] { return engine.VirtualCamActive(); }, 5000);
				vb->click();
				const bool vOff = waitFor([&] { return !engine.VirtualCamActive(); }, 5000);
				rep.Check(QStringLiteral("會議模式：一鍵開關虛擬攝影機"), vOn && vOff);
			} else {
				rep.Check(QStringLiteral("會議模式：一鍵開關虛擬攝影機"), false,
					  vb ? QStringLiteral("虛擬攝影機沒有安裝") : QStringLiteral("找不到按鈕"),
					  qEnvironmentVariableIntValue("MEIKOU_REQUIRE_VCAM") != 1);
			}
#endif
			QPushButton *tb = md ? md->findChild<QPushButton *>(QStringLiteral("meetingToolBtn")) : nullptr;
			rep.Check(QStringLiteral("會議模式：NDI Tools 按鈕"),
				  tb && (tool.isEmpty() ? tb->text().contains(QStringLiteral("下載")) : tb->text().contains(QStringLiteral("開啟"))),
				  tb ? tb->text() : QString());
			if (md) {
				md->grab().save(QDir(shotsDir).filePath(QStringLiteral("meeting.png")));
				md->close();
			}
			pump(200);
		}

		// ------------------------------------------------ 精彩重播：存好放到預覽
		rep.Section(QStringLiteral("精彩重播"));
		{
			EncodeConfig rcfg;
			rcfg.encoderId = "obs_x264";
			std::string re;
			if (engine.StartReplayBuffer(rcfg, 10, configDir.toUtf8().toStdString(), re)) {
				pump(4000);
				engine.SaveReplay();
				const bool got = waitFor([&] { return !window->LastReplayPath().isEmpty(); }, 20000);
				pump(500);
				Input *rs = nullptr;
				for (Input *sc : engine.Scenes())
					if (sc->name == "精彩重播")
						rs = sc;
				rep.Check(QStringLiteral("存好後放到預覽（「精彩重播」場景）"), got && rs && engine.Preview() == rs,
					  QFileInfo(window->LastReplayPath()).fileName());
				engine.StopReplayBuffer();
				if (rs) {
					std::vector<std::string> mediaUids;
					for (const auto &l : engine.SceneLayers(rs))
						if (!l.isOverlay)
							mediaUids.push_back(l.uid);
					engine.RemoveInput(rs->uid);
					for (const auto &u : mediaUids)
						engine.RemoveInput(u);
				}
				pump(300);
			} else {
				rep.Check(QStringLiteral("存好後放到預覽（「精彩重播」場景）"), false, QString::fromStdString(re));
			}
		}

		// ------------------------------------------------ 畫面效果視窗
		{
			Input *vin = nullptr;
			for (Input *in : engine.VideoInputs())
				if (!in->isScene && !in->audioOnly) {
					vin = in;
					break;
				}
			if (vin) {
				window->OpenVideoEffects(vin->uid);
				pump(300);
				QDialog *vd = nullptr;
				for (QWidget *tw : QApplication::topLevelWidgets())
					if (tw->objectName() == QLatin1String("videoFxDialog") && tw->isVisible())
						vd = qobject_cast<QDialog *>(tw);
				QGroupBox *cb = vd ? vd->findChild<QGroupBox *>(QStringLiteral("color")) : nullptr;
				if (cb) {
					cb->setChecked(true);
					pump(100);
					const bool on = fx::Enabled(vin->source, fx::Video::Color);
					cb->setChecked(false);
					pump(100);
					rep.Check(QStringLiteral("「畫面效果」視窗：勾選立刻生效、取消就關閉"),
						  on && !fx::Enabled(vin->source, fx::Video::Color));
				} else {
					rep.Check(QStringLiteral("「畫面效果」視窗"), false, QStringLiteral("視窗沒有打開"));
				}
				if (vd)
					vd->close();
				pump(200);
			}
		}

		// ------------------------------------------------ 混音台
		rep.Section(QStringLiteral("混音台"));
		{
			RegisterToneSource();
			AudioMeter meter;
			obs_add_raw_audio_callback(0, nullptr, AudioMeter::Callback, &meter);
			Input *tone = engine.AddInput(kToneId, "測試音", nullptr);
			auto measure = [&] {
				pump(700); // 等 OBS 的音訊緩衝跟上
				// 量三段取中間值：GitHub 的 Mac 測試機偶爾短暫斷音，單一段會被拉低
				// （2026-12-04 每週檢查：−6 dB 量到 0.316 倍）。標準不變。
				double v[3];
				for (double &x : v) {
					meter.Reset();
					pump(400);
					x = meter.Rms();
				}
				std::sort(v, v + 3);
				return v[1];
			};
			if (tone && tone->audioOnly && tone->channel) {
				const double on = measure();
				rep.Check(QStringLiteral("聲音有送到播出混音"), on > 0.2, QStringLiteral("RMS %1").arg(on, 0, 'f', 3));
				obs_source_set_muted(tone->source, true);
				const double muted = measure();
				rep.Check(QStringLiteral("靜音：播出聽不到"), muted < 0.05, QStringLiteral("RMS %1").arg(muted, 0, 'f', 3));
				obs_source_set_muted(tone->source, false);
				const double unmuted = measure();
				rep.Check(QStringLiteral("取消靜音：立刻恢復"), unmuted > 0.2, QStringLiteral("RMS %1").arg(unmuted, 0, 'f', 3));
				obs_source_set_volume(tone->source, 0.5f); // −6 dB
				const double half = measure();
				rep.Check(QStringLiteral("推桿 −6 dB：音量變一半"), half > on * 0.35 && half < on * 0.65,
					  QStringLiteral("RMS %1 → %2").arg(on, 0, 'f', 3).arg(half, 0, 'f', 3));
				obs_source_set_volume(tone->source, 1.0f);
				obs_source_set_enabled(tone->source, false);
				const double off = measure();
				rep.Check(QStringLiteral("關閉：完全停用"), off < 0.05, QStringLiteral("RMS %1").arg(off, 0, 'f', 3));
				obs_source_set_enabled(tone->source, true);
				const double back = measure();
				rep.Check(QStringLiteral("重新開啟：恢復送出"), back > 0.2, QStringLiteral("RMS %1").arg(back, 0, 'f', 3));

				// ---- 聲音效果：實際量播出音量
				auto setFx = [&](fx::Audio k, bool on, std::initializer_list<std::pair<const char *, double>> vals) {
					obs_data_t *st = obs_data_create();
					for (const auto &kv : vals)
						obs_data_set_double(st, kv.first, kv.second);
					fx::Set(tone->source, k, on, st);
					obs_data_release(st);
				};
				setFx(fx::Audio::Gain, true, {{"db", -6.0}});
				const double g6 = measure();
				rep.Check(QStringLiteral("效果「增益 −6 dB」：音量變一半"), g6 > back * 0.35 && g6 < back * 0.65,
					  QStringLiteral("RMS %1 → %2").arg(back, 0, 'f', 3).arg(g6, 0, 'f', 3));
				setFx(fx::Audio::Gain, false, {{"db", 0.0}});

				setFx(fx::Audio::Limiter, true, {{"threshold", -12.0}});
				const double lim = measure();
				rep.Check(QStringLiteral("效果「限制器 −12 dB」：大聲的部分被壓住"), lim > 0.08 && lim < back * 0.7,
					  QStringLiteral("RMS %1 → %2").arg(back, 0, 'f', 3).arg(lim, 0, 'f', 3));
				setFx(fx::Audio::Limiter, false, {{"threshold", -6.0}});

				setFx(fx::Audio::Compressor, true, {{"ratio", 20.0}, {"threshold", -30.0}, {"output_gain", 0.0}});
				const double comp = measure();
				rep.Check(QStringLiteral("效果「壓縮器」：超過門檻的聲音被壓低"), comp < back * 0.6,
					  QStringLiteral("RMS %1 → %2").arg(back, 0, 'f', 3).arg(comp, 0, 'f', 3));
				setFx(fx::Audio::Compressor, false, {{"ratio", 10.0}, {"threshold", -18.0}});

				setFx(fx::Audio::Gate, true, {{"close_threshold", -3.0}, {"open_threshold", -2.0}});
				const double gate = measure();
				rep.Check(QStringLiteral("效果「噪音門」：低於門檻就關掉"), gate < 0.05,
					  QStringLiteral("RMS %1").arg(gate, 0, 'f', 3));
				setFx(fx::Audio::Gate, false, {{"close_threshold", -32.0}, {"open_threshold", -26.0}});

				fx::Set(tone->source, fx::Audio::Denoise, true);
				const double dn = measure();
				rep.Check(QStringLiteral("效果「降噪」可以開啟（聲音正常、不當機）"), std::isfinite(dn) && dn < 1.0,
					  QStringLiteral("RMS %1").arg(dn, 0, 'f', 3));

				// 全部開啟時順序要固定：降噪 → 噪音門 → 增益 → 壓縮器 → 限制器
				for (fx::Audio k : fx::kAllAudio)
					fx::Set(tone->source, k, true);
				std::vector<std::string> order;
				obs_source_enum_filters(
					tone->source,
					[](obs_source_t *, obs_source_t *f, void *p) {
						static_cast<std::vector<std::string> *>(p)->push_back(obs_source_get_name(f));
					},
					&order);
				std::vector<std::string> expect;
				for (fx::Audio k : fx::kAllAudio)
					expect.push_back(fx::Info(k).name);
				rep.Check(QStringLiteral("效果的順序固定（降噪→噪音門→增益→壓縮器→限制器）"), order == expect);
				for (fx::Audio k : fx::kAllAudio)
					fx::Set(tone->source, k, false);
				const double clean = measure();
				rep.Check(QStringLiteral("效果全部關閉：恢復原本音量"), clean > 0.2,
					  QStringLiteral("RMS %1").arg(clean, 0, 'f', 3));

				fx::SetSyncOffsetMs(tone->source, 300);
				rep.Check(QStringLiteral("聲音延遲 300 ms"), fx::SyncOffsetMs(tone->source) == 300);
				fx::SetSyncOffsetMs(tone->source, 0);
			} else {
				rep.Check(QStringLiteral("聲音有送到播出混音"), false, QStringLiteral("無法建立測試音源"));
			}
			obs_remove_raw_audio_callback(0, AudioMeter::Callback, &meter);
			if (tone)
				engine.RemoveInput(tone->uid);

			// 介面上的按鈕：用第一軌（桌面音訊）點靜音、監聽、關閉
			Input *desk = nullptr;
			for (const auto &in : engine.Inputs())
				if (in->audioOnly && in->name == "桌面音訊") {
					desk = in.get();
					break;
				}
			QWidget *strip = nullptr; // 桌面音訊那一軌（標題文字所在的元件）
			for (QLabel *lb : window->findChildren<QLabel *>())
				if (lb->text().startsWith(QStringLiteral("桌面音訊")) && lb->parentWidget() &&
				    !lb->parentWidget()->findChildren<QPushButton *>().isEmpty()) {
					strip = lb->parentWidget();
					break;
				}
			auto findBtn = [&](const QString &text) -> QPushButton * {
				if (!strip)
					return nullptr;
				for (QPushButton *b : strip->findChildren<QPushButton *>())
					if (b->text() == text && b->isCheckable())
						return b;
				return nullptr;
			};
			QPushButton *muteBtn = findBtn(QStringLiteral("靜音"));
			QPushButton *monBtn = findBtn(QStringLiteral("監聽"));
			QPushButton *offBtn = findBtn(QStringLiteral("關閉"));
			if (desk && muteBtn && monBtn && offBtn) {
				// 運作燈：直接量按鈕畫面上有沒有亮紅色的像素
				auto redLamp = [](QPushButton *b) {
					const QImage im = b->grab().toImage();
					int red = 0;
					for (int y = 3; y < im.height() - 3; y++)
						for (int x = 3; x < im.width() - 3; x++) {
							const QColor c = im.pixelColor(x, y);
							if (c.red() > 220 && c.green() < 90 && c.blue() < 110)
								red++;
						}
					return red >= 20;
				};
				QStringList lampBad;
				for (QPushButton *b : {muteBtn, monBtn, offBtn}) {
					const bool before = redLamp(b);
					b->click();
					const bool on = redLamp(b);
					b->click();
					if (before || !on || redLamp(b))
						lampBad << b->text();
				}
				rep.Check(QStringLiteral("混音台按鈕運作燈：按下亮紅燈、再按熄滅"), lampBad.isEmpty(),
					  lampBad.join(u'、'));
				muteBtn->click();
				const bool m1 = obs_source_muted(desk->source);
				muteBtn->click();
				rep.Check(QStringLiteral("混音台「靜音」按鈕"), m1 && !obs_source_muted(desk->source));
				monBtn->click();
				const bool mo1 = obs_source_get_monitoring_enabled(desk->source);
				monBtn->click();
				rep.Check(QStringLiteral("混音台「監聽」按鈕"), mo1 && !obs_source_get_monitoring_enabled(desk->source));
				offBtn->click();
				const bool off1 = !obs_source_enabled(desk->source) && !muteBtn->isEnabled();
				offBtn->click();
				rep.Check(QStringLiteral("混音台「關閉」按鈕（關閉時其他按鍵停用）"),
					  off1 && obs_source_enabled(desk->source) && muteBtn->isEnabled());

				// 「效果」視窗：開限制器、設聲音延遲 120 ms（留著給「專案重新開啟」檢查）
				QPushButton *fxBtn = nullptr;
				for (QPushButton *b : strip->findChildren<QPushButton *>())
					if (b->text() == QStringLiteral("效果"))
						fxBtn = b;
				const bool fxLampBefore = fxBtn && redLamp(fxBtn);
				QDialog *fxDlg = nullptr;
				if (fxBtn) {
					fxBtn->click();
					pump(300);
					for (QWidget *tw : QApplication::topLevelWidgets())
						if (tw->objectName() == QLatin1String("audioFxDialog") && tw->isVisible())
							fxDlg = qobject_cast<QDialog *>(tw);
				}
				QGroupBox *limBox = fxDlg ? fxDlg->findChild<QGroupBox *>(QStringLiteral("limiter")) : nullptr;
				QSpinBox *syncBox = fxDlg ? fxDlg->findChild<QSpinBox *>(QStringLiteral("syncOffset")) : nullptr;
				if (limBox && syncBox) {
					limBox->setChecked(true);
					syncBox->setValue(120);
					pump(100);
					rep.Check(QStringLiteral("「效果」視窗：勾選限制器立刻生效"),
						  fx::Enabled(desk->source, fx::Audio::Limiter));
					rep.Check(QStringLiteral("「效果」視窗：聲音延遲立刻生效"), fx::SyncOffsetMs(desk->source) == 120);
					rep.Check(QStringLiteral("有效果時混音台「效果」按鈕亮紅燈"), !fxLampBefore && redLamp(fxBtn));
					muteBtn->click();
					strip->grab().toImage().save(QDir(shotsDir).filePath(QStringLiteral("mixer-lights.png")));
					muteBtn->click();
					fxDlg->close();
					pump(200);
				} else {
					rep.Check(QStringLiteral("「效果」視窗"), false,
						  fxBtn ? QStringLiteral("視窗沒有打開") : QStringLiteral("找不到「效果」按鈕"));
				}
			} else {
				rep.Check(QStringLiteral("混音台按鈕"), false,
					  QStringLiteral("找不到桌面音訊或按鈕（%1）").arg(desk ? QStringLiteral("按鈕") : QStringLiteral("音軌")));
			}
		}

		rep.Section(QStringLiteral("介面"));

		for (const char *kind : {"lower", "clock", "ticker", "logo", "text"}) {
			GraphicSpec g;
			g.kind = kind;
			g.text1 = "王小明";
			g.text2 = "主持人";
			ApplyGraphicDefaults(g);
			auto *dlg = new OverlayDialog(g, QStringLiteral("測試"), window);
			dlg->show();
			pump(300);
			const QImage di = dlg->grab().toImage();
			di.save(QDir(shotsDir).filePath(QStringLiteral("dialog-%1.png").arg(QString::fromUtf8(kind))));
			rep.Check(QStringLiteral("設計視窗：%1").arg(QString::fromUtf8(kind)), !di.isNull());
			dlg->close();
			delete dlg;
		}
		// 剛改完大小、libobs 的更新還在主執行緒排隊時就關閉視窗（macOS 曾經因此當機）
		const QSize before = window->size();
		window->resize(before - QSize(40, 30));
		QThread::msleep(300); // 讓繪圖執行緒先把更新排進去，主執行緒還沒處理
		window->close();
		pump(300);
		rep.Check(QStringLiteral("剛改完視窗大小就關閉：不當機"), !window->isVisible());
		delete window;
	}

	// ------------------------------------------------ 手機攝影機
	// 模擬 Meikou Live Mobile：區網搜尋（UDP）、Tally（TCP）、QR Code
	rep.Section(QStringLiteral("手機攝影機"));
	{
		const int port = NextPhonePort(engine);
		const std::string pass = NewPhonePass();
		obs_data_t *ps = obs_data_create();
		ApplyPhoneSettings(ps, port, pass);
		Input *phone = engine.AddInput("ffmpeg_source", "手機 CAM 1", ps);
		obs_data_release(ps);
		rep.Check(QStringLiteral("新增手機攝影機訊號源（SRT 監聽、AES 加密）"),
			  phone && IsPhoneInput(phone) && PhonePort(phone) == port && pass.size() == 20,
			  QStringLiteral("埠 %1").arg(port));

		{
			// 新的手機攝影機用最小的空號，不會因為刪過而一直往上加
			const std::string next = NextPhoneCamName(engine);
			rep.Check(QStringLiteral("新增手機攝影機用最小的空號"),
				  phone && next != phone->name && next.rfind("手機 CAM ", 0) == 0 &&
					  std::find_if(engine.Inputs().begin(), engine.Inputs().end(),
						       [&](const auto &in) { return in->name == next; }) == engine.Inputs().end(),
				  QString::fromUtf8(next.c_str()));
		}

		PhoneLink link(engine);
		QString linkErr;
		rep.Check(QStringLiteral("啟動區網搜尋與 Tally 服務"), link.Start(linkErr), linkErr);

		if (phone) {
			const QString qrText = link.QrText({phone->uid, phone->name, port, pass});
			const QImage qrImg = RenderQrCode(qrText, 6);
			if (!shotsDir.isEmpty())
				qrImg.save(QDir(shotsDir).filePath(QStringLiteral("phone-qr.png")));
			rep.Check(QStringLiteral("產生 QR Code"),
				  !qrImg.isNull() && qrText.startsWith(QLatin1String("meikoulive://cam?v=1&h=")) &&
					  qrText.contains(QStringLiteral("&k=") + QString::fromUtf8(pass.c_str())),
				  qrText);
		}

		// 區網搜尋
		QUdpSocket probe;
		probe.bind(QHostAddress::AnyIPv4, 0);
		probe.writeDatagram(QByteArrayLiteral("{\"t\":\"discover\",\"v\":1}"), QHostAddress::LocalHost,
				    PhoneLink::kDiscoveryPort);
		QJsonObject studio;
		waitFor([&] {
			while (probe.hasPendingDatagrams())
				studio = QJsonDocument::fromJson(probe.receiveDatagram().data()).object();
			return studio.value(QStringLiteral("t")).toString() == QLatin1String("studio");
		}, 4000);
		bool listed = false;
		for (const auto &v : studio.value(QStringLiteral("cams")).toArray()) {
			const QJsonObject o = v.toObject();
			listed = listed || (phone && o.value(QStringLiteral("id")).toString() == QString::fromUtf8(phone->uid.c_str()) &&
					    o.value(QStringLiteral("port")).toInt() == port &&
					    o.value(QStringLiteral("key")).toString() == QString::fromUtf8(pass.c_str()));
		}
		rep.Check(QStringLiteral("區網搜尋：導播機回覆並列出手機攝影機"),
			  listed && studio.value(QStringLiteral("ctl")).toInt() == PhoneLink::kControlPort,
			  QString::fromUtf8(QJsonDocument(studio).toJson(QJsonDocument::Compact)));

		// Tally
		QTcpSocket tc;
		tc.connectToHost(QHostAddress::LocalHost, PhoneLink::kControlPort);
		const bool tcpOk = waitFor([&] { return tc.state() == QAbstractSocket::ConnectedState; }, 4000);
		rep.Check(QStringLiteral("Tally：手機可以連上導播機"), tcpOk, tc.errorString());
		QByteArray tallyBuf;
		QString tally;
		auto readTally = [&] {
			tallyBuf.append(tc.readAll());
			int nl;
			while ((nl = tallyBuf.indexOf('\n')) >= 0) {
				const QJsonObject m = QJsonDocument::fromJson(tallyBuf.left(nl)).object();
				tallyBuf.remove(0, nl + 1);
				if (m.value(QStringLiteral("t")).toString() == QLatin1String("tally"))
					tally = m.value(QStringLiteral("state")).toString();
			}
		};
		if (tcpOk && phone) {
			// 密碼錯誤要被拒絕
			{
				QTcpSocket bad;
				bad.connectToHost(QHostAddress::LocalHost, PhoneLink::kControlPort);
				QByteArray badBuf;
				if (waitFor([&] { return bad.state() == QAbstractSocket::ConnectedState; }, 3000)) {
					QJsonObject h;
					h["t"] = QStringLiteral("hello");
					h["id"] = QString::fromUtf8(phone->uid.c_str());
					h["key"] = QStringLiteral("wrong-password");
					bad.write(QJsonDocument(h).toJson(QJsonDocument::Compact) + "\n");
					waitFor([&] { badBuf.append(bad.readAll()); return badBuf.contains("\n"); }, 3000);
				}
				const QJsonObject m = QJsonDocument::fromJson(badBuf.left(badBuf.indexOf('\n'))).object();
				rep.Check(QStringLiteral("Tally：密碼錯誤的手機會被拒絕"),
					  m.value(QStringLiteral("t")).toString() == QLatin1String("error") && link.ConnectedCount() == 0,
					  QString::fromUtf8(badBuf.trimmed()));
				bad.abort();
			}
			// 掃 QR Code 的手機要選鏡頭代號：用密碼查詢全部手機攝影機
			{
				auto askList = [&](const QString &key) {
					QTcpSocket ls;
					ls.connectToHost(QHostAddress::LocalHost, PhoneLink::kControlPort);
					QByteArray lsBuf;
					if (waitFor([&] { return ls.state() == QAbstractSocket::ConnectedState; }, 3000)) {
						QJsonObject q;
						q["t"] = QStringLiteral("list");
						q["v"] = 1;
						q["id"] = QString::fromUtf8(phone->uid.c_str());
						q["key"] = key;
						ls.write(QJsonDocument(q).toJson(QJsonDocument::Compact) + "\n");
						waitFor([&] { lsBuf.append(ls.readAll()); return lsBuf.contains("\n"); }, 3000);
					}
					ls.abort();
					return QJsonDocument::fromJson(lsBuf.left(lsBuf.indexOf('\n'))).object();
				};
				const QJsonObject ok = askList(QString::fromUtf8(pass.c_str()));
				bool found = false;
				for (const auto &v : ok.value(QStringLiteral("cams")).toArray()) {
					const QJsonObject o = v.toObject();
					found = found || (o.value(QStringLiteral("id")).toString() == QString::fromUtf8(phone->uid.c_str()) &&
							  o.value(QStringLiteral("port")).toInt() == port && !o.value(QStringLiteral("busy")).toBool());
				}
				rep.Check(QStringLiteral("選鏡頭代號：有密碼的手機可以查到全部手機攝影機"),
					  ok.value(QStringLiteral("t")).toString() == QLatin1String("studio") && found,
					  QString::fromUtf8(QJsonDocument(ok).toJson(QJsonDocument::Compact)).left(300));
				const QJsonObject no = askList(QStringLiteral("wrong-password"));
				rep.Check(QStringLiteral("選鏡頭代號：密碼錯誤查不到"),
					  no.value(QStringLiteral("t")).toString() == QLatin1String("error") &&
						  !no.contains(QStringLiteral("cams")) && link.ConnectedCount() == 0,
					  QString::fromUtf8(QJsonDocument(no).toJson(QJsonDocument::Compact)));
			}
			QJsonObject hello;
			hello["t"] = QStringLiteral("hello");
			hello["v"] = 1;
			hello["id"] = QString::fromUtf8(phone->uid.c_str());
			hello["key"] = QString::fromUtf8(pass.c_str());
			hello["name"] = QStringLiteral("CAM 1");
			hello["device"] = QStringLiteral("自我巡檢");
			tc.write(QJsonDocument(hello).toJson(QJsonDocument::Compact) + "\n");
			rep.Check(QStringLiteral("Tally：連上後收到目前狀態（待命）"),
				  waitFor([&] { readTally(); return tally == QLatin1String("off"); }, 3000), tally);
			rep.Check(QStringLiteral("導播機顯示手機已連線"),
				  link.ConnectedCount() == 1 && !link.DeviceFor(phone->uid).isEmpty());

			engine.SetPreview(phone);
			rep.Check(QStringLiteral("Tally：放到預覽 → 綠框（pvw）"),
				  waitFor([&] { readTally(); return tally == QLatin1String("pvw"); }, 3000), tally);
			{
				// 「手機攝影機」視窗：手機已連線、在預覽中
				PhoneDialog dlg(engine, link, nullptr, phone->uid);
				dlg.show();
				pump(600);
				const QImage di = dlg.grab().toImage();
				if (!shotsDir.isEmpty())
					di.save(QDir(shotsDir).filePath(QStringLiteral("phone-dialog.png")));
				rep.Check(QStringLiteral("手機攝影機視窗（QR Code、連線狀態）"), !di.isNull() && di.width() >= 700,
					  QStringLiteral("%1×%2").arg(di.width()).arg(di.height()));
				dlg.close();
			}
			engine.Cut();
			rep.Check(QStringLiteral("Tally：送出到播出 → 紅框（pgm）"),
				  waitFor([&] { readTally(); return tally == QLatin1String("pgm"); }, 3000), tally);
			engine.Cut();
			rep.Check(QStringLiteral("Tally：換掉之後紅框熄滅"),
				  waitFor([&] { readTally(); return tally != QLatin1String("pgm") && !tally.isEmpty(); }, 3000), tally);

			Input *ts = engine.CreateScene("手機測試場景");
			if (ts) {
				engine.AddSourceToScene(ts, phone);
				engine.SetPreview(ts);
				engine.Cut();
				rep.Check(QStringLiteral("Tally：場景裡有手機畫面也算播出"),
					  waitFor([&] { readTally(); return tally == QLatin1String("pgm"); }, 3000), tally);
				engine.SetPreview(nullptr);
				if (engine.WillWithdraw())
					engine.Cut();
				pump(200);
				engine.RemoveInput(ts->uid);
			}
		}
		tc.abort();

		// 外網連線：CI 主機沒有家用路由器，要能在時限內回報「找不到路由器」而不是卡住
		{
			RemoteAccess *ra = link.Remote();
			ra->searchTimeoutMs = 2500;
			ra->SetEnabled(true, {{PhoneLink::kControlPort, true}, {port, false}});
			const bool settled = waitFor([&] { return ra->GetState() != RemoteAccess::State::Searching; }, 8000);
			rep.Check(QStringLiteral("外網連線：自動開埠（UPnP）在時限內有結果"), settled, ra->StatusText());
			rep.Check(QStringLiteral("外網連線：QR Code 依網路狀態帶入位址"), !link.QrHosts().isEmpty(),
				  link.QrHosts().join(u','));
			ra->SetEnabled(false, {});
		}

		// 內建 Tailscale：連線元件要隨程式安裝、能執行，而且能連到 Tailscale 拿到登入網址
		{
			QProcess ver;
			ver.start(Tailnet::HelperPath(), {QStringLiteral("-version")});
			const bool ran = ver.waitForFinished(15000) && ver.exitStatus() == QProcess::NormalExit &&
					 ver.exitCode() == 0;
			const QString out = QString::fromUtf8(ver.readAllStandardOutput()).trimmed();
			rep.Check(QStringLiteral("內建 Tailscale：連線元件已安裝、可以執行"),
				  ran && out.startsWith(QLatin1String("meikou-tailnet")),
				  out.isEmpty() ? Tailnet::HelperPath() : out);

			Tailnet *tn = link.Tail();
			link.RefreshRemotePorts();
			tn->SetEnabled(true);
			const bool reached = waitFor(
				[&] {
					return tn->GetState() == Tailnet::State::Running ||
					       (tn->GetState() == Tailnet::State::NeedsLogin && !tn->AuthUrl().isEmpty());
				},
				45000);
			// 這一項要連到 Tailscale 官方伺服器；對方暫時連不上時只警告，不擋發布
			rep.Check(QStringLiteral("內建 Tailscale：連上 Tailscale 並取得登入網址"), reached,
				  reached && !tn->AuthUrl().isEmpty() ? QUrl(tn->AuthUrl()).host() : tn->StatusText(), true);
			tn->SetEnabled(false);
			rep.Check(QStringLiteral("內建 Tailscale：關閉後連線元件會結束"),
				  tn->GetState() == Tailnet::State::Off, tn->StatusText());
			QSettings().remove(QStringLiteral("tailnet"));
		}
		link.Stop();
		if (phone) {
			if (engine.Preview() == phone)
				engine.SetPreview(nullptr);
			engine.RemoveInput(phone->uid);
		}
		pump(200);
	}

	// ------------------------------------------------ 斷線備用影片
	rep.Section(QStringLiteral("斷線備用影片"));
	{
		// 判斷規則（用假的時間）
		SignalWatch w;
		w.Update(0, false, -1);
		const bool neverSeen = !w.EverSeen() && w.LostFor(60000) == 0;
		w.Update(1000, true, 1000);
		w.Update(4000, true, 4000);
		const bool stable = w.Stable(4000);
		w.Update(9000, false, 4100); // SRT 過了約 5 秒才回報斷線，起點要算最後收到資料的時間
		const bool fromLastData = w.LostFor(19100) == 15000;
		w.Update(10000, true, 10000);
		w.Update(11000, false, 10900); // 只回來 1 秒又斷：不重新計時
		const bool blip = w.LostFor(19100) == 15000;
		w.Update(20000, true, 20000);
		w.Update(22500, true, 22500);
		rep.Check(QStringLiteral("斷線計時：沒連過不算、從最後收到資料算起、短暫恢復不重算、穩定後歸零"),
			  neverSeen && stable && fromLastData && blip && w.LostFor(22500) == 0);

		// 實際走一次：播出畫面用 SRT 送回自己的手機攝影機 → 斷線 → 備用影片 → 連回 → 切回直播
		const QString clip = QDir(configDir).filePath(QStringLiteral("selftest-obs_x264.mkv"));
		const int port = NextPhonePort(engine);
		const std::string pass = NewPhonePass();
		obs_data_t *ps = obs_data_create();
		ApplyPhoneSettings(ps, port, pass);
		Input *cam = engine.AddInput("ffmpeg_source", "手機 CAM 備用測試", ps);
		obs_data_release(ps);
		pump(1000);

		BackupCover cover(engine, configDir);
		BackupSettings bs;
		bs.enabled = true;
		bs.file = clip;
		bs.seconds = 8;
		cover.SetSettings(bs);

		Target st;
		st.name = "模擬手機";
		st.server = "srt://127.0.0.1:" + std::to_string(port) +
			    "?mode=caller&latency=200000&passphrase=" + pass + "&pbkeylen=16";
		engine.Targets().clear();
		engine.Targets().push_back(st);
		EncodeConfig cfg;
		cfg.encoderId = "obs_x264";
		cfg.videoKbps = 2000;
		// 模擬的手機和真的手機一樣用低延遲編碼，編好一格就送出。一般設定要先累積二十格左右才送第一個封包；
		// Mac 測試機沒有顯示卡，備用影片播放時每秒只畫得出約 2 格，曾經將近 60 秒才送出第一個封包。
		// 這一段同時改成 10 fps（結束時改回 30），把處理器留給編碼和解碼；要檢查的規則和時限都沒有放寬。
		cfg.lowLatency = true;
		std::string fpsErr;
		// 推流剛停時編碼器可能還在收尾，這時不能換幀率，所以重試
		auto setFps = [&](int fps) { return waitFor([&] { return engine.ResetVideo(fps, 1, fpsErr); }, 10000); };
		const bool slowFps = setFps(10);
		rep.Check(QStringLiteral("切換成 10 fps 測試"), slowFps, slowFps ? QString() : QString::fromStdString(fpsErr));
		std::string e;
		auto camPicture = [&] { return cam && obs_source_get_base_width(cam->source) > 0; };
		const bool up = engine.StartStreaming(cfg, e) && waitFor(camPicture, 20000);
		rep.Check(QStringLiteral("模擬手機連上手機攝影機"), up, QString::fromStdString(e));

		if (up) {
			engine.SetPreview(cam);
			engine.Cut();
			pump(3000);
			rep.Check(QStringLiteral("手機正常時不播備用影片"), !cover.Showing() && engine.Program() == cam);

			QElapsedTimer lost;
			lost.start();
			engine.StopStreaming();
			waitFor([&] { return !camPicture(); }, 15000);
			pump(1000);
			const bool early = cover.Showing();
			const bool shown = waitFor([&] { return cover.Showing(); }, 20000);
			const qint64 took = lost.elapsed();
			rep.Check(QStringLiteral("斷線到設定的秒數才播備用影片，播出仍記為手機"),
				  !early && shown && took >= 6500 && took <= 14000 && engine.Program() == cam,
				  QStringLiteral("設定 8 秒，實際 %1 秒").arg(took / 1000.0, 0, 'f', 1));

			waitFor([&] { return !engine.Streaming(); }, 20000);
			// 先等模擬的手機連回來，再檢查畫面回來後 10 秒內自動切回（要檢查的規則是這 10 秒，沒有放寬）。
			// 模擬的手機和程式擠在同一台測試機：Mac 測試機沒有顯示卡，備用影片播放時每秒只畫得出 1.5 到 2 格，
			// 第一個封包就要 26 秒，畫面回來要 39 到 60 秒（曾經在 60.01 秒才回來），所以最多等 180 秒。
			QElapsedTimer backTimer;
			backTimer.start();
			const bool again = engine.StartStreaming(cfg, e) && waitFor(camPicture, 180000);
			const double pictureSec = backTimer.restart() / 1000.0;
			const bool back = again && waitFor([&] { return !cover.Showing(); }, 10000);
			rep.Check(QStringLiteral("手機連回來後自動切回直播"), back && engine.Program() == cam,
				  e.empty() ? QStringLiteral("%1 秒後%2，再過 %3 秒%4")
						      .arg(pictureSec, 0, 'f', 1)
						      .arg(again ? QStringLiteral("收到畫面") : QStringLiteral("仍沒有畫面"))
						      .arg(backTimer.elapsed() / 1000.0, 0, 'f', 1)
						      .arg(back ? QStringLiteral("切回") : QStringLiteral("沒有切回"))
					    : QString::fromStdString(e));

			// 備用影片播出中，導播自己切走：以導播為準，而且不會再蓋上去
			engine.StopStreaming();
			const bool shown2 = waitFor([&] { return cover.Showing(); }, 25000);
			engine.SetPreview(nullptr);
			engine.Cut();
			pump(1500);
			rep.Check(QStringLiteral("備用影片播出中，導播可以自己切走"), shown2 && !cover.Showing() && !engine.Program());
		}
		if (engine.Streaming())
			engine.StopStreaming();
		waitFor([&] { return !engine.Streaming(); }, 20000);
		engine.Targets().clear();
		const bool normalFps = setFps(30);
		rep.Check(QStringLiteral("改回 30 fps"), normalFps, normalFps ? QString() : QString::fromStdString(fpsErr));
		bs.enabled = false;
		cover.SetSettings(bs);

		BackupDialog dlg(bs);
		dlg.show();
		pump(300);
		if (!shotsDir.isEmpty())
			dlg.grab().save(QDir(shotsDir).filePath(QStringLiteral("backup-dialog.png")));
		const BackupSettings r = dlg.Result();
		rep.Check(QStringLiteral("斷線備用影片設定視窗"), r.file == clip && r.seconds == 8 && !r.enabled);
		dlg.close();

		if (cam) {
			if (engine.Preview() == cam)
				engine.SetPreview(nullptr);
			engine.RemoveInput(cam->uid);
		}
		pump(300);
	}

	// ------------------------------------------------ 結束
	// ------------------------------------------------ 專案重新開啟
	// 模擬「關閉後再開啟」：存檔 → 清空所有訊號源與疊加 → 讀回 → 內容要完全一樣
	rep.Section(QStringLiteral("專案重新開啟"));
	{
		if (!engine.Scenes().empty())
			engine.MoveScene(engine.Scenes().back()->uid, 0);
		const std::string saved = engine.SaveProjectJson();
		const QString before = NormalizedProject(saved);
		// 場景的順序（編號與 F1–F12）也要記住：先把最後一個場景搬到最前面再存檔，才看得出來
		auto sceneOrder = [&engine] {
			QStringList names;
			for (Input *sc : engine.Scenes())
				names << QString::fromStdString(sc->uid);
			return names;
		};
		const QStringList orderBefore = sceneOrder();
		const int scenesBefore = (int)engine.Scenes().size();
		const int overlaysBefore = (int)engine.Overlays().size();
		std::vector<std::string> ovUids, inUids;
		for (const auto &ov : engine.Overlays())
			ovUids.push_back(ov->uid);
		for (const auto &in : engine.Inputs())
			if (in->isScene)
				inUids.insert(inUids.begin(), in->uid); // 先移除場景
			else
				inUids.push_back(in->uid);
		for (const auto &u : ovUids)
			engine.RemoveOverlay(u);
		for (const auto &u : inUids)
			engine.RemoveInput(u);
		pump(300);
		rep.Check(QStringLiteral("按鍵顏色有存進專案"), QString::fromStdString(saved).contains(QStringLiteral("\"button_color\":\"#2563a8\"")) ||
									 QString::fromStdString(saved).contains(QStringLiteral("\"button_color\": \"#2563a8\"")));
		rep.Check(QStringLiteral("清空專案"), engine.Inputs().empty() && engine.Overlays().empty());
		engine.LoadProjectJson(saved);
		pump(800);
		const QString after = NormalizedProject(engine.SaveProjectJson());
		rep.Check(QStringLiteral("讀回後場景的順序一樣"), sceneOrder() == orderBefore && orderBefore.size() > 1,
			  QStringLiteral("%1 個場景").arg(orderBefore.size()));
		Input *deskAfter = nullptr;
		for (const auto &in : engine.Inputs())
			if (in->audioOnly && in->name == "桌面音訊")
				deskAfter = in.get();
		rep.Check(QStringLiteral("讀回後聲音效果與聲音延遲都還在"),
			  deskAfter && fx::Enabled(deskAfter->source, fx::Audio::Limiter) &&
				  fx::SyncOffsetMs(deskAfter->source) == 120);
		rep.Check(QStringLiteral("讀回後場景、圖層位置、疊加、混音設定都一樣"), before == after && !before.isEmpty(),
			  QStringLiteral("%1 個場景、%2 個疊加；%3").arg(scenesBefore).arg(overlaysBefore)
				  .arg(before == after ? QStringLiteral("內容相同") : QStringLiteral("內容不同（%1 → %2 字）").arg(before.size()).arg(after.size())));
		if (before != after) {
			const QByteArray b = before.toUtf8(), a = after.toUtf8();
			int i = 0;
			while (i < b.size() && i < a.size() && b[i] == a[i])
				i++;
			blog(LOG_WARNING, "[selftest] project diff at %d:\n before: %s\n after:  %s", i,
			     b.mid(std::max(0, i - 120), 300).constData(), a.mid(std::max(0, i - 120), 300).constData());
		}
	}

	rep.Section(QStringLiteral("結束"));
	engine.Shutdown();
	rep.Check(QStringLiteral("正常關閉"), true);

	QJsonObject root;
	root["app_version"] = QString::fromUtf8(MEIKOU_VERSION);
	root["store"] = IsStoreEdition(); // true＝從 MSIX 套件啟動（Microsoft Store 版）
	root["platform"] = QSysInfo::prettyProductName() + QStringLiteral(" ") + QSysInfo::currentCpuArchitecture();
	root["seconds"] = clock.elapsed() / 1000.0;
	root["passed"] = rep.passed;
	root["failed"] = rep.failed;
	root["warnings"] = rep.warnings;
	root["checks"] = rep.checks;
	root["log"] = QString::fromUtf8(CurrentLogPath().c_str());
	QFile f(reportPath);
	if (f.open(QIODevice::WriteOnly))
		f.write(QJsonDocument(root).toJson());
	return rep.failed;
}

} // namespace meikou
