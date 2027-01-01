#include "VideoEffectsDialog.hpp"

#include "VideoEffects.hpp"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QVBoxLayout>

namespace meikou {

namespace {

QSpinBox *IntBox(int min, int max, const QString &suffix)
{
	auto *b = new QSpinBox;
	b->setRange(min, max);
	b->setSuffix(suffix);
	return b;
}

QDoubleSpinBox *FloatBox(double min, double max, double step)
{
	auto *b = new QDoubleSpinBox;
	b->setRange(min, max);
	b->setDecimals(2);
	b->setSingleStep(step);
	return b;
}

} // namespace

VideoEffectsDialog::VideoEffectsDialog(obs_source_t *source, const QString &name, QWidget *parent)
	: QDialog(parent),
	  source_(obs_source_get_ref(source))
{
	setObjectName(QStringLiteral("videoFxDialog"));
	setWindowTitle(QStringLiteral("畫面效果：%1").arg(name));
	setAttribute(Qt::WA_DeleteOnClose);
	auto *outer = new QVBoxLayout(this);
	auto *hint = new QLabel(QStringLiteral("勾選要使用的效果，改了馬上生效，也會存進專案。效果加在訊號源本身，放在每個場景都一樣。"));
	hint->setWordWrap(true);
	outer->addWidget(hint);

	auto *scroll = new QScrollArea;
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	auto *body = new QWidget;
	auto *v = new QVBoxLayout(body);
	v->setContentsMargins(0, 0, 0, 0);
	scroll->setWidget(body);
	outer->addWidget(scroll, 1);

	auto group = [&](fx::Video kind, const QString &tip) {
		auto *g = new QGroupBox(QString::fromUtf8(fx::Info(kind).label));
		g->setCheckable(true);
		g->setToolTip(tip);
		g->setObjectName(QString::fromLatin1(fx::Info(kind).key));
		boxes_[(int)kind] = g;
		v->addWidget(g);
		return g;
	};

	// 裁切
	{
		auto *g = group(fx::Video::Crop, QStringLiteral("切掉畫面四邊（例如擷取卡的黑邊、視窗的標題列）"));
		auto *grid = new QGridLayout(g);
		cropL_ = IntBox(0, 8192, QStringLiteral(" px"));
		cropT_ = IntBox(0, 8192, QStringLiteral(" px"));
		cropR_ = IntBox(0, 8192, QStringLiteral(" px"));
		cropB_ = IntBox(0, 8192, QStringLiteral(" px"));
		grid->addWidget(new QLabel(QStringLiteral("左")), 0, 0);
		grid->addWidget(cropL_, 0, 1);
		grid->addWidget(new QLabel(QStringLiteral("右")), 0, 2);
		grid->addWidget(cropR_, 0, 3);
		grid->addWidget(new QLabel(QStringLiteral("上")), 1, 0);
		grid->addWidget(cropT_, 1, 1);
		grid->addWidget(new QLabel(QStringLiteral("下")), 1, 2);
		grid->addWidget(cropB_, 1, 3);
	}
	// 綠幕去背
	{
		auto *g = group(fx::Video::ChromaKey, QStringLiteral("把綠幕（或藍幕）的顏色變透明，下面的圖層就會露出來"));
		auto *f = new QFormLayout(g);
		keyColor_ = new QComboBox;
		keyColor_->addItem(QStringLiteral("綠色"), QStringLiteral("green"));
		keyColor_->addItem(QStringLiteral("藍色"), QStringLiteral("blue"));
		keyColor_->addItem(QStringLiteral("洋紅色"), QStringLiteral("magenta"));
		similarity_ = IntBox(1, 1000, QString());
		smoothness_ = IntBox(1, 1000, QString());
		spill_ = IntBox(1, 1000, QString());
		f->addRow(QStringLiteral("去掉的顏色"), keyColor_);
		f->addRow(QStringLiteral("相近程度（越大去得越多）"), similarity_);
		f->addRow(QStringLiteral("邊緣柔化"), smoothness_);
		f->addRow(QStringLiteral("去除反光溢色"), spill_);
	}
	// 色彩校正
	{
		auto *g = group(fx::Video::Color, QStringLiteral("調整亮度、對比、飽和度，讓不同攝影機的顏色一致"));
		auto *f = new QFormLayout(g);
		brightness_ = FloatBox(-1, 1, 0.02);
		contrast_ = FloatBox(-4, 4, 0.05);
		saturation_ = FloatBox(-1, 5, 0.05);
		gamma_ = FloatBox(-3, 3, 0.05);
		hue_ = FloatBox(-180, 180, 1);
		hue_->setSuffix(QStringLiteral("°"));
		f->addRow(QStringLiteral("亮度"), brightness_);
		f->addRow(QStringLiteral("對比"), contrast_);
		f->addRow(QStringLiteral("飽和度"), saturation_);
		f->addRow(QStringLiteral("Gamma"), gamma_);
		f->addRow(QStringLiteral("色相"), hue_);
	}
	// LUT
	{
		auto *g = group(fx::Video::Lut, QStringLiteral("套用調色檔（.cube 或 .png LUT），一次換成想要的色調"));
		auto *f = new QFormLayout(g);
		auto *row = new QHBoxLayout;
		lutFile_ = new QComboBox;
		lutFile_->setMinimumWidth(200);
		lutFile_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon); // 名稱很長也不會把視窗撐寬
		for (const auto &l : fx::BundledLuts())
			lutFile_->addItem(QString::fromStdString(l.name), QString::fromStdString(l.path));
		auto *pick = new QPushButton(QStringLiteral("選擇檔案…"));
		connect(pick, &QPushButton::clicked, this, [this] {
			const QString p = QFileDialog::getOpenFileName(this, QStringLiteral("選擇 LUT 調色檔"), QString(),
								       QStringLiteral("LUT (*.cube *.png)"));
			if (p.isEmpty())
				return;
			int idx = lutFile_->findData(p);
			if (idx < 0) {
				lutFile_->addItem(QFileInfo(p).completeBaseName(), p);
				idx = lutFile_->count() - 1;
			}
			lutFile_->setCurrentIndex(idx);
		});
		row->addWidget(lutFile_, 1);
		row->addWidget(pick);
		lutAmount_ = IntBox(0, 100, QStringLiteral(" %"));
		f->addRow(QStringLiteral("調色檔"), row);
		f->addRow(QStringLiteral("強度"), lutAmount_);
	}
	// 銳化
	{
		auto *g = group(fx::Video::Sharpen, QStringLiteral("讓畫面細節清楚一點（太高會出現白邊）"));
		auto *f = new QFormLayout(g);
		sharpness_ = IntBox(0, 100, QStringLiteral(" %"));
		f->addRow(QStringLiteral("強度"), sharpness_);
	}
	// 畫面延遲
	{
		auto *g = group(fx::Video::Delay, QStringLiteral("畫面比聲音快時，把這個訊號源的畫面延後，對上聲音"));
		auto *f = new QFormLayout(g);
		delay_ = IntBox(0, 20000, QStringLiteral(" ms"));
		delay_->setSingleStep(10);
		f->addRow(QStringLiteral("延後"), delay_);
	}
	v->addStretch(1);

	auto *bb = new QDialogButtonBox;
	auto *allOff = bb->addButton(QStringLiteral("全部關閉"), QDialogButtonBox::ActionRole);
	auto *done = bb->addButton(QStringLiteral("完成"), QDialogButtonBox::AcceptRole);
	outer->addWidget(bb);
	connect(done, &QPushButton::clicked, this, &QDialog::accept);
	connect(allOff, &QPushButton::clicked, this, [this] {
		for (fx::Video k : fx::kAllVideo)
			fx::Set(source_, k, false);
		Reload();
		emit Changed();
	});

	Reload();
	for (QGroupBox *g : boxes_)
		connect(g, &QGroupBox::toggled, this, [this] { Apply(); });
	for (QSpinBox *b : {cropL_, cropT_, cropR_, cropB_, similarity_, smoothness_, spill_, lutAmount_, sharpness_, delay_})
		connect(b, &QSpinBox::valueChanged, this, [this] { Apply(); });
	for (QDoubleSpinBox *b : {brightness_, contrast_, saturation_, gamma_, hue_})
		connect(b, &QDoubleSpinBox::valueChanged, this, [this] { Apply(); });
	connect(keyColor_, &QComboBox::currentIndexChanged, this, [this] { Apply(); });
	connect(lutFile_, &QComboBox::currentIndexChanged, this, [this] { Apply(); });
	setMinimumSize(420, 400);
	resize(460, 640);
}

VideoEffectsDialog::~VideoEffectsDialog()
{
	obs_source_release(source_);
}

void VideoEffectsDialog::Apply()
{
	if (loading_)
		return;
	auto setOne = [&](fx::Video kind, auto fill) {
		obs_data_t *st = obs_data_create();
		fill(st);
		fx::Set(source_, kind, boxes_[(int)kind]->isChecked(), st);
		obs_data_release(st);
	};
	setOne(fx::Video::Crop, [&](obs_data_t *st) {
		obs_data_set_bool(st, "relative", true);
		obs_data_set_int(st, "left", cropL_->value());
		obs_data_set_int(st, "top", cropT_->value());
		obs_data_set_int(st, "right", cropR_->value());
		obs_data_set_int(st, "bottom", cropB_->value());
	});
	setOne(fx::Video::ChromaKey, [&](obs_data_t *st) {
		obs_data_set_string(st, "key_color_type", keyColor_->currentData().toString().toUtf8().constData());
		obs_data_set_int(st, "similarity", similarity_->value());
		obs_data_set_int(st, "smoothness", smoothness_->value());
		obs_data_set_int(st, "spill", spill_->value());
	});
	setOne(fx::Video::Color, [&](obs_data_t *st) {
		obs_data_set_double(st, "brightness", brightness_->value());
		obs_data_set_double(st, "contrast", contrast_->value());
		obs_data_set_double(st, "saturation", saturation_->value());
		obs_data_set_double(st, "gamma", gamma_->value());
		obs_data_set_double(st, "hue_shift", hue_->value());
	});
	setOne(fx::Video::Lut, [&](obs_data_t *st) {
		obs_data_set_string(st, "image_path", lutFile_->currentData().toString().toUtf8().constData());
		obs_data_set_double(st, "clut_amount", lutAmount_->value() / 100.0);
	});
	setOne(fx::Video::Sharpen,
	       [&](obs_data_t *st) { obs_data_set_double(st, "sharpness", sharpness_->value() / 100.0); });
	setOne(fx::Video::Delay, [&](obs_data_t *st) { obs_data_set_int(st, "delay_ms", delay_->value()); });
	emit Changed();
}

void VideoEffectsDialog::Reload()
{
	loading_ = true;
	for (fx::Video k : fx::kAllVideo)
		boxes_[(int)k]->setChecked(fx::Enabled(source_, k));
	auto withSettings = [&](fx::Video kind, auto use) {
		obs_data_t *st = fx::Settings(source_, kind);
		use(st);
		obs_data_release(st);
	};
	withSettings(fx::Video::Crop, [&](obs_data_t *st) {
		cropL_->setValue((int)obs_data_get_int(st, "left"));
		cropT_->setValue((int)obs_data_get_int(st, "top"));
		cropR_->setValue((int)obs_data_get_int(st, "right"));
		cropB_->setValue((int)obs_data_get_int(st, "bottom"));
	});
	withSettings(fx::Video::ChromaKey, [&](obs_data_t *st) {
		const int idx = keyColor_->findData(QString::fromUtf8(obs_data_get_string(st, "key_color_type")));
		keyColor_->setCurrentIndex(idx < 0 ? 0 : idx);
		similarity_->setValue((int)obs_data_get_int(st, "similarity"));
		smoothness_->setValue((int)obs_data_get_int(st, "smoothness"));
		spill_->setValue((int)obs_data_get_int(st, "spill"));
	});
	withSettings(fx::Video::Color, [&](obs_data_t *st) {
		brightness_->setValue(obs_data_get_double(st, "brightness"));
		contrast_->setValue(obs_data_get_double(st, "contrast"));
		saturation_->setValue(obs_data_get_double(st, "saturation"));
		gamma_->setValue(obs_data_get_double(st, "gamma"));
		hue_->setValue(obs_data_get_double(st, "hue_shift"));
	});
	withSettings(fx::Video::Lut, [&](obs_data_t *st) {
		const QString p = QString::fromUtf8(obs_data_get_string(st, "image_path"));
		int idx = p.isEmpty() ? 0 : lutFile_->findData(p);
		if (idx < 0 && !p.isEmpty()) {
			lutFile_->addItem(QFileInfo(p).completeBaseName(), p);
			idx = lutFile_->count() - 1;
		}
		lutFile_->setCurrentIndex(std::max(idx, 0));
		lutAmount_->setValue((int)(obs_data_get_double(st, "clut_amount") * 100.0 + 0.5));
	});
	withSettings(fx::Video::Sharpen,
		     [&](obs_data_t *st) { sharpness_->setValue((int)(obs_data_get_double(st, "sharpness") * 100.0 + 0.5)); });
	withSettings(fx::Video::Delay, [&](obs_data_t *st) { delay_->setValue((int)obs_data_get_int(st, "delay_ms")); });
	loading_ = false;
}

} // namespace meikou
