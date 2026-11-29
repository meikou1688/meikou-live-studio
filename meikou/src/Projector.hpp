#pragma once

#include <QWidget>

class QScreen;

namespace meikou {

class Display;
class Engine;

// 播出畫面輸出到其他螢幕（全螢幕）或獨立視窗，給現場大螢幕、導播監看使用。
// 按 Esc 或右鍵「關閉」關掉；雙擊切換全螢幕與視窗。
class ProjectorWindow : public QWidget {
	Q_OBJECT
public:
	// screen 為 nullptr 時開成可以調整大小的視窗
	ProjectorWindow(Engine &engine, QScreen *screen, QWidget *parent = nullptr);
	~ProjectorWindow() override;

	QScreen *TargetScreen() const { return screen_; }

protected:
	void keyPressEvent(QKeyEvent *event) override;
	void mouseDoubleClickEvent(QMouseEvent *event) override;
	void contextMenuEvent(QContextMenuEvent *event) override;
	void closeEvent(QCloseEvent *event) override;

private:
	Display *display_ = nullptr;
	QScreen *screen_ = nullptr;
};

} // namespace meikou
