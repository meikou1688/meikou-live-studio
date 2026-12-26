#pragma once

#include <QDialog>
#include <QImage>

#include <functional>
#include <string>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QTimer;

namespace meikou {

class Engine;
class PhoneLink;

// 把文字畫成 QR Code（白底黑點、四邊留白），每一格 scale 像素
QImage RenderQrCode(const QString &text, int scale);

// 「手機攝影機」視窗：QR Code、連線狀態、Tally、操作說明
class PhoneDialog : public QDialog {
	Q_OBJECT

public:
	// addCam：新增一個手機攝影機訊號源，回傳它的 uid（失敗回傳空字串）
	PhoneDialog(Engine &engine, PhoneLink &link, std::function<std::string()> addCam, const std::string &focusUid,
		    QWidget *parent = nullptr);

	// 按「斷線備用影片…」時要做的事；沒設定就不顯示按鈕
	void SetBackupHandler(std::function<void(QWidget *)> fn);

private:
	void Rebuild();
	void RefreshStatus();
	std::string CurrentUid() const;

	Engine &engine_;
	PhoneLink &link_;
	std::function<std::string()> addCam_;
	std::string focus_;
	std::function<void(QWidget *)> onBackup_;
	QPushButton *backupBtn_ = nullptr;
	QComboBox *camBox_ = nullptr;
	QLabel *qr_ = nullptr;
	QLabel *status_ = nullptr;
	QLabel *info_ = nullptr;
	QLabel *error_ = nullptr;
	QCheckBox *remoteBox_ = nullptr;
	QLabel *remoteStatus_ = nullptr;
	QCheckBox *tailBox_ = nullptr;
	QLabel *tailStatus_ = nullptr;
	QPushButton *tailLogin_ = nullptr;
	QPushButton *tailKey_ = nullptr;
	QPushButton *tailServer_ = nullptr;
	QPushButton *tailLogout_ = nullptr;
	QTimer *timer_ = nullptr;
};

} // namespace meikou
