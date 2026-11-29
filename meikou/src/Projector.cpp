#include "Projector.hpp"

#include "Display.hpp"

#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QScreen>
#include <QVBoxLayout>

namespace meikou {

ProjectorWindow::ProjectorWindow(Engine &engine, QScreen *screen, QWidget *parent)
	: QWidget(parent, Qt::Window),
	  screen_(screen)
{
	setObjectName(QStringLiteral("projector"));
	setAttribute(Qt::WA_DeleteOnClose);
	setWindowTitle(QStringLiteral("Meikou Live Studio：播出畫面"));
	setStyleSheet(QStringLiteral("background:#000;"));
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(0, 0, 0, 0);
	display_ = new Display(engine, Display::Mode::Projector);
	v->addWidget(display_);
	// 按鍵交給外框處理（Esc 關閉）；滑鼠事件由 Display 轉給外框
	display_->setFocusPolicy(Qt::NoFocus);
	setFocusPolicy(Qt::StrongFocus);

	if (screen) {
		setScreen(screen);
		setGeometry(screen->geometry());
		setCursor(Qt::BlankCursor);
		showFullScreen();
	} else {
		resize(960, 540);
		show();
	}
	activateWindow();
	setFocus();
}

ProjectorWindow::~ProjectorWindow() = default;

void ProjectorWindow::keyPressEvent(QKeyEvent *event)
{
	if (event->key() == Qt::Key_Escape) {
		close();
		return;
	}
	QWidget::keyPressEvent(event);
}

void ProjectorWindow::mouseDoubleClickEvent(QMouseEvent *)
{
	if (isFullScreen()) {
		showNormal();
		unsetCursor();
	} else {
		showFullScreen();
	}
}

void ProjectorWindow::contextMenuEvent(QContextMenuEvent *event)
{
	QMenu m(this);
	QAction *full = m.addAction(isFullScreen() ? QStringLiteral("改成視窗") : QStringLiteral("全螢幕"));
	QAction *close = m.addAction(QStringLiteral("關閉（Esc）"));
	QAction *chosen = m.exec(event->globalPos());
	if (chosen == full)
		mouseDoubleClickEvent(nullptr);
	else if (chosen == close)
		this->close();
}

void ProjectorWindow::closeEvent(QCloseEvent *event)
{
	if (display_)
		display_->DestroyDisplay();
	QWidget::closeEvent(event);
}

} // namespace meikou
