#pragma once

#include <QDialog>

#include <functional>

class QLabel;
class QPushButton;

namespace meikou {

// 會議模式：把播出畫面與聲音帶進 Zoom、Google Meet、WebEx、Teams。
// 做法：Meikou 開 NDI 輸出 → NDI 官方免費的 NDI Tools（Windows：Webcam Input；Mac：Virtual Input）
// 把 NDI 畫面變成系統裡的攝影機與麥克風 → 會議軟體選「NDI Video」。
// 另一種做法：開「播出畫面獨立視窗」，在會議軟體分享這個視窗。
class MeetingDialog : public QDialog {
	Q_OBJECT
public:
	struct Hooks {
		std::function<bool()> ndiOutputOn;
		std::function<void(bool)> setNdiOutput;
		std::function<QString()> ndiName;
		std::function<void()> openWindowProjector;
		// 內建虛擬攝影機（Windows）
		std::function<bool()> vcamSupported;
		std::function<bool()> vcamInstalled;
		std::function<bool(bool install, QString &error)> installVcam;
		std::function<bool()> vcamOn;
		std::function<bool(bool on, QString &error)> setVcam;
	};
	MeetingDialog(Hooks hooks, QWidget *parent = nullptr);

	// 找 NDI Tools 的「Webcam Input／Virtual Input」程式；沒裝回傳空字串
	static QString FindNdiWebcamTool();

private:
	void Refresh();

	Hooks hooks_;
	QLabel *vcamStatus_ = nullptr;
	QPushButton *vcamInstallBtn_ = nullptr;
	QPushButton *vcamOnBtn_ = nullptr;
	QLabel *runtimeStatus_ = nullptr;
	QLabel *outputStatus_ = nullptr;
	QLabel *toolStatus_ = nullptr;
	QPushButton *outputBtn_ = nullptr;
	QPushButton *toolBtn_ = nullptr;
	QLabel *toolHint_ = nullptr;
	QString toolHintTemplate_;
	QString toolPath_;
};

} // namespace meikou
