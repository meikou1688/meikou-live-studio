#include "AudioMixer.hpp"

#include "AudioEffects.hpp"
#include "Engine.hpp"
#include "MixButton.hpp"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QSpinBox>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace meikou {

namespace {

constexpr float kMinDb = -60.0f;

QString Q(const std::string &s)
{
	return QString::fromUtf8(s.c_str());
}

float Norm(float db)
{
	if (!std::isfinite(db))
		return 0.0f;
	return std::clamp((db - kMinDb) / -kMinDb, 0.0f, 1.0f);
}

} // namespace

AudioEffectsDialog::AudioEffectsDialog(obs_source_t *source, const QString &name, QWidget *parent)
	: QDialog(parent),
	  source_(obs_source_get_ref(source))
{
	setObjectName(QStringLiteral("audioFxDialog"));
	setWindowTitle(QStringLiteral("聲音效果：%1").arg(name));
	setAttribute(Qt::WA_DeleteOnClose);
	auto *v = new QVBoxLayout(this);
	auto *hint = new QLabel(QStringLiteral("勾選要使用的效果，改了馬上生效，也會存進專案。麥克風建議按「套用人聲建議設定」。"));
	hint->setWordWrap(true);
	v->addWidget(hint);

	auto dbBox = [](double min, double max, double val) {
		auto *b = new QDoubleSpinBox;
		b->setRange(min, max);
		b->setDecimals(1);
		b->setSingleStep(1.0);
		b->setSuffix(QStringLiteral(" dB"));
		b->setValue(val);
		return b;
	};
	auto group = [&](fx::Audio kind, const QString &tip) {
		auto *g = new QGroupBox(QString::fromUtf8(fx::Info(kind).label));
		g->setCheckable(true);
		g->setChecked(fx::Enabled(source_, kind));
		g->setToolTip(tip);
		g->setObjectName(QString::fromLatin1(fx::Info(kind).key));
		boxes_[(int)kind] = g;
		v->addWidget(g);
		return new QFormLayout(g);
	};
	auto num = [&](fx::Audio kind, const char *key) {
		obs_data_t *st = fx::Settings(source_, kind);
		const double d = obs_data_get_double(st, key);
		obs_data_release(st);
		return d;
	};

	// 降噪
	{
		QFormLayout *f = group(fx::Audio::Denoise, QStringLiteral("去掉冷氣、風扇、電流聲這類持續的背景噪音"));
		denoiseMethod_ = new QComboBox;
		denoiseMethod_->addItem(QStringLiteral("RNNoise（效果好，建議）"), QStringLiteral("rnnoise"));
		denoiseMethod_->setMinimumWidth(210); // 最長的選項要放得下
		denoiseMethod_->addItem(QStringLiteral("Speex（比較省電腦資源）"), QStringLiteral("speex"));
		obs_data_t *st = fx::Settings(source_, fx::Audio::Denoise);
		const int idx = denoiseMethod_->findData(QString::fromUtf8(obs_data_get_string(st, "method")));
		denoiseMethod_->setCurrentIndex(idx < 0 ? 0 : idx);
		denoiseLevel_ = new QSpinBox;
		denoiseLevel_->setRange(-60, 0);
		denoiseLevel_->setSuffix(QStringLiteral(" dB"));
		denoiseLevel_->setValue((int)obs_data_get_int(st, "suppress_level"));
		obs_data_release(st);
		f->addRow(QStringLiteral("方式"), denoiseMethod_);
		f->addRow(QStringLiteral("壓低（Speex）"), denoiseLevel_);
	}
	// 噪音門
	{
		QFormLayout *f = group(fx::Audio::Gate, QStringLiteral("沒說話時自動關掉麥克風，說話時再打開"));
		gateClose_ = dbBox(-96, 0, num(fx::Audio::Gate, "close_threshold"));
		gateOpen_ = dbBox(-96, 0, num(fx::Audio::Gate, "open_threshold"));
		f->addRow(QStringLiteral("低於這個音量就關"), gateClose_);
		f->addRow(QStringLiteral("高於這個音量才開"), gateOpen_);
	}
	// 增益
	{
		QFormLayout *f = group(fx::Audio::Gain, QStringLiteral("整體放大或縮小音量（推桿拉到最大還太小聲時使用）"));
		gain_ = dbBox(-30, 30, num(fx::Audio::Gain, "db"));
		f->addRow(QStringLiteral("音量"), gain_);
	}
	// 壓縮器
	{
		QFormLayout *f = group(fx::Audio::Compressor, QStringLiteral("把忽大忽小的聲音拉平，大聲的部分壓下來"));
		compRatio_ = new QDoubleSpinBox;
		compRatio_->setRange(1, 32);
		compRatio_->setDecimals(1);
		compRatio_->setPrefix(QStringLiteral("1 : "));
		compRatio_->setValue(num(fx::Audio::Compressor, "ratio"));
		compThreshold_ = dbBox(-60, 0, num(fx::Audio::Compressor, "threshold"));
		compGain_ = dbBox(-32, 32, num(fx::Audio::Compressor, "output_gain"));
		f->addRow(QStringLiteral("壓縮比"), compRatio_);
		f->addRow(QStringLiteral("超過這個音量才壓"), compThreshold_);
		f->addRow(QStringLiteral("壓完再補音量"), compGain_);
	}
	// 限制器
	{
		QFormLayout *f = group(fx::Audio::Limiter, QStringLiteral("音量上限：再大聲也不會超過，避免爆音、破音"));
		limitThreshold_ = dbBox(-30, 0, num(fx::Audio::Limiter, "threshold"));
		f->addRow(QStringLiteral("最大音量"), limitThreshold_);
	}
	// 聲音延遲
	{
		auto *g = new QGroupBox(QStringLiteral("聲音延遲（對嘴型）"));
		g->setToolTip(QStringLiteral("攝影機畫面比聲音慢時，把聲音往後延；聲音比畫面慢時用負數"));
		auto *f = new QFormLayout(g);
		sync_ = new QSpinBox;
		sync_->setObjectName(QStringLiteral("syncOffset"));
		sync_->setRange(-950, 20000);
		sync_->setSingleStep(10);
		sync_->setSuffix(QStringLiteral(" ms"));
		sync_->setValue(fx::SyncOffsetMs(source_));
		f->addRow(QStringLiteral("延後"), sync_);
		v->addWidget(g);
		connect(sync_, &QSpinBox::valueChanged, this, [this](int ms) {
			fx::SetSyncOffsetMs(source_, ms);
			emit Changed();
		});
	}

	auto *bb = new QDialogButtonBox;
	auto *voice = bb->addButton(QStringLiteral("套用人聲建議設定"), QDialogButtonBox::ActionRole);
	auto *allOff = bb->addButton(QStringLiteral("全部關閉"), QDialogButtonBox::ActionRole);
	auto *done = bb->addButton(QStringLiteral("完成"), QDialogButtonBox::AcceptRole);
	v->addWidget(bb);
	connect(done, &QPushButton::clicked, this, &QDialog::accept);
	connect(voice, &QPushButton::clicked, this, [this] {
		fx::ApplyVoicePreset(source_);
		Reload();
		emit Changed();
	});
	connect(allOff, &QPushButton::clicked, this, [this] {
		for (fx::Audio k : fx::kAllAudio)
			fx::Set(source_, k, false);
		sync_->setValue(0);
		Reload();
		emit Changed();
	});

	for (QGroupBox *g : boxes_)
		connect(g, &QGroupBox::toggled, this, [this] { Apply(); });
	for (QDoubleSpinBox *b : {gateClose_, gateOpen_, gain_, compRatio_, compThreshold_, compGain_, limitThreshold_})
		connect(b, &QDoubleSpinBox::valueChanged, this, [this] { Apply(); });
	connect(denoiseLevel_, &QSpinBox::valueChanged, this, [this] { Apply(); });
	connect(denoiseMethod_, &QComboBox::currentIndexChanged, this, [this] { Apply(); });
	UpdateEnabled();
}

AudioEffectsDialog::~AudioEffectsDialog()
{
	obs_source_release(source_);
}

void AudioEffectsDialog::UpdateEnabled()
{
	denoiseLevel_->setEnabled(denoiseMethod_->currentData().toString() == QLatin1String("speex"));
}

void AudioEffectsDialog::Apply()
{
	if (loading_)
		return;
	UpdateEnabled();
	auto setOne = [&](fx::Audio kind, auto fill) {
		obs_data_t *st = obs_data_create();
		fill(st);
		fx::Set(source_, kind, boxes_[(int)kind]->isChecked(), st);
		obs_data_release(st);
	};
	setOne(fx::Audio::Denoise, [&](obs_data_t *st) {
		obs_data_set_string(st, "method", denoiseMethod_->currentData().toString().toUtf8().constData());
		obs_data_set_int(st, "suppress_level", denoiseLevel_->value());
	});
	setOne(fx::Audio::Gate, [&](obs_data_t *st) {
		obs_data_set_double(st, "close_threshold", gateClose_->value());
		obs_data_set_double(st, "open_threshold", std::max(gateOpen_->value(), gateClose_->value()));
	});
	setOne(fx::Audio::Gain, [&](obs_data_t *st) { obs_data_set_double(st, "db", gain_->value()); });
	setOne(fx::Audio::Compressor, [&](obs_data_t *st) {
		obs_data_set_double(st, "ratio", compRatio_->value());
		obs_data_set_double(st, "threshold", compThreshold_->value());
		obs_data_set_double(st, "output_gain", compGain_->value());
	});
	setOne(fx::Audio::Limiter, [&](obs_data_t *st) { obs_data_set_double(st, "threshold", limitThreshold_->value()); });
	emit Changed();
}

void AudioEffectsDialog::Reload()
{
	loading_ = true;
	for (fx::Audio k : fx::kAllAudio)
		boxes_[(int)k]->setChecked(fx::Enabled(source_, k));
	auto get = [&](fx::Audio kind, const char *key) {
		obs_data_t *st = fx::Settings(source_, kind);
		const double d = obs_data_get_double(st, key);
		obs_data_release(st);
		return d;
	};
	obs_data_t *st = fx::Settings(source_, fx::Audio::Denoise);
	const int idx = denoiseMethod_->findData(QString::fromUtf8(obs_data_get_string(st, "method")));
	denoiseMethod_->setCurrentIndex(idx < 0 ? 0 : idx);
	denoiseLevel_->setValue((int)obs_data_get_int(st, "suppress_level"));
	obs_data_release(st);
	gateClose_->setValue(get(fx::Audio::Gate, "close_threshold"));
	gateOpen_->setValue(get(fx::Audio::Gate, "open_threshold"));
	gain_->setValue(get(fx::Audio::Gain, "db"));
	compRatio_->setValue(get(fx::Audio::Compressor, "ratio"));
	compThreshold_->setValue(get(fx::Audio::Compressor, "threshold"));
	compGain_->setValue(get(fx::Audio::Compressor, "output_gain"));
	limitThreshold_->setValue(get(fx::Audio::Limiter, "threshold"));
	sync_->setValue(fx::SyncOffsetMs(source_));
	loading_ = false;
	UpdateEnabled();
}

LevelMeter::LevelMeter(QWidget *parent) : QWidget(parent)
{
	setMinimumHeight(14);
	setMaximumHeight(14);
}

void LevelMeter::SetLevels(float l, float r)
{
	auto px = [this](float db) { return (int)(width() * Norm(db)); };
	const bool changed = px(l) != px(l_) || px(r) != px(r_);
	l_ = l;
	r_ = r;
	if (changed)
		update();
}

void LevelMeter::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.fillRect(rect(), QColor(14, 16, 22));
	const int h = (height() - 3) / 2;
	auto bar = [&](float db, int y) {
		const int w = (int)(width() * Norm(db));
		const int g = (int)(width() * Norm(-20.0f)), yl = (int)(width() * Norm(-9.0f));
		p.fillRect(0, y, std::min(w, g), h, QColor(52, 199, 89));
		if (w > g)
			p.fillRect(g, y, std::min(w, yl) - g, h, QColor(255, 196, 0));
		if (w > yl)
			p.fillRect(yl, y, w - yl, h, QColor(255, 59, 78));
	};
	bar(l_, 1);
	bar(r_, 2 + h);
}

MixerStrip::MixerStrip(obs_source_t *source, const QString &name, bool followsVideo, QWidget *parent)
	: QWidget(parent),
	  source_(obs_source_get_ref(source))
{
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(8, 6, 8, 6);
	v->setSpacing(4);

	auto *title = new QLabel(name + (followsVideo ? QStringLiteral("　<span style='color:#8a90a0'>（跟隨畫面）</span>")
						      : QString()));
	title->setTextFormat(Qt::RichText);
	v->addWidget(title);

	levelWidget_ = new LevelMeter;
	v->addWidget(levelWidget_);

	auto *row = new QHBoxLayout;
	auto *slider = new QSlider(Qt::Horizontal);
	slider->setRange(0, 1000);
	auto *db = new QLabel;
	db->setMinimumWidth(56);
	db->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

	auto mkBtn = [](const QString &text, const QString &tip) {
		auto *b = new MixButton(text);
		b->setCheckable(true);
		b->setToolTip(tip);
		return b;
	};
	auto *mute = mkBtn(QStringLiteral("靜音"), QStringLiteral("不送出聲音（推流、錄影都聽不到）"));
	auto *mon = mkBtn(QStringLiteral("監聽"), QStringLiteral("用這台電腦的耳機聽這一軌"));
	auto *off = mkBtn(QStringLiteral("關閉"), QStringLiteral("完全停用這一軌"));
	fxBtn_ = new MixButton(QStringLiteral("效果"));
	fxBtn_->setToolTip(QStringLiteral("降噪、噪音門、增益、壓縮器、限制器、聲音延遲（有開任何一項就亮紅燈）"));
	connect(fxBtn_, &QPushButton::clicked, this, [this, name] {
		auto *dlg = new AudioEffectsDialog(source_, name, window());
		connect(dlg, &AudioEffectsDialog::Changed, this, [this] {
			UpdateFxButton();
			emit EffectsChanged();
		});
		dlg->show();
	});
	UpdateFxButton();

	row->addWidget(slider, 1);
	row->addWidget(db);
	row->addWidget(fxBtn_);
	row->addWidget(mute);
	row->addWidget(mon);
	row->addWidget(off);
	v->addLayout(row);

	fader_ = obs_fader_create(OBS_FADER_LOG);
	obs_fader_attach_source(fader_, source_);
	slider->setValue((int)(obs_fader_get_deflection(fader_) * 1000.0f));
	auto updateDb = [this, db] {
		float d = obs_fader_get_db(fader_);
		db->setText(std::isfinite(d) && d > -96.0f ? QStringLiteral("%1 dB").arg(d, 0, 'f', 1)
							   : QStringLiteral("-∞ dB"));
	};
	updateDb();
	connect(slider, &QSlider::valueChanged, this, [this, updateDb](int v) {
		obs_fader_set_deflection(fader_, (float)v / 1000.0f);
		updateDb();
	});

	mute->setChecked(obs_source_muted(source_));
	mon->setChecked(obs_source_get_monitoring_enabled(source_));
	off->setChecked(!obs_source_enabled(source_));
	connect(mute, &QPushButton::toggled, this, [this](bool on) { obs_source_set_muted(source_, on); });
	connect(mon, &QPushButton::toggled, this, [this](bool on) {
		obs_source_set_monitoring_enabled(source_, on);
	});
	connect(off, &QPushButton::toggled, this, [this, slider, mute, mon](bool on) {
		obs_source_set_enabled(source_, !on);
		slider->setEnabled(!on);
		mute->setEnabled(!on);
		mon->setEnabled(!on);
	});
	if (off->isChecked()) {
		slider->setEnabled(false);
		mute->setEnabled(false);
		mon->setEnabled(false);
	}

	meter_ = obs_volmeter_create(OBS_FADER_LOG);
	obs_volmeter_attach_source(meter_, source_);
	obs_volmeter_add_callback(meter_, OnLevels, this);
}

void MixerStrip::UpdateFxButton()
{
	fxBtn_->setLit(fx::AnyAudioActive(source_));
}

MixerStrip::~MixerStrip()
{
	if (meter_) {
		obs_volmeter_remove_callback(meter_, OnLevels, this);
		obs_volmeter_destroy(meter_);
	}
	if (fader_)
		obs_fader_destroy(fader_);
	obs_source_release(source_);
}

void MixerStrip::OnLevels(void *param, const float[MAX_AUDIO_CHANNELS], const float peak[MAX_AUDIO_CHANNELS],
			  const float[MAX_AUDIO_CHANNELS])
{
	auto *self = static_cast<MixerStrip *>(param);
	self->peakL_.store(peak[0]);
	self->peakR_.store(std::isfinite(peak[1]) ? peak[1] : peak[0]);
}

void MixerStrip::Refresh()
{
	// 峰值保持並緩降，看起來比較順
	float l = peakL_.load(), r = peakR_.load();
	if (!std::isfinite(l))
		l = kMinDb;
	if (!std::isfinite(r))
		r = kMinDb;
	holdL_ = std::max(l, holdL_ - 1.5f);
	holdR_ = std::max(r, holdR_ - 1.5f);
	if (!obs_source_enabled(source_) || obs_source_muted(source_))
		holdL_ = holdR_ = kMinDb;
	levelWidget_->SetLevels(holdL_, holdR_);
}

AudioMixer::AudioMixer(Engine &engine, QWidget *parent) : QWidget(parent), engine_(engine)
{
	auto *outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	auto *scroll = new QScrollArea;
	scroll->setWidgetResizable(true);
	auto *inner = new QWidget;
	list_ = new QVBoxLayout(inner);
	list_->setContentsMargins(4, 4, 4, 4);
	list_->setSpacing(2);
	list_->addStretch(1);
	scroll->setWidget(inner);
	outer->addWidget(scroll);

	timer_ = new QTimer(this);
	connect(timer_, &QTimer::timeout, this, [this] {
		if (!isVisible() || window()->isMinimized())
			return; // 看不到混音台時不用更新音量表
		for (auto *s : strips_)
			s->Refresh();
	});
	timer_->start(33);
}

void AudioMixer::Rebuild()
{
	for (auto *s : strips_)
		delete s;
	strips_.clear();

	int pos = 0;
	for (const auto &in : engine_.Inputs()) {
		if (!engine_.HasAudio(in.get()))
			continue;
		auto *strip = new MixerStrip(in->source, Q(in->name), !in->audioOnly);
		connect(strip, &MixerStrip::EffectsChanged, this, &AudioMixer::Changed);
		list_->insertWidget(pos++, strip);
		strips_.push_back(strip);
	}
}

} // namespace meikou
