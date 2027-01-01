#include "Engine.hpp"
#include "Gpu.hpp"
#include "GraphicsRender.hpp"
#include "Log.hpp"
#include "MainWindow.hpp"
#include "Updater.hpp"
#include "NetMedia.hpp"
#include "SelfTest.hpp"
#include "UiAudit.hpp"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QIcon>
#include <QLockFile>
#include <QMessageBox>
#include <QPalette>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QStyleFactory>
#include <QTranslator>

#include <util/base.h>

namespace {

const char *kStyle = R"(
QFrame#topBar { background: #12131a; border-bottom: 1px solid #2a2d38; }
QLabel#brand { font-size: 13pt; font-weight: 700; letter-spacing: 2px; color: #ffffff; }
QLabel#stats { color: #8a90a0; }
QLabel#clock { font-size: 13pt; font-weight: 700; color: #e6e8ec; }
QLabel#hint { color: #8a90a0; padding: 0 6px; }
QLabel#pill { padding: 3px 10px; border: 1px solid #2b2e3a; border-top-color: #0a0b0f; border-bottom-color: #434859; border-radius: 10px; background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #171920, stop:1 #282b36); color: #8a90a0; font-weight: 600; }
QLabel#pill[state="live"] { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #f0566a, stop:0.5 #d7263d, stop:1 #a81a2e); border-color: #ff6a7b; color: white; }
QLabel#pill[state="warn"] { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffc93c, stop:1 #c98f00); border-color: #ffd970; color: black; }
QLabel#pvwTitle { color: #2ecc71; font-weight: 700; }
QLabel#pgmTitle { color: #ff4d5e; font-weight: 700; }
QFrame#pvwFrame { background: #000; border: 2px solid #2ecc71; border-radius: 4px; }
QFrame#pgmFrame { background: #000; border: 2px solid #ff4d5e; border-radius: 4px; }
QGroupBox { border: 1px solid #2e323f; border-top-color: #3d4252; border-bottom-color: #0e0f14; border-radius: 6px; margin-top: 12px; padding-top: 4px; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; color: #b8bdc9; }
/* 立體感：按鍵凸出（上亮下暗、上緣亮邊、下緣暗邊），按下時凹陷；輸入框凹陷。只用漸層與邊線，不用即時陰影，不增加負擔 */
QPushButton { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #3b3f4f, stop:0.5 #2c2f3b, stop:1 #232630); border: 1px solid #353948; border-top-color: #5a6074; border-bottom-color: #0d0e13; border-radius: 5px; padding: 4px 10px; color: #e6e8ec; }
QPushButton:hover { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #474c5e, stop:0.5 #363a48, stop:1 #2a2d39); }
QPushButton:pressed, QPushButton:checked { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #14151b, stop:0.35 #1e2028, stop:1 #282b36); border-top-color: #0a0b0f; border-bottom-color: #4a4f60; }
QPushButton:disabled { color: #6a6f7c; }
QPushButton#mixBtn { padding: 4px 2px; }
QPushButton#mixBtn[lit="true"] { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #2f161d, stop:0.4 #43222b, stop:1 #502831); border-color: #ff4d5e; }
QPushButton#mixBtn[lit="true"]:disabled { background: #2a2d38; border-color: #6b3540; }
QPushButton#accent { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #4ff5da, stop:0.5 #00e5c0, stop:1 #00b89b); border-color: #00cfae; border-top-color: #a5ffef; border-bottom-color: #00604f; color: #06121a; font-weight: 700; }
QPushButton#accent:hover { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #86fbe8, stop:0.5 #3ff0d2, stop:1 #0fcfb0); }
QPushButton#accent:pressed { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #008f78, stop:0.4 #00b89b, stop:1 #00d3b1); border-top-color: #00604f; border-bottom-color: #7df7e2; }
QPushButton#flat { background: transparent; border: none; color: #8a90a0; }
QPushButton#flat:hover { color: #e6e8ec; }
QPushButton#cut { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #555b6f, stop:0.5 #3f4454, stop:1 #31343f); font-size: 12pt; font-weight: 800; }
QPushButton#take { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #f0566a, stop:0.5 #d7263d, stop:1 #a81a2e); border-color: #c02236; border-top-color: #ff9aa6; border-bottom-color: #5c0d18; color: white; font-size: 12pt; font-weight: 800; }
QPushButton#take:hover { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #f77788, stop:0.5 #e83a51, stop:1 #bd2239); }
QPushButton#cut:pressed { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #22242d, stop:1 #3a3e4c); border-top-color: #0a0b0f; border-bottom-color: #666c80; }
QPushButton#take:pressed { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #7d1221, stop:1 #c72238); border-top-color: #4a0a13; border-bottom-color: #ff8a98; }
QPushButton#sceneButton, QPushButton#busButton, QPushButton#ovlButton { font-weight: 600; font-size: 13px; }
QScrollArea[rows="true"] { background: #181a21; border: 1px solid #2b2e3a; border-top-color: #08090c; border-left-color: #0e0f14; border-bottom-color: #434859; border-radius: 4px; }
QWidget#rowInner { background: #181a21; }
QPushButton#viewBtn { padding: 0; }
QPushButton#viewBtn:checked { border-color: #00e5c0; }
QLabel#rowHead { color: #8a90a0; font-size: 12px; padding: 2px 2px 0 2px; }
QPushButton#accent { padding: 2px 8px; }
QPushButton#stream { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #f0566a, stop:0.5 #d7263d, stop:1 #a81a2e); border-color: #c02236; border-top-color: #ff9aa6; border-bottom-color: #5c0d18; color: white; font-size: 11pt; font-weight: 700; }
QPushButton#stream[state="on"] { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #22242d, stop:1 #3a3e4c); border-color: #ff4d5e; }
QPushButton#record { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #555b6f, stop:0.5 #3f4454, stop:1 #31343f); font-size: 11pt; font-weight: 700; }
QPushButton#record[state="on"] { border-color: #ff4d5e; color: #ff4d5e; }
QTabWidget::pane { border: 1px solid #2a2d38; }
QTabBar::tab { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #22252f, stop:1 #16181f); padding: 5px 12px; border: 1px solid #2a2d38; border-top-color: #383c4a; border-bottom: none; }
QTabBar::tab:selected { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #414658, stop:1 #2a2d38); border-top-color: #6a7086; color: white; border-bottom: 2px solid #00e5c0; }
QListWidget, QTableWidget, QPlainTextEdit, QTextBrowser { background: #181a21; border: 1px solid #2b2e3a; border-top-color: #08090c; border-bottom-color: #434859; border-radius: 4px; padding: 3px; }
QLineEdit, QSpinBox, QDoubleSpinBox { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #0f1015, stop:0.25 #191b22, stop:1 #1f2129); border: 1px solid #2f3340; border-top-color: #07080b; border-bottom-color: #4d5265; border-radius: 4px; padding: 3px; }
QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus { border-color: #00e5c0; }
QComboBox { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #343847, stop:0.5 #282b36, stop:1 #1f212a); border: 1px solid #353948; border-top-color: #565c70; border-bottom-color: #0d0e13; border-radius: 4px; padding: 3px; }
QComboBox QLineEdit { background: transparent; border: none; padding: 0; }
QComboBox::drop-down { subcontrol-origin: border; subcontrol-position: center right; width: 20px; border: none; }
QComboBox::down-arrow { image: url(:/meikou/down.png); width: 10px; height: 8px; }
QSpinBox, QDoubleSpinBox { padding-right: 20px; }
QSpinBox::up-button, QDoubleSpinBox::up-button { subcontrol-origin: border; subcontrol-position: top right; width: 18px; margin: 1px 1px 0 0; border: none; border-left: 1px solid #0d0e13; border-top-right-radius: 3px; background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #454a5c, stop:1 #2c2f3b); }
QSpinBox::down-button, QDoubleSpinBox::down-button { subcontrol-origin: border; subcontrol-position: bottom right; width: 18px; margin: 0 1px 1px 0; border: none; border-left: 1px solid #0d0e13; border-top: 1px solid #14161c; border-bottom-right-radius: 3px; background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #343847, stop:1 #22242d); }
QSpinBox::up-button:hover, QDoubleSpinBox::up-button:hover, QSpinBox::down-button:hover, QDoubleSpinBox::down-button:hover { background: #4a5064; }
QSpinBox::up-button:pressed, QDoubleSpinBox::up-button:pressed, QSpinBox::down-button:pressed, QDoubleSpinBox::down-button:pressed { background: #16181f; }
QSpinBox::up-arrow, QDoubleSpinBox::up-arrow { image: url(:/meikou/up.png); width: 8px; height: 6px; }
QSpinBox::down-arrow, QDoubleSpinBox::down-arrow { image: url(:/meikou/down.png); width: 8px; height: 6px; }
QPushButton::menu-indicator { image: url(:/meikou/down.png); subcontrol-origin: padding; subcontrol-position: center right; right: 3px; width: 8px; height: 6px; }
QPushButton#accent::menu-indicator { image: url(:/meikou/down-dark.png); }
QCheckBox::indicator, QGroupBox::indicator { width: 14px; height: 14px; border: 1px solid #565c70; border-top-color: #3a3f4e; border-bottom-color: #747b92; border-radius: 4px; background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #0b0c10, stop:1 #1f2129); }
QCheckBox::indicator:hover, QGroupBox::indicator:hover { border-color: #00e5c0; }
QCheckBox::indicator:checked, QGroupBox::indicator:checked { image: url(:/meikou/check.png); border-color: #00cfae; border-top-color: #a5ffef; border-bottom-color: #00604f; background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #4ff5da, stop:1 #00b89b); }
QCheckBox::indicator:disabled, QGroupBox::indicator:disabled { background: #22252e; border-color: #353948; }
QSlider::groove:horizontal { height: 6px; border: 1px solid #2b2e3a; border-top-color: #07080b; border-bottom-color: #434859; border-radius: 4px; background: #0f1015; }
QSlider::sub-page:horizontal { border: 1px solid #007a67; border-radius: 4px; background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #2ff0d0, stop:1 #00b89b); }
QSlider::handle:horizontal { width: 14px; margin: -6px 0; border: 1px solid #353948; border-top-color: #9aa1b6; border-bottom-color: #0d0e13; border-radius: 4px; background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #7a8198, stop:0.5 #50566a, stop:1 #353a49); }
QSlider::handle:horizontal:hover { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #98a0b8, stop:0.5 #666d85, stop:1 #454b5d); }
QSlider::sub-page:horizontal:disabled { border-color: #353948; background: #353948; }
QScrollBar:vertical { width: 12px; margin: 0; background: #14161c; border: none; }
QScrollBar:horizontal { height: 12px; margin: 0; background: #14161c; border: none; }
QScrollBar::handle { background: #454a5c; border: 1px solid #5a6074; border-radius: 4px; margin: 1px; }
QScrollBar::handle:vertical { min-height: 24px; }
QScrollBar::handle:horizontal { min-width: 24px; }
QScrollBar::handle:hover { background: #5d6479; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: none; }
QHeaderView::section { background: #1c1e26; border: none; padding: 4px; color: #b8bdc9; }
QPushButton#mediaBtn, QPushButton#mediaPlay { padding: 0; }
QPushButton#mediaBtn:hover, QPushButton#mediaPlay:hover { border-color: #00e5c0; }
QLabel#mediaTime { color: #c9cdd6; font-size: 12px; padding-left: 4px; }
QFrame#targetCard { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #22252f, stop:0.15 #1c1e26, stop:1 #191b22); border: 1px solid #2e323f; border-top-color: #454a5c; border-bottom-color: #0c0d11; border-radius: 6px; }
QPushButton#targetSummary { text-align: left; background: #20222b; border: 1px dashed #3a3e4c; padding: 6px 10px; color: #b8bdc9; }
QPushButton#targetSummary:hover { border-color: #00e5c0; color: #e6e8ec; }
QLineEdit { padding: 5px; }
)";

// Qt 內建的文字（訊息視窗的按鈕、輸入框的右鍵選單）預設是英文，這裡換成中文
class ChineseTexts : public QTranslator {
public:
	using QTranslator::QTranslator;
	bool isEmpty() const override { return false; }
	QString translate(const char *, const char *source, const char *, int) const override
	{
		static const QHash<QByteArray, QString> texts = {
			{"OK", QStringLiteral("確定")},
			{"&OK", QStringLiteral("確定")},
			{"Cancel", QStringLiteral("取消")},
			{"&Cancel", QStringLiteral("取消")},
			{"&Yes", QStringLiteral("是")},
			{"&No", QStringLiteral("否")},
			{"Close", QStringLiteral("關閉")},
			{"Save", QStringLiteral("儲存")},
			{"Open", QStringLiteral("開啟")},
			{"&Undo", QStringLiteral("復原")},
			{"&Redo", QStringLiteral("重做")},
			{"Cu&t", QStringLiteral("剪下")},
			{"&Copy", QStringLiteral("複製")},
			{"&Paste", QStringLiteral("貼上")},
			{"Delete", QStringLiteral("刪除")},
			{"Select All", QStringLiteral("全選")},
			{"Copy &Link Location", QStringLiteral("複製連結")},
			{"&Step up", QStringLiteral("增加")},
			{"Step &down", QStringLiteral("減少")},
			{"Select Color", QStringLiteral("選擇顏色")},
			{"&Basic colors", QStringLiteral("基本顏色")},
			{"&Custom colors", QStringLiteral("自訂顏色")},
			{"&Add to Custom Colors", QStringLiteral("加到自訂顏色")},
			{"&Pick Screen Color", QStringLiteral("吸取螢幕上的顏色")},
			{"Hu&e:", QStringLiteral("色相：")},
			{"&Sat:", QStringLiteral("飽和度：")},
			{"&Val:", QStringLiteral("亮度：")},
			{"&Red:", QStringLiteral("紅：")},
			{"&Green:", QStringLiteral("綠：")},
			{"Bl&ue:", QStringLiteral("藍：")},
			{"A&lpha channel:", QStringLiteral("不透明度：")},
			{"&HTML:", QStringLiteral("色碼：")},
		};
		return texts.value(QByteArray(source));
	}
};

void ApplyDarkTheme(QApplication &app)
{
	app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
	QPalette p;
	const QColor bg(24, 26, 32), panel(32, 35, 43), text(230, 232, 236), accent(0, 200, 170);
	p.setColor(QPalette::Window, bg);
	p.setColor(QPalette::WindowText, text);
	p.setColor(QPalette::Base, panel);
	p.setColor(QPalette::AlternateBase, bg);
	p.setColor(QPalette::ToolTipBase, panel);
	p.setColor(QPalette::ToolTipText, text);
	p.setColor(QPalette::Text, text);
	p.setColor(QPalette::Button, panel);
	p.setColor(QPalette::ButtonText, text);
	p.setColor(QPalette::Highlight, accent);
	p.setColor(QPalette::Link, QColor(92, 200, 255));        // 預設的深藍色在深色底上看不清楚
	p.setColor(QPalette::LinkVisited, QColor(170, 160, 255));
	p.setColor(QPalette::PlaceholderText, QColor(138, 144, 160));
	p.setColor(QPalette::HighlightedText, Qt::white);
	p.setColor(QPalette::Disabled, QPalette::Text, QColor(120, 124, 132));
	p.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(120, 124, 132));
	app.setPalette(p);
#if defined(_WIN32)
	app.setFont(QFont(QStringLiteral("Microsoft JhengHei UI"), 10));
#elif defined(__APPLE__)
	app.setFont(QFont(QStringLiteral("PingFang TC"), 13));
#endif
	app.setStyleSheet(QString::fromUtf8(kStyle));
}

struct FpsChoice {
	int num, den;
};
// 與 MainWindow 的幀率選單順序一致：24 / 25 / 29.97 / 30 / 60
const FpsChoice kFps[] = {{24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {60, 1}};

} // namespace

int main(int argc, char *argv[])
{
	QApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
	QApplication app(argc, argv);
	QApplication::setOrganizationName(QStringLiteral("Meikou"));
	QApplication::setApplicationName(QStringLiteral("Meikou Live Studio"));
	QApplication::setApplicationVersion(QString::fromUtf8(MEIKOU_VERSION));
	QCoreApplication::installTranslator(new ChineseTexts(&app));
	ApplyDarkTheme(app);
	meikou::LoadBrandFonts(); // 內建思源黑體，疊加圖卡用
	QApplication::setWindowIcon(QIcon(QStringLiteral(":/meikou/round.png")));

	// 自動巡檢模式：用獨立的設定與暫存資料夾，不碰使用者的專案
	const QStringList args = QCoreApplication::arguments();
	const bool uiCheck = args.contains(QStringLiteral("--uicheck"));
	if (uiCheck || args.contains(QStringLiteral("--selftest"))) {
		auto arg = [&](const QString &name, const QString &def) {
			const int i = args.indexOf(name);
			return i >= 0 && i + 1 < args.size() ? args.at(i + 1) : def;
		};
		QApplication::setApplicationName(QStringLiteral("Meikou Live Studio SelfTest"));
		const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("meikou-selftest"));
		QDir(dir).removeRecursively();
		QDir().mkpath(dir);
#ifndef __APPLE__
		QDir::setCurrent(QCoreApplication::applicationDirPath());
#endif
		meikou::InitLogging((dir + QStringLiteral("/logs")).toUtf8().toStdString());
		meikou::SetToolsBaseDir(dir);
		blog(LOG_INFO, "Meikou Live Studio %s self test", MEIKOU_VERSION);
		if (uiCheck) { // 只檢查介面
			const int bad = meikou::RunUiCheck(dir, arg(QStringLiteral("--shots"), dir + QStringLiteral("/shots")));
			meikou::ShutdownLogging();
			return bad;
		}
		const int failed = meikou::RunSelfTest(app, dir, arg(QStringLiteral("--report"), dir + QStringLiteral("/report.json")),
						       arg(QStringLiteral("--shots"), dir + QStringLiteral("/shots")),
						       arg(QStringLiteral("--rtmp"), QString()));
		meikou::ShutdownLogging();
		return failed;
	}

	const QString configDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
	QDir().mkpath(configDir);
	meikou::SetToolsBaseDir(configDir); // YouTube／Facebook 解析工具放在這裡

	// 同一台電腦只開一個，避免兩個程式搶同一張擷取卡
	QLockFile lock(configDir + QStringLiteral("/running.lock"));
	lock.setStaleLockTime(0);
	if (!lock.tryLock(100)) {
		QMessageBox::information(nullptr, QStringLiteral("Meikou Live Studio"),
					 QStringLiteral("Meikou Live Studio 已經在執行中。"));
		return 0;
	}

#ifndef __APPLE__
	// libobs 以目前工作資料夾為基準找 ../../data 與 ../../obs-plugins
	QDir::setCurrent(QCoreApplication::applicationDirPath());
#endif

	meikou::InitLogging((configDir + QStringLiteral("/logs")).toUtf8().toStdString());
	blog(LOG_INFO, "Meikou Live Studio %s starting", MEIKOU_VERSION);

	QSettings settings;
	int fpsIndex = settings.value("output/fpsIndex", 3).toInt();
	if (fpsIndex < 0 || fpsIndex >= (int)(sizeof(kFps) / sizeof(kFps[0])))
		fpsIndex = 3;

	int ret = 0;
	{
		meikou::Engine engine;
		{
			// 顯示卡：預設自動選獨立顯示卡（筆電的內顯效能差、舊驅動有繪圖錯誤）
			const auto adapters = meikou::gpu::List();
			for (const auto &a : adapters)
				blog(LOG_INFO, "[gpu] %u: %s (%llu MB%s)", a.index, a.name.c_str(),
				     (unsigned long long)(a.dedicated / (1024 * 1024)), a.software ? ", software" : "");
			std::string why;
			const uint32_t pick = meikou::gpu::Choose(settings.value("video/adapter", -1).toInt(), adapters, why);
			blog(LOG_INFO, "[gpu] using adapter %u: %s", pick, why.c_str());
			engine.SetAdapter(pick);
		}
		std::string error;
		if (!engine.Startup(configDir.toUtf8().toStdString(), kFps[fpsIndex].num, kFps[fpsIndex].den, error)) {
			blog(LOG_ERROR, "Startup failed: %s", error.c_str());
			QMessageBox::critical(nullptr, QStringLiteral("Meikou Live Studio"),
					      QStringLiteral("無法啟動：%1\n\n紀錄檔：%2")
						      .arg(QString::fromUtf8(error.c_str()),
							   QString::fromUtf8(meikou::CurrentLogPath().c_str())));
			engine.Shutdown();
			meikou::ShutdownLogging();
			return 1;
		}

		// 載入上次的專案；第一次開啟時自動加入系統聲音與麥克風
		const QString projectPath = configDir + QStringLiteral("/project.json");
		QFile pf(projectPath);
		if (pf.open(QIODevice::ReadOnly)) {
			engine.LoadProjectJson(pf.readAll().toStdString());
			pf.close();
		} else {
			engine.CreateDefaultAudio();
		}

		// 上次沒有正常關閉：啟動時有標記檔、正常結束時刪掉
		const QString sessionMark = configDir + QStringLiteral("/session.running");
		const bool unclean = QFile::exists(sessionMark);
		if (unclean)
			blog(LOG_WARNING, "Previous session did not exit normally");
		{
			QFile mark(sessionMark);
			if (mark.open(QIODevice::WriteOnly))
				mark.write(MEIKOU_VERSION);
		}
		{
			meikou::MainWindow window(engine, projectPath);
			window.show();
			if (unclean)
				QTimer::singleShot(1200, &window, [&window] { window.ShowUncleanShutdownNotice(); });
			QTimer::singleShot(4000, &window, [&window] { window.StartAutoUpdateCheck(); });
			ret = app.exec();
		}
		engine.Shutdown();
	}

	QFile::remove(configDir + QStringLiteral("/session.running"));
	blog(LOG_INFO, "Meikou Live Studio exited normally");
	const QString installer = meikou::PendingInstaller();
	if (!installer.isEmpty() && !meikou::LaunchInstaller(installer))
		blog(LOG_WARNING, "Could not launch installer");
	meikou::ShutdownLogging();
	return ret;
}
