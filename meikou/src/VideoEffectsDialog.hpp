#pragma once

#include <QDialog>

#include <obs.h>

class QComboBox;
class QDoubleSpinBox;
class QGroupBox;
class QSlider;
class QSpinBox;

namespace meikou {

// 一個訊號源的畫面效果（裁切、綠幕去背、色彩校正、LUT、銳化、畫面延遲），改了立刻生效、存進專案。
// 效果加在訊號源本身：同一個訊號源放在不同場景，效果都一樣。
class VideoEffectsDialog : public QDialog {
	Q_OBJECT
public:
	VideoEffectsDialog(obs_source_t *source, const QString &name, QWidget *parent = nullptr);
	~VideoEffectsDialog() override;

signals:
	void Changed();

private:
	void Apply();
	void Reload();

	obs_source_t *source_ = nullptr;
	bool loading_ = false;
	QGroupBox *boxes_[6] = {};
	QSpinBox *cropL_ = nullptr, *cropT_ = nullptr, *cropR_ = nullptr, *cropB_ = nullptr;
	QComboBox *keyColor_ = nullptr;
	QSpinBox *similarity_ = nullptr, *smoothness_ = nullptr, *spill_ = nullptr;
	QDoubleSpinBox *brightness_ = nullptr, *contrast_ = nullptr, *saturation_ = nullptr, *gamma_ = nullptr,
		       *hue_ = nullptr;
	QComboBox *lutFile_ = nullptr;
	QSpinBox *lutAmount_ = nullptr;
	QSpinBox *sharpness_ = nullptr;
	QSpinBox *delay_ = nullptr;
};

} // namespace meikou
