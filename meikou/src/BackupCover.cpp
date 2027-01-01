#include "BackupCover.hpp"
#include "DialogFit.hpp"
#include "Engine.hpp"
#include "PhoneLink.hpp"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <util/platform.h>

#include <algorithm>

namespace meikou {

namespace {

constexpr int kTickMs = 500;
constexpr int kPrepareLeadSec = 5;       // 提早幾秒開啟影片，時間到才不會先黑一下
constexpr int64_t kReleaseDelayMs = 5000; // 切回直播、轉場結束後才釋放影片

int64_t NowMs()
{
	return (int64_t)(os_gettime_ns() / 1000000ULL);
}

std::string S(const QString &s)
{
	return s.toUtf8().toStdString();
}

// 「訊號中斷」圖卡
QString DrawCard(const QString &dir)
{
	const QString path = QDir(dir).filePath(QStringLiteral("backup-card.png"));
	QImage img(1920, 1080, QImage::Format_RGB32);
	img.fill(QColor(18, 21, 28));
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing);
	QFont f = p.font();
	f.setPixelSize(96);
	f.setBold(true);
	p.setFont(f);
	p.setPen(Qt::white);
	p.drawText(QRect(0, 400, 1920, 150), Qt::AlignCenter, QStringLiteral("訊號中斷"));
	f.setPixelSize(48);
	f.setBold(false);
	p.setFont(f);
	p.setPen(QColor(163, 169, 179));
	p.drawText(QRect(0, 560, 1920, 100), Qt::AlignCenter, QStringLiteral("正在重新連線，請稍候"));
	p.end();
	QDir().mkpath(dir);
	return img.save(path) ? path : QString();
}

// 自己會一直有畫面、不算「直播訊號」的來源：只剩這些時，手機斷線就該播備用影片
bool IsStillSource(const Input *in)
{
	const std::string &t = in->typeId;
	if (t.rfind("image_source", 0) == 0 || t.rfind("color_source", 0) == 0 || t.rfind("text_", 0) == 0 ||
	    t.rfind("slideshow", 0) == 0)
		return true;
	if (t != "ffmpeg_source")
		return false;
	obs_data_t *s = obs_source_get_settings(in->source);
	const bool local = obs_data_get_bool(s, "is_local_file");
	obs_data_release(s);
	return local;
}

} // namespace

// ---------------------------------------------------------------- 設定

BackupSettings BackupSettings::Load()
{
	QSettings st;
	BackupSettings b;
	b.enabled = st.value("backup/enabled", false).toBool();
	b.file = st.value("backup/file").toString();
	b.seconds = std::clamp(st.value("backup/seconds", 15).toInt(), 5, 300);
	b.volume = std::clamp(st.value("backup/volume", 100).toInt(), 0, 100);
	return b;
}

void BackupSettings::Save() const
{
	QSettings st;
	st.setValue("backup/enabled", enabled);
	st.setValue("backup/file", file);
	st.setValue("backup/seconds", seconds);
	st.setValue("backup/volume", volume);
}

// ---------------------------------------------------------------- 訊號狀態

void SignalWatch::Update(int64_t nowMs, bool hasPicture, int64_t lastDataMs)
{
	if (hasPicture) {
		if (!good_)
			goodSince_ = nowMs;
		good_ = true;
		seen_ = true;
		if (Stable(nowMs))
			lostAt_ = -1;
		return;
	}
	// 連回來不到 2 秒又斷：沿用原本的斷線起點，不要重新等一次
	if (good_ && lostAt_ < 0)
		lostAt_ = lastDataMs >= goodSince_ ? std::min(lastDataMs, nowMs) : nowMs;
	good_ = false;
}

// ---------------------------------------------------------------- 自動切換

BackupCover::BackupCover(Engine &engine, const QString &cardDir, QObject *parent)
	: QObject(parent), engine_(engine), cardDir_(cardDir)
{
	timer_ = new QTimer(this);
	timer_->setInterval(kTickMs);
	connect(timer_, &QTimer::timeout, this, &BackupCover::Tick);
}

BackupCover::~BackupCover()
{
	engine_.ReleaseBackup();
	for (auto &c : cams_)
		DropCam(*c);
}

bool BackupCover::Showing() const
{
	return engine_.BackupShowing();
}

void BackupCover::SetSettings(const BackupSettings &s)
{
	settings_ = s;
	engine_.ReleaseBackup(); // 正在播就先回到直播，下一次檢查會用新的設定重新開始
	if (settings_.enabled) {
		if (card_.isEmpty())
			card_ = DrawCard(cardDir_);
		timer_->start();
	} else {
		timer_->stop();
		for (auto &c : cams_)
			DropCam(*c);
		cams_.clear();
	}
	if (wasShowing_) {
		wasShowing_ = false;
		emit Changed();
	}
}

void BackupCover::OnAudio(void *param, obs_source_t *, const struct audio_data *, bool)
{
	static_cast<Cam *>(param)->lastAudioMs.store(NowMs(), std::memory_order_relaxed);
}

void BackupCover::DropCam(Cam &cam)
{
	if (!cam.source)
		return;
	obs_source_remove_audio_capture_callback(cam.source, OnAudio, &cam);
	obs_source_release(cam.source);
	cam.source = nullptr;
}

BackupCover::Cam *BackupCover::FindCam(const std::string &uid)
{
	for (auto &c : cams_)
		if (c->uid == uid)
			return c.get();
	return nullptr;
}

void BackupCover::SyncCams()
{
	for (auto it = cams_.begin(); it != cams_.end();) {
		Input *in = engine_.FindInput((*it)->uid);
		if (in && in->source == (*it)->source) {
			++it;
			continue;
		}
		DropCam(**it);
		it = cams_.erase(it);
	}
	for (const auto &in : engine_.Inputs()) {
		if (!IsPhoneInput(in.get()) || FindCam(in->uid))
			continue;
		auto c = std::make_unique<Cam>();
		c->uid = in->uid;
		c->source = obs_source_get_ref(in->source);
		if (!c->source)
			continue;
		obs_source_add_audio_capture_callback(c->source, OnAudio, c.get());
		cams_.push_back(std::move(c));
	}
}

void BackupCover::Tick()
{
	SyncCams();
	const int64_t now = NowMs();
	for (auto &c : cams_)
		c->watch.Update(now, obs_source_get_base_width(c->source) > 0,
				c->lastAudioMs.load(std::memory_order_relaxed));

	// 播出畫面裡的手機：全部都斷線，而且沒有其他直播訊號（攝影機、擷取卡、NDI…）才需要備用影片
	bool otherLive = false, stable = false;
	int64_t lostFor = -1;
	for (Input *in : engine_.OnAirInputs()) {
		if (Cam *c = FindCam(in->uid)) {
			if (!c->watch.EverSeen())
				continue;
			if (c->watch.Stable(now))
				stable = true;
			const int64_t ms = c->watch.LostFor(now);
			if (ms > 0)
				lostFor = lostFor < 0 ? ms : std::min(lostFor, ms);
		} else if (!IsStillSource(in)) {
			otherLive = true;
		}
	}
	const bool lost = lostFor >= 0 && !stable && !otherLive;
	const int64_t limit = (int64_t)settings_.seconds * 1000;

	if (engine_.BackupShowing()) {
		if (!lost) {
			engine_.HideBackup();
			hiddenAtMs_ = now;
			blog(LOG_INFO, "[backup] signal is back, returning to live");
		} else {
			engine_.TickBackup();
		}
	} else if (lost && lostFor >= limit - kPrepareLeadSec * 1000) {
		if (!engine_.BackupReady())
			engine_.PrepareBackup(S(settings_.file), S(card_), (float)settings_.volume / 100.0f);
		if (lostFor >= limit && engine_.ShowBackup())
			blog(LOG_INFO, "[backup] phone signal lost for %.1f s, playing backup media", (double)lostFor / 1000.0);
	} else if (!lost && engine_.BackupReady() && now - hiddenAtMs_ > kReleaseDelayMs) {
		engine_.ReleaseBackup();
	}

	const bool showing = engine_.BackupShowing();
	if (showing != wasShowing_) {
		if (!showing)
			hiddenAtMs_ = now;
		wasShowing_ = showing;
		emit Changed();
	}
}

// ---------------------------------------------------------------- 設定視窗

BackupDialog::BackupDialog(const BackupSettings &current, QWidget *parent) : QDialog(parent)
{
	setWindowTitle(QStringLiteral("斷線備用影片"));
	setMinimumWidth(560);
	new DialogFit(this);
	auto *root = new QVBoxLayout(this);
	root->setSpacing(12);

	enabled_ = new QCheckBox(QStringLiteral("手機攝影機斷線時，自動播放備用影片或音樂"));
	enabled_->setChecked(current.enabled);
	root->addWidget(enabled_);

	auto *form = new QFormLayout;
	auto *row = new QHBoxLayout;
	file_ = new QLineEdit(current.file);
	file_->setReadOnly(true);
	file_->setPlaceholderText(QStringLiteral("還沒選擇（會顯示「訊號中斷」圖卡）"));
	auto *pick = new QPushButton(QStringLiteral("選擇…"));
	auto *clear = new QPushButton(QStringLiteral("清除"));
	row->addWidget(file_, 1);
	row->addWidget(pick);
	row->addWidget(clear);
	form->addRow(QStringLiteral("影片或音樂"), row);
	seconds_ = new QSpinBox;
	seconds_->setRange(5, 300);
	seconds_->setSuffix(QStringLiteral(" 秒"));
	seconds_->setValue(current.seconds);
	form->addRow(QStringLiteral("斷線多久後播放"), seconds_);
	volume_ = new QSpinBox;
	volume_->setRange(0, 100);
	volume_->setSuffix(QStringLiteral(" %"));
	volume_->setValue(current.volume);
	form->addRow(QStringLiteral("音量"), volume_);
	root->addLayout(form);

	auto *help = new QLabel(QStringLiteral(
		"會從頭循環播放。手機連回來、畫面穩定 2 秒後自動切回直播。\n"
		"只在播出中的手機斷線，而且畫面裡沒有其他直播訊號（攝影機、擷取卡、NDI、另一支手機）時才會播放。\n"
		"這台電腦自己的網路斷線時，備用影片也送不出去。"));
	help->setObjectName(QStringLiteral("hint"));
	help->setWordWrap(true);
	root->addWidget(help);
	note_ = new QLabel;
	note_->setWordWrap(true);
	note_->setStyleSheet(QStringLiteral("color:#F2A33A"));
	root->addWidget(note_);

	auto *buttons = new QDialogButtonBox;
	buttons->addButton(QStringLiteral("儲存"), QDialogButtonBox::AcceptRole);
	buttons->addButton(QStringLiteral("取消"), QDialogButtonBox::RejectRole);
	root->addWidget(buttons);
	connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
	connect(pick, &QPushButton::clicked, this, [this] {
		const QString f = QFileDialog::getOpenFileName(
			this, QStringLiteral("選擇備用影片或音樂"), file_->text(),
			QStringLiteral("影音檔 (*.mp4 *.mov *.mkv *.avi *.webm *.ts *.flv *.mp3 *.wav *.aac *.m4a *.flac);;所有檔案 (*.*)"));
		if (f.isEmpty())
			return;
		file_->setText(f);
		enabled_->setChecked(true);
		Refresh();
	});
	connect(clear, &QPushButton::clicked, this, [this] {
		file_->clear();
		Refresh();
	});
	Refresh();
}

void BackupDialog::Refresh()
{
	const bool missing = !file_->text().isEmpty() && !QFileInfo::exists(file_->text());
	note_->setText(missing ? QStringLiteral("找不到這個檔案，斷線時會改顯示「訊號中斷」圖卡。") : QString());
	note_->setVisible(missing);
}

BackupSettings BackupDialog::Result() const
{
	BackupSettings b;
	b.enabled = enabled_->isChecked();
	b.file = file_->text();
	b.seconds = seconds_->value();
	b.volume = volume_->value();
	return b;
}

} // namespace meikou
