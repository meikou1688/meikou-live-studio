#include "MainWindow.hpp"
#include "Gpu.hpp"
#include "FlowLayout.hpp"
#include "RowButton.hpp"
#include "RowDrag.hpp"
#include "MediaControl.hpp"
#include "StoreEdition.hpp"
#include "MeetingDialog.hpp"
#include "VirtualCam.hpp"
#include "NdiRuntime.hpp"
#include "Projector.hpp"
#include "VideoEffects.hpp"
#include "VideoEffectsDialog.hpp"
#include "NdiSource.hpp"
#include "NetMedia.hpp"

#include "AudioMixer.hpp"
#include "Display.hpp"
#include "Log.hpp"
#include "OverlayDialog.hpp"
#include "PhoneDialog.hpp"
#include "PhoneLink.hpp"
#include "BackupCover.hpp"
#include "Platform.hpp"
#include "PropertiesDialog.hpp"
#include "FfmpegLog.hpp"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QButtonGroup>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QWindow>
#include <QScreen>
#include <QGuiApplication>
#include <QSpinBox>
#include <QSplitter>
#include <QSplitterHandle>
#include <QPolygonF>
#include <QPainter>
#include <QStandardPaths>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QTime>
#include <QTimer>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>

#include <util/platform.h>

#include <algorithm>

namespace meikou {

namespace {

QString Q(const std::string &s)
{
	return QString::fromUtf8(s.c_str());
}

std::string S(const QString &s)
{
	return s.toUtf8().toStdString();
}

struct PlatformPreset {
	const char *name;
	const char *server;
};

const PlatformPreset kPlatforms[] = {
	{"YouTube", "rtmp://a.rtmp.youtube.com/live2"},
	{"YouTube（RTMPS 加密）", "rtmps://a.rtmps.youtube.com:443/live2"},
	{"Facebook", "rtmps://live-api-s.facebook.com:443/rtmp/"},
	{"Twitch", "rtmp://live.twitch.tv/app"},
	{"SRT（自訂伺服器，網路不穩時較不易斷）", "srt://"},
	{"WebRTC／WHIP（自訂，超低延遲）", "https://"},
	{"自訂 RTMP／RTMPS", ""},
};

struct Fps {
	const char *name;
	int num, den;
};

const Fps kFps[] = {
	{"24", 24, 1}, {"25", 25, 1}, {"29.97", 30000, 1001}, {"30", 30, 1}, {"60", 60, 1},
};
constexpr int kFpsCount = (int)(sizeof(kFps) / sizeof(kFps[0]));

const char *kOverlayKeys = "QWERTYUIOP";

QString KindName(const std::string &kind)
{
	if (kind == "logo")
		return QStringLiteral("台標");
	if (kind == "lower")
		return QStringLiteral("姓名條");
	if (kind == "ticker")
		return QStringLiteral("跑馬燈");
	if (kind == "clock")
		return QStringLiteral("時鐘");
	if (kind == "text")
		return QStringLiteral("文字");
	return QStringLiteral("圖片");
}

QString FmtTime(uint64_t startNs)
{
	if (!startNs)
		return QStringLiteral("00:00:00");
	const qulonglong secs = (os_gettime_ns() - startNs) / 1000000000ULL;
	return QStringLiteral("%1:%2:%3")
		.arg(secs / 3600, 2, 10, QLatin1Char('0'))
		.arg((secs / 60) % 60, 2, 10, QLatin1Char('0'))
		.arg(secs % 60, 2, 10, QLatin1Char('0'));
}

QPushButton *BigButton(const QString &text, const QString &objName)
{
	auto *b = new QPushButton(text);
	b->setObjectName(objName);
	b->setMinimumHeight(36);
	b->setCursor(Qt::PointingHandCursor);
	return b;
}

// 播放控制圖示：用畫的，大小清楚、各平台一致
QIcon MediaIcon(const QString &kind)
{
	const int L = 16, dpr = 3;
	QPixmap pm(L * dpr, L * dpr);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	p.scale(dpr, dpr);
	p.setPen(Qt::NoPen);
	p.setBrush(Qt::white);
	if (kind == QLatin1String("play")) {
		QPolygonF tri;
		tri << QPointF(4, 2) << QPointF(14, 8) << QPointF(4, 14);
		p.drawPolygon(tri);
	} else if (kind == QLatin1String("pause")) {
		p.drawRoundedRect(QRectF(3, 2, 3.6, 12), 0.8, 0.8);
		p.drawRoundedRect(QRectF(9.4, 2, 3.6, 12), 0.8, 0.8);
	} else if (kind == QLatin1String("stop")) {
		p.drawRoundedRect(QRectF(3, 3, 10, 10), 1.2, 1.2);
	} else { // restart：逆時針箭頭
		QPen pen(Qt::white, 2.2, Qt::SolidLine, Qt::RoundCap);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		p.drawArc(QRectF(2.5, 2.5, 11, 11), 100 * 16, 290 * 16);
		p.setPen(Qt::NoPen);
		p.setBrush(Qt::white);
		QPolygonF head;
		head << QPointF(1.5, 1.0) << QPointF(7.8, 2.2) << QPointF(3.0, 6.8);
		p.drawPolygon(head);
	}
	p.end();
	pm.setDevicePixelRatio(dpr);
	return QIcon(pm);
}

// 推流目標的摘要按鈕：網址太長時每一行各自在中間用「…」省略（頭尾最能分辨是哪個平台）
class SummaryButton : public QPushButton {
public:
	using QPushButton::QPushButton;
	void SetFullText(const QString &text)
	{
		full_ = text;
		Elide();
	}

protected:
	void resizeEvent(QResizeEvent *e) override
	{
		QPushButton::resizeEvent(e);
		Elide();
	}

private:
	void Elide()
	{
		QStringList lines = full_.split(u'\n');
		for (QString &l : lines)
			l = fontMetrics().elidedText(l, Qt::ElideMiddle, std::max(40, width() - 26)); // 左右內距與邊線
		setText(lines.join(u'\n'));
	}
	QString full_;
};

// 清單（三條橫線）與表格（四格）排列的圖示
QIcon ViewIcon(bool grid)
{
	const int L = 16, dpr = 3;
	QPixmap pm(L * dpr, L * dpr);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	p.scale(dpr, dpr);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(230, 232, 236));
	if (grid) {
		for (int i = 0; i < 4; i++)
			p.drawRoundedRect(QRectF(2 + (i % 2) * 6.8, 2.5 + (i / 2) * 6, 5.4, 4.6), 1, 1);
	} else {
		for (int i = 0; i < 3; i++)
			p.drawRoundedRect(QRectF(2, 2.6 + i * 4.2, 12.2, 2.4), 1, 1);
	}
	p.end();
	pm.setDevicePixelRatio(dpr);
	return QIcon(pm);
}

// 右鍵選單的換順序（場景、訊號源、疊加共用）；已經在兩端時反灰
struct OrderActions {
	QAction *top, *up, *down, *bottom;
};
OrderActions AddOrderActions(QMenu &m, bool first, bool last)
{
	OrderActions a;
	a.top = m.addAction(QStringLiteral("移到最上層"));
	a.up = m.addAction(QStringLiteral("上一層"));
	a.down = m.addAction(QStringLiteral("下一層"));
	a.bottom = m.addAction(QStringLiteral("移到最下層"));
	a.top->setEnabled(!first);
	a.up->setEnabled(!first);
	a.down->setEnabled(!last);
	a.bottom->setEnabled(!last);
	return a;
}

// 依排列方式放進下一格：清單一列一項；表格一列兩項，左到右再往下
void AddCell(QGridLayout *layout, QWidget *w, bool grid)
{
	const int n = layout->count(), columns = grid ? 2 : 1;
	layout->addWidget(w, n / columns, n % columns, Qt::AlignTop);
}

void ClearCells(QGridLayout *layout, bool grid)
{
	while (QLayoutItem *it = layout->takeAt(0)) {
		delete it->widget();
		delete it;
	}
	layout->setColumnStretch(0, 1);
	layout->setColumnStretch(1, grid ? 1 : 0);
}

// 讓分頁內容跟著面板寬度等比例縮放：說明文字自動換行、按鈕與欄位可以變窄（不會被切掉）
void MakeShrinkable(QWidget *page)
{
	for (QLabel *l : page->findChildren<QLabel *>())
		if (!l->objectName().startsWith(QStringLiteral("media")))
			l->setWordWrap(true);
	for (QPushButton *b : page->findChildren<QPushButton *>()) {
		if (b->minimumWidth() == b->maximumWidth())
			continue; // 固定大小的按鈕不動
		// 有空間時顯示完整文字；空間不夠才縮小（最小 56 像素）
		QSizePolicy sp = b->sizePolicy();
		sp.setHorizontalPolicy(QSizePolicy::Preferred);
		b->setSizePolicy(sp);
		b->setMinimumWidth(56);
	}
	for (QComboBox *c : page->findChildren<QComboBox *>()) {
		c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		c->setMinimumContentsLength(6);
	}
	for (QAbstractSpinBox *sbx : page->findChildren<QAbstractSpinBox *>())
		sbx->setMinimumWidth(70);
	for (QLineEdit *e : page->findChildren<QLineEdit *>())
		e->setMinimumWidth(60);
}

void Repolish(QWidget *w)
{
	w->style()->unpolish(w);
	w->style()->polish(w);
	w->update();
}

// 狀態真的變了才重新套樣式（每秒都會呼叫，不要每次重畫）
void SetState(QWidget *w, const QString &state)
{
	if (w->property("state").toString() == state)
		return;
	w->setProperty("state", state);
	Repolish(w);
}

// 正在輸入文字或數字時，快捷鍵不要搶走按鍵（例如在金鑰欄按 Enter 不該切換畫面）
bool TypingFocus()
{
	QWidget *f = QApplication::focusWidget();
	if (!f)
		return false;
	if (qobject_cast<QLineEdit *>(f) || qobject_cast<QAbstractSpinBox *>(f))
		return true;
	if (auto *c = qobject_cast<QComboBox *>(f))
		return c->isEditable();
	return false;
}

} // namespace

MainWindow::MainWindow(Engine &engine, const QString &projectPath, QWidget *parent)
	: QMainWindow(parent),
	  engine_(engine),
	  projectPath_(projectPath)
{
	setWindowTitle(QStringLiteral("Meikou Live Studio ") + QString::fromUtf8(MEIKOU_VERSION));
	resize(1600, 940);

	// 手機攝影機：區網搜尋（UDP 47800）與 Tally（TCP 47801）
	phone_ = new PhoneLink(engine_, this);
	{
		QString phoneErr;
		phone_->Start(phoneErr);
	}

	auto *central = new QWidget;
	auto *root = new QVBoxLayout(central);
	root->setContentsMargins(0, 0, 0, 0);
	root->setSpacing(0);
	root->addWidget(BuildTopBar());

	// 上：預覽／播出；下：左半場景與訊號源、右半功能分頁（各一半，可拖曳分隔線調整）
	QWidget *monitorsW = BuildSwitcher();
	auto *tabs = new QTabWidget;
	tabs->setMinimumWidth(372); // 推流分頁的勾選框文字要放得下
	mixer_ = new AudioMixer(engine_);
	connect(mixer_, &AudioMixer::Changed, this, [this] { ScheduleSave(); });
	// 每個分頁都能捲動：螢幕較矮時不會被擠扁
	auto scrollable = [](QWidget *page) {
		MakeShrinkable(page);
		auto *sa = new QScrollArea;
		sa->setWidget(page);
		sa->setWidgetResizable(true);
		sa->setFrameShape(QFrame::NoFrame);
		sa->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		return sa;
	};
	tabs->addTab(scrollable(mixer_), QStringLiteral("混音台"));
	tabs->addTab(scrollable(BuildOutputTab()), QStringLiteral("推流／錄影"));
	tabs->addTab(scrollable(BuildOverlayTab()), QStringLiteral("疊加素材"));
	tabs->addTab(scrollable(BuildSourcesTab()), QStringLiteral("訊號源"));
	bottomSplit_ = new QSplitter(Qt::Horizontal);
	bottomSplit_->setObjectName(QStringLiteral("bottomSplit"));
	bottomSplit_->addWidget(rowsPanel_); // 場景與來源各自在清單裡捲動
	bottomSplit_->addWidget(tabs);
	bottomSplit_->setChildrenCollapsible(false);
	bottomSplit_->setStretchFactor(0, 1);
	bottomSplit_->setStretchFactor(1, 1);
	bottomSplit_->setSizes({800, 800});
	mainSplit_ = new QSplitter(Qt::Vertical);
	mainSplit_->setObjectName(QStringLiteral("mainSplit"));
	mainSplit_->addWidget(monitorsW);
	mainSplit_->addWidget(bottomSplit_);
	mainSplit_->setChildrenCollapsible(false);
	mainSplit_->setStretchFactor(0, 3);
	mainSplit_->setStretchFactor(1, 2);
	mainSplit_->setSizes({520, 420});
	monitorsW->setMinimumHeight(260);
	bottomSplit_->setMinimumHeight(300);
	root->addWidget(mainSplit_, 1);
	setCentralWidget(central);

	engine_.onOutputEvent = [this](int index, const std::string &kind, const std::string &message) {
		const QString k = Q(kind), m = Q(message);
		QMetaObject::invokeMethod(
			this, [this, index, k, m] { OnOutputEvent(index, k, m); }, Qt::QueuedConnection);
	};

	saveTimer_ = new QTimer(this);
	saveTimer_->setSingleShot(true);
	saveTimer_->setInterval(1500);
	connect(saveTimer_, &QTimer::timeout, this, &MainWindow::SaveProject);

	statsTimer_ = new QTimer(this);
	connect(statsTimer_, &QTimer::timeout, this, &MainWindow::UpdateStats);
	statsTimer_->start(1000);

	LoadSettings();
	QTimer::singleShot(1500, this, [this] { RefreshPageStreams(); });
	SetupShortcuts();
	RebuildBus();
	RebuildSourceList();
	mixer_->Rebuild();
	RebuildScenes();
	RebuildOverlayButtons();
	RebuildOverlayList();
	RebuildTargets();
	UpdateStats();
	connect(phone_, &PhoneLink::ClientsChanged, this, &MainWindow::UpdatePhoneButton);
	UpdatePhoneButton();
	if (QSettings().value("phone/remote", false).toBool())
		phone_->SetRemoteEnabled(true); // 上次有開外網連線
	phone_->RefreshRemotePorts();       // 內建 Tailscale 要轉送的埠
	backup_ = new BackupCover(engine_, QFileInfo(projectPath_).absolutePath(), this);
	connect(backup_, &BackupCover::Changed, this, &MainWindow::UpdatePhoneButton);
	backup_->SetSettings(BackupSettings::Load());

}

MainWindow::~MainWindow()
{
	engine_.onOutputEvent = nullptr;
}

// ---------------------------------------------------------------- 版面

QWidget *MainWindow::BuildTopBar()
{
	auto *bar = new QFrame;
	bar->setObjectName(QStringLiteral("topBar"));
	topBar_ = bar;
	auto *h = new QHBoxLayout(bar);
	h->setContentsMargins(14, 8, 14, 8);
	h->setSpacing(14);

	// 頂列放橫式字標（Meikou Live Studio）
	auto *logo = new QLabel;
	QPixmap pm(QStringLiteral(":/meikou/logo.png"));
	if (!pm.isNull()) {
		const qreal dpr = devicePixelRatioF();
		QPixmap scaled = pm.scaledToHeight((int)(38 * dpr), Qt::SmoothTransformation);
		scaled.setDevicePixelRatio(dpr);
		logo->setPixmap(scaled);
	} else {
		logo->setText(QStringLiteral("Meikou Live Studio"));
		logo->setObjectName(QStringLiteral("brand"));
	}
	h->addWidget(logo);
	h->addSpacing(16);

	liveLabel_ = new QLabel(QStringLiteral("● 未直播"));
	liveLabel_->setObjectName(QStringLiteral("pill"));
	recLabel_ = new QLabel(QStringLiteral("● 未錄影"));
	recLabel_->setObjectName(QStringLiteral("pill"));
	h->addWidget(liveLabel_);
	h->addWidget(recLabel_);
	h->addStretch(1);
	statsLabel_ = new QLabel;
	statsLabel_->setObjectName(QStringLiteral("stats"));
	h->addWidget(statsLabel_);
	// 查到新版時才出現
	updateBtn_ = new QPushButton;
	updateBtn_->setObjectName(QStringLiteral("accent"));
	updateBtn_->setVisible(false);
	connect(updateBtn_, &QPushButton::clicked, this, [this] { OpenUpdateDialog(true); });
	h->addWidget(updateBtn_);

	// 說明：更新歷程、檢查更新、問題報告、關於
	auto *helpBtn = new QPushButton(QStringLiteral("說明"));
	helpBtn->setObjectName(QStringLiteral("flat"));
	auto *help = new QMenu(helpBtn);
	help->addAction(QStringLiteral("更新歷程…"), this, [this] { ShowChangelogDialog(this); });
	if (!IsStoreEdition()) { // 商店版由 Microsoft Store 更新
		help->addAction(QStringLiteral("檢查更新…"), this, [this] { OpenUpdateDialog(false); });
		QAction *autoCheck = help->addAction(QStringLiteral("啟動時自動檢查更新"));
		autoCheck->setCheckable(true);
		autoCheck->setChecked(QSettings().value("update/autoCheck", true).toBool());
		connect(autoCheck, &QAction::toggled, this,
			[](bool on) { QSettings().setValue("update/autoCheck", on); });
	}
	help->addSeparator();
	help->addAction(QStringLiteral("匯出問題報告…"), this, [this] { ExportReport(); });
	help->addAction(QStringLiteral("開啟紀錄資料夾"), this, [] {
		QFileInfo fi(Q(CurrentLogPath()));
		QDesktopServices::openUrl(QUrl::fromLocalFile(ShellPath(fi.absolutePath())));
	});
	help->addSeparator();
	help->addAction(QStringLiteral("關於 Meikou Live Studio"), this, [this] { ShowAboutDialog(this); });
	helpBtn->setMenu(help);

	// 版面：調整好分隔線與視窗大小後鎖定，之後每次開啟都一樣
	layoutBtn_ = new QPushButton;
	layoutBtn_->setObjectName(QStringLiteral("flat"));
	auto *layoutMenu = new QMenu(layoutBtn_);
	lockAction_ = layoutMenu->addAction(QStringLiteral("鎖定版面（記住目前視窗大小、位置與各區比例）"));
	lockAction_->setCheckable(true);
	connect(lockAction_, &QAction::toggled, this, [this](bool on) { SetLayoutLocked(on, true); });
	resetLayoutAction_ = layoutMenu->addAction(QStringLiteral("恢復預設版面"), this, [this] {
		mainSplit_->setSizes({520, 420});
		bottomSplit_->setSizes({800, 800});
		rowsSplit_->setSizes({320, 480});
	});
	layoutBtn_->setMenu(layoutMenu);
	// 畫面輸出：播出畫面全螢幕到其他螢幕（現場大螢幕），或開成獨立視窗
	auto *outBtn = new QPushButton(QStringLiteral("畫面輸出"));
	outBtn->setObjectName(QStringLiteral("flat"));
	outBtn->setToolTip(QStringLiteral("把播出畫面全螢幕送到其他螢幕或投影機，或開成獨立視窗"));
	auto *outMenu = new QMenu(outBtn);
	connect(outMenu, &QMenu::aboutToShow, this, [this, outMenu] {
		outMenu->clear();
		outMenu->addSection(QStringLiteral("播出畫面全螢幕"));
		const auto screens = QGuiApplication::screens();
		for (int i = 0; i < screens.size(); i++) {
			QScreen *sc = screens[i];
			const QRect g = sc->geometry();
			const bool here = windowHandle() && windowHandle()->screen() == sc;
			QAction *a = outMenu->addAction(QStringLiteral("螢幕 %1：%2（%3×%4）%5")
								.arg(i + 1)
								.arg(sc->name())
								.arg((int)(g.width() * sc->devicePixelRatio()))
								.arg((int)(g.height() * sc->devicePixelRatio()))
								.arg(here ? QStringLiteral("　← 導播視窗所在") : QString()));
			connect(a, &QAction::triggered, this, [this, sc] { OpenProjector(sc); });
		}
		outMenu->addSeparator();
		outMenu->addAction(QStringLiteral("播出畫面獨立視窗"), this, [this] { OpenProjector(nullptr); });
		QAction *closeAll = outMenu->addAction(QStringLiteral("關閉所有畫面輸出（%1）").arg(ProjectorCount()),
						       this, [this] { CloseProjectors(); });
		closeAll->setEnabled(ProjectorCount() > 0);
	});
	outBtn->setMenu(outMenu);
	h->addWidget(outBtn);

	// 會議模式：把播出畫面帶進 Zoom、Meet、WebEx、Teams
	auto *meetBtn = new QPushButton(QStringLiteral("會議模式"));
	meetBtn->setObjectName(QStringLiteral("flat"));
	meetBtn->setToolTip(QStringLiteral("把播出畫面與聲音當成攝影機、麥克風，帶進 Zoom、Google Meet、WebEx、Teams"));
	connect(meetBtn, &QPushButton::clicked, this, [this] { OpenMeetingDialog(); });
	h->addWidget(meetBtn);

	phoneBtn_ = new QPushButton(QStringLiteral("手機攝影機"));
	phoneBtn_->setObjectName(QStringLiteral("flat"));
	phoneBtn_->setToolTip(QStringLiteral("用 Meikou Live Mobile 當無線攝影機：QR Code、連線狀態、Tally、外網連線"));
	connect(phoneBtn_, &QPushButton::clicked, this, [this] { ShowPhoneDialog(); });
	h->addWidget(phoneBtn_);
	h->addWidget(layoutBtn_);
	h->addWidget(helpBtn);
	clockLabel_ = new QLabel;
	clockLabel_->setObjectName(QStringLiteral("clock"));
	h->addWidget(clockLabel_);
	return bar;
}

QWidget *MainWindow::BuildSwitcher()
{
	auto *w = new QWidget;
	auto *v = new QVBoxLayout(w);
	v->setContentsMargins(10, 10, 10, 10);
	v->setSpacing(10);

	// 預覽 ｜ 轉場 ｜ 播出
	auto *monitors = new QHBoxLayout;
	monitors->setSpacing(10);

	auto *pvwBox = new QVBoxLayout;
	auto *pvwTitle = new QLabel(
		QStringLiteral("預覽 PVW　<span style='color:#8a90a0'>點選後拖曳移動、拖四個角縮放、右鍵更多選項</span>"));
	pvwTitle->setObjectName(QStringLiteral("pvwTitle"));
	pvwDisplay_ = new Display(engine_, Display::Mode::Preview);
	pvwDisplay_->onOverlayChanged = [this] { ScheduleSave(); };
	pvwDisplay_->onSelectionChanged = [this] { RefreshBusState(); };
	pvwDisplay_->onLayersChanged = [this] {
		rowSig_.clear();
		RefreshBusState();
		ScheduleSave();
	};
	auto *pvwFrame = new QFrame;
	pvwFrame->setObjectName(QStringLiteral("pvwFrame"));
	auto *pf = new QVBoxLayout(pvwFrame);
	pf->setContentsMargins(3, 3, 3, 3);
	pf->addWidget(pvwDisplay_);
	pvwBox->addWidget(pvwTitle);
	pvwBox->addWidget(pvwFrame, 1);

	auto *mid = new QVBoxLayout;
	mid->setSpacing(8);
	mid->addStretch(1);
	cutButton_ = BigButton(QStringLiteral("送出 CUT"), QStringLiteral("cut"));
	autoButton_ = BigButton(QStringLiteral("送出 AUTO"), QStringLiteral("take"));
	cutButton_->setToolTip(QStringLiteral("直接切換（Enter）。按一次送出，再按一次撤回到預覽"));
	autoButton_->setToolTip(QStringLiteral("轉場切換（空白鍵）。按一次送出，再按一次撤回到預覽"));
	connect(cutButton_, &QPushButton::clicked, this, &MainWindow::DoCut);
	connect(autoButton_, &QPushButton::clicked, this, &MainWindow::DoAuto);
	transitionBox_ = new QComboBox;
	for (const auto &t : engine_.TransitionTypes())
		transitionBox_->addItem(Q(t.name), Q(t.id));
	transitionBox_->setCurrentIndex(std::max(0, transitionBox_->findData(Q(engine_.TransitionType()))));
	connect(transitionBox_, &QComboBox::activated, this, [this](int) {
		engine_.SetTransitionType(S(transitionBox_->currentData().toString()));
		ScheduleSave();
	});
	durationBox_ = new QSpinBox;
	durationBox_->setRange(0, 5000);
	durationBox_->setSingleStep(100);
	durationBox_->setSuffix(QStringLiteral(" ms"));
	durationBox_->setValue(engine_.TransitionDuration());
	connect(durationBox_, &QSpinBox::valueChanged, this, [this](int value) {
		engine_.SetTransitionDuration(value);
		ScheduleSave();
	});
	mid->addWidget(cutButton_);
	mid->addWidget(autoButton_);
	mid->addWidget(new QLabel(QStringLiteral("轉場")));
	mid->addWidget(transitionBox_);
	mid->addWidget(durationBox_);
	mid->addStretch(1);
	auto *midW = new QWidget;
	midW->setLayout(mid);
	midW->setFixedWidth(132); // 「送出 AUTO／撤回 AUTO」要放得下

	auto *pgmBox = new QVBoxLayout;
	auto *pgmTitle = new QLabel(QStringLiteral("播出 PGM"));
	pgmTitle->setObjectName(QStringLiteral("pgmTitle"));
	pgmDisplay_ = new Display(engine_, Display::Mode::Program);
	auto *pgmFrame = new QFrame;
	pgmFrame->setObjectName(QStringLiteral("pgmFrame"));
	auto *gf = new QVBoxLayout(pgmFrame);
	gf->setContentsMargins(3, 3, 3, 3);
	gf->addWidget(pgmDisplay_);
	pgmBox->addWidget(pgmTitle);
	pgmBox->addWidget(pgmFrame, 1);

	monitors->addLayout(pvwBox, 1);
	monitors->addWidget(midW);
	monitors->addLayout(pgmBox, 1);
	v->addLayout(monitors, 1);

	// 下方左半：場景、來源兩個大區塊並排，各自可以選清單或兩欄表格（右半是功能分頁，由建構子組合）
	rowsPanel_ = new QWidget;
	rowsPanel_->setMinimumWidth(544);
	auto *rv = new QVBoxLayout(rowsPanel_);
	rv->setContentsMargins(10, 4, 6, 10);
	rowsSplit_ = new QSplitter(Qt::Horizontal);
	rowsSplit_->setObjectName(QStringLiteral("rowsSplit"));
	rowsSplit_->setChildrenCollapsible(false);
	rv->addWidget(rowsSplit_);

	// 場景：點一下放到預覽並成為「目前場景」，來源區塊只顯示這個場景的內容
	auto *sceneGroup = new QGroupBox(QStringLiteral("場景　F1–F12"));
	auto *sceneOuter = new QVBoxLayout(sceneGroup);
	// 可以捲動的按鈕清單（場景與來源共用）
	auto rowArea = [](const QString &name, QVBoxLayout *&inner) {
		auto *sa = new QScrollArea;
		sa->setObjectName(name);
		sa->setProperty("rows", true);
		sa->setWidgetResizable(true);
		sa->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		auto *w = new QWidget;
		w->setObjectName(QStringLiteral("rowInner"));
		inner = new QVBoxLayout(w);
		inner->setContentsMargins(5, 5, 5, 5);
		inner->setSpacing(4);
		sa->setWidget(w);
		return sa;
	};
	auto section = [](QVBoxLayout *inner, const QString &title) {
		if (!title.isEmpty()) {
			auto *head = new QLabel(title);
			head->setObjectName(QStringLiteral("rowHead"));
			inner->addWidget(head);
		}
		auto *rows = new QGridLayout;
		rows->setSpacing(4);
		inner->addLayout(rows);
		return rows;
	};
	sceneGrid_ = QSettings().value("ui/sceneGrid", false).toBool();
	sourceGrid_ = QSettings().value("ui/sourceGrid", false).toBool();
	QVBoxLayout *sceneInner = nullptr;
	auto *sceneScroll = rowArea(QStringLiteral("sceneScroll"), sceneInner);
	sceneScroll->setMinimumWidth(238); // 兩欄按鍵加捲軸
	sceneLayout_ = section(sceneInner, QString());
	sceneDrag_ = new RowDrag(sceneScroll, {sceneLayout_}, [this] { return sceneGrid_; },
				 [this](QPushButton *b, int, int index) { DropScene(b, index); });
	sceneInner->addStretch(1);
	sceneOuter->addWidget(sceneScroll, 1);
	auto *newScene = new QPushButton(QStringLiteral("＋ 新增場景"));
	newScene->setFixedSize(112, 26); // 工具按鈕統一大小
	newScene->setObjectName(QStringLiteral("accent"));
	connect(newScene, &QPushButton::clicked, this, &MainWindow::NewScene);
	auto *sceneTools = new FlowLayout(nullptr, 6, 4);
	sceneTools->addWidget(newScene);
	sceneTools->addWidget(BuildViewSwitch(true));
	sceneOuter->addLayout(sceneTools);
	rowsSplit_->addWidget(sceneGroup);

	// 來源：目前場景的訊號源在上、疊加在下，同一個清單一起捲動
	busGroup_ = new QGroupBox;
	busGroup_->setMinimumWidth(262); // 場景名稱再長也不會把欄位撐寬
	auto *busOuter = new QVBoxLayout(busGroup_);
	QVBoxLayout *sourceInner = nullptr;
	auto *busScroll = rowArea(QStringLiteral("rowScroll"), sourceInner);
	busLayout_ = section(sourceInner, QStringLiteral("訊號源　1–9"));
	ovlLayout_ = section(sourceInner, QStringLiteral("疊加 OVL　QWERTY"));
	layerDrag_ = new RowDrag(busScroll, {busLayout_, ovlLayout_}, [this] { return sourceGrid_; },
				 [this](QPushButton *b, int section, int index) { DropLayer(b, section, index); });
	sourceInner->addStretch(1);
	busOuter->addWidget(busScroll, 1);
	auto *tools = new FlowLayout(nullptr, 6, 4); // 欄位變窄時按鈕自動換行
	busOuter->addLayout(tools);

	auto *addSrc = new QPushButton(QStringLiteral("＋ 新增訊號源"));
	addSrc->setFixedSize(112, 26);
	addSrc->setObjectName(QStringLiteral("accent"));
	auto *menu = new QMenu(addSrc);
	struct Item {
		const char *label;
		const char *kind;
	};
	const Item items[] = {
		{"攝影機／擷取卡／導播機 USB", "camera"},
		{"螢幕擷取", "screen"},
		{"視窗擷取", "window"},
		{"遊戲擷取", "game"},
		{"網路影片（RTMP／SRT／RTSP／HLS／網址）", "url"},
		{"手機攝影機（Meikou Live Mobile）", "phone"},
		{"NDI 訊號源（區網）", "ndi"},
		{"影片／音樂檔案", "media"},
		{"圖片", "image"},
		{"純色", "color"},
		{"文字", "text"},
		{"麥克風／音訊介面", "mic"},
		{"系統聲音（桌面音訊）", "desktop"},
		{"指定程式的聲音", "app"},
	};
	for (const auto &it : items) {
		const QString kind = QString::fromLatin1(it.kind);
		if (kind == QLatin1String("game") && platform::kGame == nullptr)
			continue;
		QAction *a = menu->addAction(QString::fromUtf8(it.label));
		connect(a, &QAction::triggered, this, [this, kind] { AddSourceOfType(kind); });
	}
	addSrc->setMenu(menu);
	tools->addWidget(addSrc);

	auto *addOvl = new QPushButton(QStringLiteral("＋ 新增疊加"));
	addOvl->setFixedSize(112, 26);
	addOvl->setObjectName(QStringLiteral("accent"));
	auto *ovlMenu = new QMenu(addOvl);
	const char *kinds[][2] = {{"台標", "logo"}, {"姓名條", "lower"}, {"跑馬燈", "ticker"},
				  {"時鐘", "clock"}, {"圖片", "image"},   {"文字", "text"}};
	for (const auto &k : kinds) {
		const QString kind = QString::fromLatin1(k[1]);
		ovlMenu->addAction(QString::fromUtf8(k[0]), this, [this, kind] { AddOverlayOfKind(kind); });
	}
	addOvl->setMenu(ovlMenu);
	tools->addWidget(addOvl);

	// 加入既有：其他場景用過的訊號源與疊加
	auto *addExisting = new QPushButton(QStringLiteral("＋ 加入既有"));
	addExisting->setFixedSize(112, 26);
	addExisting->setToolTip(QStringLiteral("把其他場景用過的訊號源或疊加素材加進目前場景"));
	auto *existMenu = new QMenu(addExisting);
	connect(existMenu, &QMenu::aboutToShow, this, [this, existMenu] {
		existMenu->clear();
		const auto layers = engine_.SceneLayers(CurrentScene());
		auto inScene = [&layers](const std::string &uid) {
			return std::any_of(layers.begin(), layers.end(), [&uid](const LayerInfo &l) { return l.uid == uid; });
		};
		auto none = [existMenu](const QString &text) { existMenu->addAction(text)->setEnabled(false); };
		existMenu->addSection(QStringLiteral("訊號源"));
		int n = 0;
		for (Input *in : engine_.VideoInputs()) {
			if (inScene(in->uid))
				continue;
			const std::string uid = in->uid;
			existMenu->addAction(Q(in->name), this, [this, uid] { ComposeSource(uid); });
			n++;
		}
		if (n == 0)
			none(QStringLiteral("（沒有其他訊號源）"));
		existMenu->addSection(QStringLiteral("疊加 OVL"));
		n = 0;
		for (const auto &ov : engine_.Overlays()) {
			if (inScene(ov->uid))
				continue;
			const std::string uid = ov->uid;
			existMenu->addAction(Q(ov->name), this, [this, uid] { AddOverlayToCurrentScene(uid); });
			n++;
		}
		if (n == 0)
			none(QStringLiteral("（沒有其他疊加素材）"));
	});
	addExisting->setMenu(existMenu);
	tools->addWidget(addExisting);
	tools->addWidget(BuildViewSwitch(false));

	rowsSplit_->addWidget(busGroup_);
	rowsSplit_->setStretchFactor(0, 2);
	rowsSplit_->setStretchFactor(1, 3);
	rowsSplit_->setSizes({320, 480});
	return w;
}

QWidget *MainWindow::BuildViewSwitch(bool scenes)
{
	auto *w = new QWidget;
	auto *h = new QHBoxLayout(w);
	h->setContentsMargins(0, 0, 0, 0);
	h->setSpacing(2);
	auto *group = new QButtonGroup(w);
	for (const bool grid : {false, true}) {
		auto *b = new QPushButton;
		b->setObjectName(QStringLiteral("viewBtn"));
		b->setProperty("scenes", scenes);
		b->setProperty("grid", grid);
		b->setIcon(ViewIcon(grid));
		b->setIconSize(QSize(16, 16));
		b->setFixedSize(27, 26);
		b->setCheckable(true);
		b->setChecked(grid == (scenes ? sceneGrid_ : sourceGrid_));
		b->setFocusPolicy(Qt::NoFocus);
		const QString tip = grid ? QStringLiteral("表格排列：兩欄，由左到右再往下") : QStringLiteral("清單排列：一列一項，由上往下");
		b->setToolTip(tip);
		b->setAccessibleName(tip);
		connect(b, &QPushButton::clicked, this, [this, scenes, grid] { SetGridView(scenes, grid); });
		group->addButton(b);
		h->addWidget(b);
	}
	w->setFixedSize(56, 26);
	return w;
}

void MainWindow::SetGridView(bool scenes, bool grid)
{
	bool &view = scenes ? sceneGrid_ : sourceGrid_;
	if (view == grid)
		return;
	view = grid;
	QSettings().setValue(scenes ? "ui/sceneGrid" : "ui/sourceGrid", grid);
	if (scenes)
		RebuildScenes();
	else
		RebuildBus();
}

std::string MainWindow::ButtonColor(const std::string &uid)
{
	if (const Input *in = engine_.FindInput(uid))
		return in->buttonColor;
	if (const Overlay *ov = engine_.FindOverlay(uid))
		return ov->buttonColor;
	return std::string();
}

void MainWindow::SetButtonColor(const std::string &uid, const std::string &color)
{
	if (Input *in = engine_.FindInput(uid))
		in->buttonColor = color;
	else if (Overlay *ov = engine_.FindOverlay(uid))
		ov->buttonColor = color;
	RefreshBusState();
	ScheduleSave();
}

// 按鍵顏色只是按鈕的底色，播出（紅）與預覽（綠）一樣看外框和燈號。
// 顏色跟著訊號源走：同一個訊號源在每個場景都是同一個顏色。
void MainWindow::AddColorMenu(QMenu &menu, const std::string &uid)
{
	struct Preset {
		const char *name;
		const char *hex;
	};
	static const Preset presets[] = {{"藍", "#2563a8"},   {"青", "#0f7285"},   {"紫", "#6b3fa0"}, {"桃紅", "#a8326b"},
					 {"橘", "#b45a14"}, {"土黃", "#8a6d10"}, {"棕", "#6d4630"}, {"灰", "#5a6072"}};
	const QString current = Q(ButtonColor(uid));
	auto apply = [this, uid](const std::string &color) {
		QTimer::singleShot(0, this, [this, uid, color] { SetButtonColor(uid, color); });
	};
	QMenu *sub = menu.addMenu(QStringLiteral("按鍵顏色"));
	auto add = [&](const QString &name, const QString &hex) {
		QPixmap pm(32, 32);
		pm.fill(Qt::transparent);
		QPainter p(&pm);
		p.setRenderHint(QPainter::Antialiasing);
		p.setPen(QPen(QColor(150, 156, 170), 2));
		p.setBrush(hex.isEmpty() ? QColor(42, 45, 56) : QColor(hex));
		p.drawRoundedRect(QRectF(3, 3, 26, 26), 6, 6);
		p.end();
		QAction *a = sub->addAction(QIcon(pm), name + (hex == current ? QStringLiteral("　✓") : QString()));
		connect(a, &QAction::triggered, this, [apply, hex] { apply(S(hex)); });
	};
	add(QStringLiteral("預設"), QString());
	sub->addSeparator();
	for (const Preset &pr : presets)
		add(QString::fromUtf8(pr.name), QString::fromLatin1(pr.hex));
	sub->addSeparator();
	QAction *custom = sub->addAction(QStringLiteral("自訂顏色…"));
	connect(custom, &QAction::triggered, this, [this, uid, current] {
		QTimer::singleShot(0, this, [this, uid, current] {
			const QColor c = QColorDialog::getColor(current.isEmpty() ? QColor(37, 99, 168) : QColor(current), this,
								QStringLiteral("按鍵顏色"));
			if (c.isValid())
				SetButtonColor(uid, S(c.name()));
		});
	});
}

QWidget *MainWindow::BuildSourcesTab()
{
	auto *w = new QWidget;
	auto *v = new QVBoxLayout(w);
	sourceList_ = new QListWidget;
	v->addWidget(new QLabel(QStringLiteral("素材庫：所有訊號源（影像與音訊）。雙擊開啟設定；「加入目前場景」放進正在編輯的場景。")));
	v->addWidget(sourceList_, 1);
	connect(sourceList_, &QListWidget::itemDoubleClicked, this,
		[this](QListWidgetItem *it) { EditSource(S(it->data(Qt::UserRole).toString())); });
	auto *row = new QGridLayout; // 兩排兩個：面板變窄時按鈕不會擠到看不見
	row->setSpacing(6);
	auto *props = new QPushButton(QStringLiteral("設定"));
	auto *rename = new QPushButton(QStringLiteral("重新命名"));
	auto *remove = new QPushButton(QStringLiteral("刪除"));
	auto *toScene = new QPushButton(QStringLiteral("加入目前場景"));
	toScene->setObjectName(QStringLiteral("accent"));
	row->addWidget(toScene, 0, 0);
	row->addWidget(props, 0, 1);
	row->addWidget(rename, 1, 0);
	row->addWidget(remove, 1, 1);
	v->addLayout(row);
	auto current = [this] {
		auto *it = sourceList_->currentItem();
		return it ? S(it->data(Qt::UserRole).toString()) : std::string();
	};
	connect(toScene, &QPushButton::clicked, this, [this, current] { ComposeSource(current()); });
	connect(props, &QPushButton::clicked, this, [this, current] { EditSource(current()); });
	connect(rename, &QPushButton::clicked, this, [this, current] { RenameSource(current()); });
	connect(remove, &QPushButton::clicked, this, [this, current] { RemoveSource(current()); });
	return w;
}

QWidget *MainWindow::BuildOverlayTab()
{
	auto *w = new QWidget;
	auto *v = new QVBoxLayout(w);
	auto *grid = new QGridLayout;
	const char *kinds[][2] = {{"台標", "logo"},  {"姓名條", "lower"}, {"跑馬燈", "ticker"},
				  {"時鐘", "clock"}, {"圖片", "image"},   {"文字", "text"}};
	for (int i = 0; i < 6; i++) {
		auto *b = new QPushButton(QStringLiteral("＋ ") + QString::fromUtf8(kinds[i][0]));
		const QString kind = QString::fromLatin1(kinds[i][1]);
		connect(b, &QPushButton::clicked, this, [this, kind] { AddOverlayOfKind(kind); });
		grid->addWidget(b, i / 3, i % 3);
	}
	v->addLayout(grid);
	overlayList_ = new QListWidget;
	v->addWidget(new QLabel(QStringLiteral("素材庫：雙擊開啟設計視窗（版型、配色、字級）；「加入目前場景」放進正在編輯的場景，再到預覽畫面拖曳、縮放。")));
	v->addWidget(overlayList_, 1);
	connect(overlayList_, &QListWidget::itemDoubleClicked, this,
		[this](QListWidgetItem *it) { EditOverlay(S(it->data(Qt::UserRole).toString())); });
	connect(overlayList_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *it, QListWidgetItem *) {
		engine_.SetSelectedOverlay(it ? S(it->data(Qt::UserRole).toString()) : std::string());
	});
	auto *row = new QHBoxLayout;
	auto *edit = new QPushButton(QStringLiteral("編輯"));
	auto *reset = new QPushButton(QStringLiteral("加入目前場景"));
	reset->setObjectName(QStringLiteral("accent"));
	auto *remove = new QPushButton(QStringLiteral("刪除"));
	row->addWidget(reset);
	row->addWidget(edit);
	row->addWidget(remove);
	v->addLayout(row);
	auto current = [this] {
		auto *it = overlayList_->currentItem();
		return it ? S(it->data(Qt::UserRole).toString()) : std::string();
	};
	connect(edit, &QPushButton::clicked, this, [this, current] { EditOverlay(current()); });
	connect(reset, &QPushButton::clicked, this, [this, current] { AddOverlayToCurrentScene(current()); });
	connect(remove, &QPushButton::clicked, this, [this, current] {
		const std::string uid = current();
		if (uid.empty())
			return;
		engine_.RemoveOverlay(uid);
		RebuildOverlayButtons();
		RebuildOverlayList();
		ScheduleSave();
	});
	return w;
}

QWidget *MainWindow::BuildOutputTab()
{
	auto *w = new QWidget;
	auto *v = new QVBoxLayout(w);

	auto *tg = new QGroupBox(QStringLiteral("推流目標（可同時推多個平台，只編碼一次）"));
	auto *tv = new QVBoxLayout(tg);
	targetBox_ = new QWidget;
	targetLayout_ = new QVBoxLayout(targetBox_);
	targetLayout_->setContentsMargins(0, 0, 0, 0);
	targetLayout_->setSpacing(8);
	tv->addWidget(targetBox_);
	auto *trow = new QHBoxLayout;
	auto *addT = new QPushButton(QStringLiteral("＋ 新增目標"));
	trow->addWidget(addT);
	trow->addStretch(1);
	tv->addLayout(trow);
	connect(addT, &QPushButton::clicked, this, [this] {
		if (engine_.Streaming())
			return;
		Target t;
		t.name = kPlatforms[0].name;
		t.server = kPlatforms[0].server;
		engine_.Targets().push_back(t);
		RebuildTargets();
		ScheduleSave();
	});
	v->addWidget(tg);

	auto *eg = new QGroupBox(QStringLiteral("輸出設定（1920×1080）"));
	auto *ef = new QFormLayout(eg);
	encoderBox_ = new QComboBox;
	for (const auto &e : engine_.VideoEncoders())
		encoderBox_->addItem(Q(e.name), Q(e.id));
	bitrateBox_ = new QSpinBox;
	bitrateBox_->setRange(1000, 20000);
	bitrateBox_->setSingleStep(500);
	bitrateBox_->setSuffix(QStringLiteral(" kbps"));
	bitrateBox_->setValue(6000);
	bitrateBox_->setToolTip(
		QStringLiteral("1080p30 建議 4500–6000；1080p60 建議 6000–9000。網路上傳速度至少要碼率的 1.5 倍。"));
	fpsBox_ = new QComboBox;
	for (const auto &f : kFps)
		fpsBox_->addItem(QString::fromLatin1(f.name) + QStringLiteral(" fps"));
	connect(fpsBox_, &QComboBox::activated, this, [this](int) { ApplyFps(); });
	codecBox_ = new QComboBox;
	codecBox_->addItem(QStringLiteral("H.264（所有平台）"), QStringLiteral("h264"));
	if (!engine_.EncoderForCodec("obs_x264", "hevc").empty())
		codecBox_->addItem(QStringLiteral("H.265（只推 YouTube 時）"), QStringLiteral("hevc"));
	if (!engine_.EncoderForCodec("obs_x264", "av1").empty())
		codecBox_->addItem(QStringLiteral("AV1（只推 YouTube 時）"), QStringLiteral("av1"));
	codecBox_->setToolTip(QStringLiteral("同樣的流量，H.265、AV1 的畫質比 H.264 好，也可以把碼率調低來省流量。\n"
					     "Facebook、Twitch 只收 H.264：勾選的目標只要有一個不是 YouTube，就會自動改用 H.264。\n"
					     "只列出這台電腦的顯示卡能編的格式。第一次使用請先用不公開直播試一次。"));
	lowLatencyBox_ = new QCheckBox(QStringLiteral("低延遲（畫面早零點幾秒，但比較糊）"));
	lowLatencyBox_->setChecked(false);
	lowLatencyBox_->setToolTip(QStringLiteral("關閉時畫質優先：同樣的流量畫面比較清楚，錄影也是。\n"
						  "YouTube、Facebook 本來就會晚好幾秒，開啟幾乎感覺不到差別。\n"
						  "WebRTC（WHIP）一定要低延遲，推流時會自動套用。"));
	dynBitrateBox_ = new QCheckBox(QStringLiteral("網路變慢時自動降碼率（建議開啟）"));
	dynBitrateBox_->setChecked(true);
	dynBitrateBox_->setToolTip(QStringLiteral("上傳速度跟不上時先降低碼率，畫面會糊一點但不會一直掉格；網路恢復後自動升回來。\n"
						  "只對 RTMP／RTMPS 有效。錄影和推流共用同一份編碼，降碼率時錄影檔的畫質也會跟著降。"));
	delayBox_ = new QSpinBox;
	delayBox_->setRange(0, 600);
	delayBox_->setSuffix(QStringLiteral(" 秒"));
	delayBox_->setSpecialValueText(QStringLiteral("不延遲"));
	delayBox_->setToolTip(QStringLiteral("觀眾看到的畫面會晚幾秒，現場出狀況時來得及切走；斷線重連時延遲會保留。\n"
					     "WebRTC（WHIP）不支援延遲。開始推流後不能更改。"));
	ef->addRow(QStringLiteral("編碼器"), encoderBox_);
	ef->addRow(QStringLiteral("推流格式"), codecBox_);
	ef->addRow(QStringLiteral("視訊碼率"), bitrateBox_);
	ef->addRow(QStringLiteral("幀率"), fpsBox_);
	{
		// 畫面引擎用的顯示卡（Windows 有兩張以上時才顯示；換了要重開程式）
		const auto adapters = gpu::List();
		if (adapters.size() > 1) {
			auto *gpuBox = new QComboBox;
			gpuBox->setObjectName(QStringLiteral("gpuBox"));
			gpuBox->addItem(QStringLiteral("自動（獨立顯示卡優先）"), -1);
			for (const auto &a : adapters)
				if (!a.software)
					gpuBox->addItem(QString::fromStdString(a.name), (int)a.index);
			QSettings st;
			const int cur = gpuBox->findData(st.value("video/adapter", -1).toInt());
			gpuBox->setCurrentIndex(cur >= 0 ? cur : 0);
			gpuBox->setToolTip(QStringLiteral("筆電通常有內顯和獨立顯示卡，用獨立顯示卡畫面比較順、轉場也不會出錯。\n"
							  "目前使用：%1。變更後重新開啟程式才會生效。")
						   .arg(QString::fromStdString([&] {
							   for (const auto &a : adapters)
								   if (a.index == engine_.Adapter())
									   return a.name;
							   return std::string("—");
						   }())));
			connect(gpuBox, &QComboBox::activated, this, [this, gpuBox](int) {
				QSettings st;
				st.setValue("video/adapter", gpuBox->currentData().toInt());
				QMessageBox::information(this, QStringLiteral("顯示卡"),
							 QStringLiteral("已儲存。重新開啟 Meikou Live Studio 後就會使用新的顯示卡。"));
			});
			ef->addRow(QStringLiteral("顯示卡"), gpuBox);
		}
	}
	ef->addRow(QString(), lowLatencyBox_);
	ef->addRow(QString(), dynBitrateBox_);
	ef->addRow(QStringLiteral("推流延遲"), delayBox_);
	v->addWidget(eg);

	auto *btns = new QHBoxLayout;
	streamButton_ = BigButton(QStringLiteral("開始推流"), QStringLiteral("stream"));
	recordButton_ = BigButton(QStringLiteral("開始錄影"), QStringLiteral("record"));
	connect(streamButton_, &QPushButton::clicked, this, &MainWindow::ToggleStream);
	connect(recordButton_, &QPushButton::clicked, this, &MainWindow::ToggleRecord);
	btns->addWidget(streamButton_);
	btns->addWidget(recordButton_);
	v->addLayout(btns);
	outputStatus_ = new QLabel(QStringLiteral("未推流"));
	outputStatus_->setWordWrap(true);
	v->addWidget(outputStatus_);
	auto *recDir = new QPushButton(QStringLiteral("開啟錄影資料夾"));
	connect(recDir, &QPushButton::clicked, this, [] {
		const QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) +
				    QStringLiteral("/Meikou Live Studio");
		QDir().mkpath(dir);
		QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
	});
	v->addWidget(recDir);

	auto *ng = new QGroupBox(QStringLiteral("NDI 輸出（把播出畫面送到區網）"));
	auto *nf = new QFormLayout(ng);
	ndiOutBox_ = new QCheckBox(QStringLiteral("開啟 NDI 輸出"));
	ndiOutBox_->setToolTip(QStringLiteral("同一個區域網路裡的 OBS、vMix、NDI Studio Monitor 等軟體，"
					      "可以直接收到這台導播機的播出畫面與聲音。"));
	ndiNameEdit_ = new QLineEdit;
	ndiNameEdit_->setPlaceholderText(QStringLiteral("Meikou Live Studio"));
	ndiNameEdit_->setMaxLength(60);
	ndiStatus_ = new QLabel;
	ndiStatus_->setWordWrap(true);
	auto *ndiGet = new QPushButton(QStringLiteral("下載 NDI Runtime（官方免費）"));
	ndiGet->setToolTip(QStringLiteral("NDI 需要先安裝官方的 NDI Runtime，裝好後重新開啟程式"));
	connect(ndiGet, &QPushButton::clicked, this,
		[] { QDesktopServices::openUrl(QUrl(QString::fromLatin1(ndi::kRuntimeUrl))); });
	ndiGet->setVisible(!ndi::Available());
	nf->addRow(QString(), ndiOutBox_);
	nf->addRow(QStringLiteral("NDI 名稱"), ndiNameEdit_);
	nf->addRow(ndiStatus_);
	nf->addRow(ndiGet);
	connect(ndiOutBox_, &QCheckBox::toggled, this, [this](bool) {
		ApplyNdiOutput(true);
		QSettings().setValue("ndi/outputEnabled", ndiOutBox_->isChecked());
	});
	connect(ndiNameEdit_, &QLineEdit::editingFinished, this, [this] {
		QSettings().setValue("ndi/outputName", ndiNameEdit_->text().trimmed());
		if (ndiOutBox_->isChecked())
			ApplyNdiOutput(true);
	});
	v->addWidget(ng);

	// 精彩重播：一直保留最近 N 秒，按一下存成檔案，可以馬上放到預覽重播
	auto *rg = new QGroupBox(QStringLiteral("精彩重播"));
	auto *rf = new QFormLayout(rg);
	replayBox_ = new QCheckBox(QStringLiteral("開啟（一直保留最近的畫面）"));
	replayBox_->setToolTip(QStringLiteral("跟推流、錄影共用同一份編碼；開啟時不能變更幀率"));
	replaySeconds_ = new QSpinBox;
	replaySeconds_->setRange(5, 600);
	replaySeconds_->setSuffix(QStringLiteral(" 秒"));
	replaySeconds_->setValue(20);
	replaySaveBtn_ = new QPushButton(QStringLiteral("存下精彩重播（Ctrl+R）"));
	replaySaveBtn_->setEnabled(false);
	replayToPreview_ = new QCheckBox(QStringLiteral("存好後放到預覽（「精彩重播」場景）"));
	replayToPreview_->setChecked(true);
	replayStatus_ = new QLabel;
	replayStatus_->setWordWrap(true);
	replayStatus_->setObjectName(QStringLiteral("hint"));
	rf->addRow(QString(), replayBox_);
	rf->addRow(QStringLiteral("保留長度"), replaySeconds_);
	rf->addRow(replaySaveBtn_);
	rf->addRow(QString(), replayToPreview_);
	rf->addRow(replayStatus_);
	connect(replayBox_, &QCheckBox::toggled, this, [this](bool on) {
		QSettings().setValue("replay/enabled", on);
		ApplyReplay(true);
	});
	connect(replaySeconds_, &QSpinBox::editingFinished, this, [this] {
		QSettings().setValue("replay/seconds", replaySeconds_->value());
		if (engine_.ReplayBufferActive()) { // 改長度要重新開始
			engine_.StopReplayBuffer();
			ApplyReplay(true);
		}
	});
	connect(replayToPreview_, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue("replay/toPreview", on); });
	connect(replaySaveBtn_, &QPushButton::clicked, this, [this] { SaveReplayNow(); });
	auto *replayKey = new QShortcut(QKeySequence(QStringLiteral("Ctrl+R")), this);
	connect(replayKey, &QShortcut::activated, this, [this] { SaveReplayNow(); });
	engine_.onReplaySaved = [this](const std::string &path) {
		QMetaObject::invokeMethod(this, [this, path] { OnReplaySaved(path); }, Qt::QueuedConnection);
	};
	v->addWidget(rg);
	v->addStretch(1);
	return w;
}

void MainWindow::ApplyReplay(bool showErrors)
{
	if (!replayBox_)
		return;
	if (!replayBox_->isChecked()) {
		engine_.StopReplayBuffer();
	} else if (!engine_.ReplayBufferActive()) {
		const QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) +
				    QStringLiteral("/Meikou Live Studio"); // 跟錄影同一個資料夾
		QDir().mkpath(dir);
		std::string err;
		if (!engine_.StartReplayBuffer(CurrentEncodeConfig(), replaySeconds_->value(), S(dir), err)) {
			replayBox_->blockSignals(true);
			replayBox_->setChecked(false);
			replayBox_->blockSignals(false);
			if (showErrors)
				QMessageBox::warning(this, windowTitle(), QStringLiteral("精彩重播無法開啟：\n%1").arg(Q(err)));
		}
	}
	const bool on = engine_.ReplayBufferActive();
	replaySaveBtn_->setEnabled(on);
	replaySeconds_->setEnabled(true);
	replayStatus_->setText(on ? QStringLiteral("● 保留中：按「存下精彩重播」或 Ctrl+R，存下最近 %1 秒。").arg(replaySeconds_->value())
				  : QStringLiteral("未開啟"));
}

void MainWindow::SaveReplayNow()
{
	if (!engine_.ReplayBufferActive()) {
		replayStatus_->setText(QStringLiteral("請先開啟精彩重播。"));
		return;
	}
	engine_.SaveReplay();
	replayStatus_->setText(QStringLiteral("存檔中…"));
}

void MainWindow::OnReplaySaved(const std::string &path)
{
	lastReplayPath_ = Q(path);
	replayStatus_->setText(QStringLiteral("已存下：%1").arg(QDir::toNativeSeparators(lastReplayPath_)));
	if (!replayToPreview_ || !replayToPreview_->isChecked() || path.empty())
		return;
	// 放到「精彩重播」場景：沒有就建立；有就換成這次的檔案，放到預覽，送出時從頭播放
	Input *scene = nullptr;
	for (Input *sc : engine_.Scenes())
		if (sc->name == "精彩重播")
			scene = sc;
	Input *media = engine_.FindInput(replayInputUid_);
	if (!media) {
		obs_data_t *s = obs_data_create();
		obs_data_set_bool(s, "is_local_file", true);
		obs_data_set_string(s, "local_file", path.c_str());
		obs_data_set_bool(s, "looping", false);
		media = engine_.AddInput("ffmpeg_source", "精彩重播影片", s);
		obs_data_release(s);
		if (!media)
			return;
		replayInputUid_ = media->uid;
	} else {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "local_file", path.c_str());
		obs_source_update(media->source, s);
		obs_data_release(s);
	}
	if (!scene) {
		scene = engine_.CreateScene("精彩重播");
		if (scene)
			engine_.AddSourceToScene(scene, media);
	}
	RebuildRows();
	if (scene)
		SelectScene(scene->uid);
	ScheduleSave();
}

void MainWindow::OpenMeetingDialog()
{
	MeetingDialog::Hooks hooks;
	hooks.ndiOutputOn = [this] { return engine_.NdiOutputActive(); };
	hooks.setNdiOutput = [this](bool on) {
		if (ndiOutBox_)
			ndiOutBox_->setChecked(on); // 跟「推流／錄影」分頁的開關同步，會自動存設定
	};
	hooks.ndiName = [this] {
		const QString n = ndiNameEdit_ ? ndiNameEdit_->text().trimmed() : QString();
		return n.isEmpty() ? QStringLiteral("Meikou Live Studio") : n;
	};
	hooks.openWindowProjector = [this] { OpenProjector(nullptr); };
	hooks.vcamSupported = [] { return vcam::Supported(); };
	hooks.vcamInstalled = [] { return vcam::Installed(); };
	hooks.installVcam = [](bool install, QString &error) {
		std::string e;
		const bool ok = vcam::Install(install, e);
		error = QString::fromStdString(e);
		return ok;
	};
	hooks.vcamOn = [this] { return engine_.VirtualCamActive(); };
	hooks.setVcam = [this](bool on, QString &error) {
		if (!on) {
			engine_.StopVirtualCam();
			QSettings().setValue("vcam/enabled", false);
			return true;
		}
		std::string e;
		const bool ok = engine_.StartVirtualCam(e);
		error = QString::fromStdString(e);
		QSettings().setValue("vcam/enabled", ok);
		return ok;
	};
	auto *dlg = new MeetingDialog(std::move(hooks), this);
	dlg->show();
}

void MainWindow::OpenProjector(QScreen *screen)
{
	// 同一個螢幕只開一個全螢幕輸出
	if (screen)
		for (const auto &p : projectors_)
			if (p && p->TargetScreen() == screen) {
				p->raise();
				return;
			}
	auto *p = new ProjectorWindow(engine_, screen);
	projectors_.push_back(p);
}

int MainWindow::ProjectorCount() const
{
	int n = 0;
	for (const auto &p : projectors_)
		if (p)
			n++;
	return n;
}

void MainWindow::CloseProjectors()
{
	for (const auto &p : projectors_)
		if (p)
			p->close();
	projectors_.clear();
}

bool MainWindow::EnsureNdiRuntime()
{
	if (ndi::Available())
		return true;
	QMessageBox box(this);
	box.setIcon(QMessageBox::Information);
	box.setWindowTitle(QStringLiteral("需要 NDI Runtime"));
	box.setText(QStringLiteral("使用 NDI 前，要先安裝 NDI 官方的免費元件「NDI Runtime」。"));
	box.setInformativeText(QStringLiteral("按「開啟下載頁」下載並安裝，裝好後重新開啟 Meikou Live Studio 就能使用。\n\n"
					      "（%1）")
				       .arg(QString::fromStdString(ndi::LoadError())));
	QPushButton *open = box.addButton(QStringLiteral("開啟下載頁"), QMessageBox::AcceptRole);
	box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
	box.exec();
	if (box.clickedButton() == open)
		QDesktopServices::openUrl(QUrl(QString::fromLatin1(ndi::kRuntimeUrl)));
	return false;
}

QString MainWindow::PickNdiSource(const QString &current)
{
	QDialog dlg(this);
	dlg.setWindowTitle(QStringLiteral("選擇 NDI 來源"));
	auto *v = new QVBoxLayout(&dlg);
	auto *hint = new QLabel(QStringLiteral("同一個區域網路裡的 NDI 來源會自動出現（可能要等幾秒）。\n"
					       "找不到時，也可以直接輸入「電腦名稱 (來源名稱)」。"));
	hint->setWordWrap(true);
	v->addWidget(hint);
	auto *combo = new QComboBox;
	combo->setEditable(true);
	combo->setMinimumWidth(360);
	combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon); // 名稱很長也不會把視窗撐寬
	combo->setInsertPolicy(QComboBox::NoInsert);
	if (!current.isEmpty())
		combo->setEditText(current);
	v->addWidget(combo);
	auto *status = new QLabel;
	v->addWidget(status);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
	bb->button(QDialogButtonBox::Ok)->setText(QStringLiteral("加入"));
	bb->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
	v->addWidget(bb);
	connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

	QStringList shown;
	auto refresh = [combo, status, &shown] {
		QStringList names;
		for (const std::string &n : ndi::Sources())
			names << QString::fromStdString(n);
		names.sort(Qt::CaseInsensitive);
		status->setText(names.isEmpty() ? QStringLiteral("搜尋中…")
						: QStringLiteral("找到 %1 個 NDI 來源").arg(names.size()));
		if (names == shown)
			return;
		shown = names;
		const QString typed = combo->currentText();
		combo->blockSignals(true);
		combo->clear();
		combo->addItems(names);
		combo->setEditText(typed.isEmpty() && !names.isEmpty() ? names.first() : typed);
		combo->blockSignals(false);
	};
	refresh();
	QTimer timer;
	connect(&timer, &QTimer::timeout, &dlg, refresh);
	timer.start(1000);
	if (dlg.exec() != QDialog::Accepted)
		return QString();
	return combo->currentText().trimmed();
}

void MainWindow::ApplyNdiOutput(bool showErrors)
{
	if (!ndiOutBox_)
		return;
	if (!ndiOutBox_->isChecked()) {
		engine_.StopNdiOutput();
		UpdateNdiStatus();
		return;
	}
	if (!ndi::Available()) {
		ndiOutBox_->blockSignals(true);
		ndiOutBox_->setChecked(false);
		ndiOutBox_->blockSignals(false);
		QSettings().setValue("ndi/outputEnabled", false);
		if (showErrors)
			EnsureNdiRuntime();
		UpdateNdiStatus();
		return;
	}
	QString name = ndiNameEdit_->text().trimmed();
	if (name.isEmpty())
		name = QStringLiteral("Meikou Live Studio");
	std::string err;
	if (!engine_.StartNdiOutput(S(name), err)) {
		ndiOutBox_->blockSignals(true);
		ndiOutBox_->setChecked(false);
		ndiOutBox_->blockSignals(false);
		if (showErrors)
			QMessageBox::warning(this, windowTitle(), QStringLiteral("NDI 輸出無法開啟：\n%1").arg(Q(err)));
	}
	UpdateNdiStatus();
}

void MainWindow::UpdateNdiStatus()
{
	if (!ndiStatus_)
		return;
	if (!ndi::Available()) {
		ndiStatus_->setText(QStringLiteral("尚未安裝 NDI Runtime，NDI 功能暫時無法使用。"));
		return;
	}
	if (engine_.NdiOutputActive())
		ndiStatus_->setText(QStringLiteral("● 傳送中：其他軟體選「%1」就能收到播出畫面。")
					    .arg(Q(engine_.NdiOutputName())));
	else
		ndiStatus_->setText(QStringLiteral("未開啟（NDI Runtime %1）").arg(QString::fromStdString(ndi::Version())));
}

void MainWindow::SetupShortcuts()
{
	// 1–9：目前場景的訊號源顯示／隱藏；Q W E R T Y…：目前場景的疊加顯示／隱藏；F1–F12：場景
	auto layerKey = [this](QKeySequence seq, bool overlays, int index) {
		auto *sc = new QShortcut(seq, this);
		connect(sc, &QShortcut::activated, this, [this, overlays, index] {
			if (TypingFocus())
				return;
			int n = 0;
			for (const auto &l : engine_.SceneLayers(CurrentScene())) {
				if (l.isOverlay != overlays)
					continue;
				if (n++ == index) {
					ToggleLayer(l.id);
					return;
				}
			}
		});
	};
	for (int i = 0; i < 9; i++)
		layerKey(QKeySequence(Qt::Key_1 + i), false, i);
	for (int i = 0; kOverlayKeys[i]; i++)
		layerKey(QKeySequence(QString(QLatin1Char(kOverlayKeys[i]))), true, i);
	for (int i = 0; i < 12; i++) {
		auto *sc = new QShortcut(QKeySequence(Qt::Key_F1 + i), this);
		connect(sc, &QShortcut::activated, this, [this, i] {
			auto scenes = engine_.Scenes();
			if (i < (int)scenes.size())
				SelectScene(scenes[i]->uid);
		});
	}
	auto onKey = [this](int key, void (MainWindow::*fn)()) {
		auto *sc = new QShortcut(QKeySequence(key), this);
		connect(sc, &QShortcut::activated, this, [this, fn] {
			if (!TypingFocus())
				(this->*fn)();
		});
	};
	onKey(Qt::Key_Space, &MainWindow::DoAuto);
	onKey(Qt::Key_Return, &MainWindow::DoCut);
	onKey(Qt::Key_Enter, &MainWindow::DoCut);
}

// ---------------------------------------------------------------- 訊號源

Input *MainWindow::CurrentScene()
{
	Input *in = engine_.FindInput(currentScene_);
	if (in && in->isScene)
		return in;
	Input *pvw = engine_.Preview();
	if (pvw && pvw->isScene) {
		currentScene_ = pvw->uid;
		return pvw;
	}
	Input *pgm = engine_.Program();
	if (pgm && pgm->isScene) {
		currentScene_ = pgm->uid;
		return pgm;
	}
	auto scenes = engine_.Scenes();
	if (!scenes.empty()) {
		currentScene_ = scenes.front()->uid;
		return scenes.front();
	}
	currentScene_.clear();
	return nullptr;
}

Input *MainWindow::EnsureScene()
{
	if (Input *sc = CurrentScene())
		return sc;
	Input *sc = engine_.CreateScene(engine_.NextSceneName());
	if (!sc)
		return nullptr;
	if (!engine_.Preview() && engine_.Program() != sc)
		engine_.SetPreview(sc);
	currentScene_ = sc->uid;
	RebuildScenes();
	return sc;
}

void MainWindow::SelectScene(const std::string &uid)
{
	Input *sc = engine_.FindInput(uid);
	if (!sc || !sc->isScene)
		return;
	currentScene_ = uid;
	// 播出中的場景只選取（下面可以直接開關它的內容），其他場景放到預覽
	if (engine_.Program() != sc)
		engine_.SetPreview(sc);
	rowSig_.clear();
	RefreshBusState();
}

void MainWindow::ToggleLayer(int64_t layerId)
{
	Input *sc = CurrentScene();
	if (!sc)
		return;
	engine_.SetLayerVisible(sc, layerId, !engine_.LayerVisible(sc, layerId));
	// 同時在預覽框出這一層（就算被上面的圖層擋住、或放在畫面外；隱藏中的用虛線框）
	if (engine_.Preview() == sc)
		engine_.SetSelection(EditTarget{std::string(), layerId});
	RefreshBusState();
	ScheduleSave();
}

void MainWindow::ShowLayerMenu(QWidget *anchor, const QPoint &pos, const LayerInfo &layer)
{
	Input *sc = CurrentScene();
	if (!sc)
		return;
	QMenu m;
	m.addSection(Q(layer.name));
	QAction *edit = m.addAction(layer.isOverlay ? QStringLiteral("編輯設計…") : QStringLiteral("訊號源設定…"));
	QAction *reset = m.addAction(layer.isOverlay ? QStringLiteral("回到預設位置") : QStringLiteral("填滿畫面"));
	QAction *vfx = nullptr;
	if (!layer.isOverlay) {
		Input *src = engine_.FindInput(layer.uid);
		if (src && !src->audioOnly && !src->isScene) {
			vfx = m.addAction(fx::AnyVideoActive(src->source) ? QStringLiteral("畫面效果…（使用中）")
									 : QStringLiteral("畫面效果…"));
			vfx->setToolTip(QStringLiteral("裁切、綠幕去背、色彩校正、LUT 套色、銳化、畫面延遲"));
		}
	}
	AddColorMenu(m, layer.uid);
	m.addSeparator();
	const auto layers = engine_.SceneLayers(sc);
	const OrderActions order = AddOrderActions(m, layers.empty() || layers.front().id == layer.id,
						   layers.empty() || layers.back().id == layer.id);
	m.addSeparator();
	QAction *remove = m.addAction(QStringLiteral("從這個場景移除"));
	QAction *chosen = m.exec(anchor->mapToGlobal(pos));
	const int64_t id = layer.id;
	const std::string uid = layer.uid;
	const bool isOverlay = layer.isOverlay;
	QTimer::singleShot(0, this, [this, chosen, edit, reset, vfx, order, remove, id, uid, isOverlay] {
		Input *scene = CurrentScene();
		if (!chosen || !scene)
			return;
		if (vfx && chosen == vfx)
			OpenVideoEffects(uid);
		else if (chosen == edit)
			isOverlay ? EditOverlay(uid) : EditSource(uid);
		else if (chosen == reset)
			engine_.LayerResetIn(scene, id);
		else if (chosen == order.top)
			engine_.LayerOrderIn(scene, id, OBS_ORDER_MOVE_TOP);
		else if (chosen == order.up || chosen == order.down)
			engine_.LayerStep(scene, id, chosen == order.up);
		else if (chosen == order.bottom)
			engine_.LayerOrderIn(scene, id, OBS_ORDER_MOVE_BOTTOM);
		else if (chosen == remove)
			engine_.LayerRemoveIn(scene, id);
		rowSig_.clear();
		RefreshBusState();
		ScheduleSave();
	});
}

void MainWindow::ShowSceneMenu(QWidget *anchor, const QPoint &pos, const std::string &uid)
{
	QMenu m;
	QAction *rename = m.addAction(QStringLiteral("重新命名…"));
	QAction *dup = m.addAction(QStringLiteral("複製場景"));
	AddColorMenu(m, uid);
	m.addSeparator();
	const auto scenes = engine_.Scenes();
	int at = 0;
	const int last = (int)scenes.size() - 1;
	while (at < last && scenes[at]->uid != uid)
		at++;
	const OrderActions order = AddOrderActions(m, at == 0, at == last);
	m.addSeparator();
	QAction *remove = m.addAction(QStringLiteral("刪除場景"));
	QAction *chosen = m.exec(anchor->mapToGlobal(pos));
	if (chosen == rename)
		QTimer::singleShot(0, this, [this, uid] { RenameSource(uid); });
	else if (chosen == dup)
		QTimer::singleShot(0, this, [this, uid] {
			if (Input *c = engine_.DuplicateScene(uid)) {
				SourcesChanged();
				SelectScene(c->uid);
			}
		});
	else if (chosen == remove)
		QTimer::singleShot(0, this, [this, uid] { RemoveSource(uid); });
	else if (chosen && (chosen == order.top || chosen == order.up || chosen == order.down || chosen == order.bottom)) {
		const int to = chosen == order.top ? 0 : chosen == order.up ? at - 1 : chosen == order.down ? at + 1 : last;
		QTimer::singleShot(0, this, [this, uid, to] {
			if (engine_.MoveScene(uid, to))
				ScenesReordered();
		});
	}
}

void MainWindow::ScenesReordered()
{
	RebuildScenes(); // 編號與 F1–F12 照新的順序
	RebuildSourceList();
	ScheduleSave();
}

void MainWindow::LayersReordered()
{
	rowSig_.clear();
	RefreshBusState();
	ScheduleSave();
}

void MainWindow::DropScene(QPushButton *dragged, int index)
{
	if (engine_.MoveScene(S(dragged->property("uid").toString()), index))
		ScenesReordered();
}

void MainWindow::DropLayer(QPushButton *dragged, int section, int index)
{
	Input *sc = CurrentScene();
	const int64_t id = dragged->property("layer").toLongLong();
	// 同一段裡，放開的位置上面和下面各是哪一層
	LayerInfo self, above, below;
	int n = 0;
	for (const auto &l : engine_.SceneLayers(sc)) {
		if (l.id == id) {
			self = l;
			continue;
		}
		if (l.isOverlay != (section == 1))
			continue;
		if (n == index - 1)
			above = l;
		if (n == index)
			below = l;
		n++;
	}
	if (!self.id || !engine_.LayerMoveBetween(sc, id, above.id, below.id))
		return;
	LayersReordered();
	// 拖到另一段：圖層已經換了，但按鍵仍然列在自己那一類，所以說明一下現在在哪裡
	if (self.isOverlay != (section == 1))
		QToolTip::showText(QCursor::pos(), above.id ? QStringLiteral("「%1」現在在「%2」的下一層").arg(Q(self.name), Q(above.name))
							    : QStringLiteral("「%1」現在在「%2」的上一層").arg(Q(self.name), Q(below.name)));
}

void MainWindow::RebuildRows()
{
	ClearCells(busLayout_, sourceGrid_);
	ClearCells(ovlLayout_, sourceGrid_);
	Input *sc = CurrentScene();
	const QString sceneName = sc ? Q(sc->name) : QStringLiteral("（還沒有場景）");
	busGroup_->setTitle(QStringLiteral("「%1」的來源").arg(sceneName));

	int nSrc = 0, nOvl = 0;
	const auto sceneLayers = engine_.SceneLayers(sc);
	for (size_t at = 0; at < sceneLayers.size(); at++) {
		const LayerInfo &l = sceneLayers[at];
		const bool ov = l.isOverlay;
		int &n = ov ? nOvl : nSrc;
		QString key;
		if (!ov && n < 9)
			key = QString::number(n + 1);
		if (ov && n < (int)std::strlen(kOverlayKeys))
			key = QString(QLatin1Char(kOverlayKeys[n]));
		n++;
		auto *b = new RowButton(key, Q(l.name), true);
		b->setObjectName(ov ? QStringLiteral("ovlButton") : QStringLiteral("busButton"));
		b->setProperty("layer", QVariant::fromValue<qlonglong>(l.id));
		b->setProperty("uid", Q(l.uid));
		b->setFocusPolicy(Qt::NoFocus);
		b->setContextMenuPolicy(Qt::CustomContextMenu);
		QString tip = QStringLiteral("%1\n點一下在這個場景裡顯示／隱藏；按住拖曳可以換圖層；右鍵更多").arg(Q(l.name));
		// 訊號源排在某個疊加的上層時標出來（疊加另外列在下段，光看清單看不出來）
		for (size_t j = at + 1; !ov && j < sceneLayers.size(); j++) {
			if (sceneLayers[j].isOverlay) {
				b->setBadge(QStringLiteral("在疊加上"));
				tip += QStringLiteral("\n圖層在疊加「%1」的上面").arg(Q(sceneLayers[j].name));
				break;
			}
		}
		b->setToolTip(tip);
		layerDrag_->Attach(b);
		const int64_t id = l.id;
		const LayerInfo info = l;
		connect(b, &QPushButton::clicked, this, [this, id] { ToggleLayer(id); });
		connect(b, &QPushButton::customContextMenuRequested, this,
			[this, b, info](const QPoint &pos) { ShowLayerMenu(b, pos, info); });
		Input *src = ov ? nullptr : engine_.FindInput(l.uid);
		if (src && IsMediaInput(src)) {
			// 影片／音樂／網路影片：按鈕下面加播放控制
			auto *box = new QWidget;
			auto *bv = new QVBoxLayout(box);
			bv->setContentsMargins(0, 0, 0, 0);
			bv->setSpacing(2);
			bv->addWidget(b);
			auto *ctl = new QHBoxLayout;
			ctl->setContentsMargins(sourceGrid_ ? 2 : 28, 0, 0, 2); // 清單排列時對齊名稱
			ctl->setSpacing(sourceGrid_ ? 2 : 4);
			const std::string uid = l.uid;
			auto mk = [&](const QString &icon, const QString &tip, auto fn) {
				auto *mb = new QPushButton;
				mb->setIcon(MediaIcon(icon));
				mb->setIconSize(QSize(14, 14));
				mb->setProperty("icon", icon);
				mb->setObjectName(QStringLiteral("mediaBtn"));
				mb->setToolTip(tip);
				mb->setFocusPolicy(Qt::NoFocus);
				mb->setFixedSize(sourceGrid_ ? 26 : 30, 24);
				connect(mb, &QPushButton::clicked, this, [this, uid, fn] {
					if (Input *in = engine_.FindInput(uid))
						fn(in->source);
					QTimer::singleShot(150, this, [this] { RefreshMediaLabels(); });
				});
				ctl->addWidget(mb);
				return mb;
			};
			QPushButton *pp = mk(QStringLiteral("pause"), QStringLiteral("暫停／繼續播放"),
					     [this](obs_source_t *s) { MediaTogglePlay(this, s); });
			pp->setProperty("media", Q(uid));
			pp->setObjectName(QStringLiteral("mediaPlay"));
			mk(QStringLiteral("stop"), QStringLiteral("停止"), [](obs_source_t *s) { MediaStop(s); });
			mk(QStringLiteral("restart"), QStringLiteral("從頭重播"), [this](obs_source_t *s) { MediaPlayFromStart(this, s); });
			auto *time = new QLabel;
			time->setObjectName(QStringLiteral("mediaTime"));
			time->setProperty("media", Q(uid));
			time->setMinimumWidth(1); // 欄位很窄時不要把整列撐出去
			if (sourceGrid_) { // 表格的格子窄，時間放到下一行才不會被切掉
				ctl->addStretch(1);
				bv->addLayout(ctl);
				time->setContentsMargins(4, 0, 0, 2);
				bv->addWidget(time);
			} else {
				ctl->addWidget(time, 1);
				bv->addLayout(ctl);
			}
			AddCell(busLayout_, box, sourceGrid_);
			continue;
		}
		AddCell(ov ? ovlLayout_ : busLayout_, b, sourceGrid_);
	}
	if (nSrc == 0) {
		auto *hint = new QLabel(sc ? QStringLiteral("這個場景還沒有訊號源。按下面「＋ 新增訊號源」或「＋ 加入既有」。")
					   : QStringLiteral("按「＋ 新增訊號源」開始（會自動建立第一個場景）。"));
		hint->setWordWrap(true);
		hint->setObjectName(QStringLiteral("hint"));
		busLayout_->addWidget(hint, 0, 0, 1, sourceGrid_ ? 2 : 1);
	}
	if (nOvl == 0) {
		auto *hint = new QLabel(QStringLiteral("這個場景還沒有疊加。按下面「＋ 新增疊加」加入台標、姓名條、跑馬燈或時鐘。"));
		hint->setWordWrap(true);
		hint->setObjectName(QStringLiteral("hint"));
		ovlLayout_->addWidget(hint, 0, 0, 1, sourceGrid_ ? 2 : 1);
	}
	RefreshMediaLabels();
}

bool MainWindow::IsMediaInput(const Input *in)
{
	return in && in->source &&
	       (obs_source_get_output_flags(in->source) & OBS_SOURCE_CONTROLLABLE_MEDIA) != 0;
}

// 媒體播放狀態與時間：▶ 播放中、⏸ 暫停、■ 停止
void MainWindow::RefreshMediaLabels()
{
	auto fmt = [](int64_t ms) {
		const int64_t t = std::max<int64_t>(0, ms) / 1000;
		return t >= 3600 ? QStringLiteral("%1:%2:%3").arg(t / 3600).arg(t / 60 % 60, 2, 10, QLatin1Char('0')).arg(t % 60, 2, 10, QLatin1Char('0'))
				 : QStringLiteral("%1:%2").arg(t / 60).arg(t % 60, 2, 10, QLatin1Char('0'));
	};
	for (QLabel *l : rowsPanel_->findChildren<QLabel *>(QStringLiteral("mediaTime"))) {
		Input *in = engine_.FindInput(S(l->property("media").toString()));
		if (!in || !in->source)
			continue;
		const obs_media_state st = obs_source_media_get_state(in->source);
		const int64_t cur = obs_source_media_get_time(in->source), dur = obs_source_media_get_duration(in->source);
		QString mark = st == OBS_MEDIA_STATE_PLAYING ? QStringLiteral("▶")
			       : st == OBS_MEDIA_STATE_PAUSED ? QStringLiteral("⏸")
			       : st == OBS_MEDIA_STATE_OPENING || st == OBS_MEDIA_STATE_BUFFERING ? QStringLiteral("…")
			       : st == OBS_MEDIA_STATE_ERROR ? QStringLiteral("⚠")
							     : QStringLiteral("■");
		QString text = mark + QStringLiteral(" ") + fmt(cur);
		if (dur > 0)
			text += QStringLiteral(" / ") + fmt(dur);
		else if (st == OBS_MEDIA_STATE_PLAYING)
			text += QStringLiteral(" 直播");
		// 一小時以上的影片、格子又很窄時，只顯示目前的時間
		if (dur > 0 && l->width() > 1 && l->isVisible() && l->fontMetrics().horizontalAdvance(text) + 6 > l->width())
			text = mark + QStringLiteral(" ") + fmt(cur);
		if (l->text() != text)
			l->setText(text);
	}
	// 播放中顯示「暫停」符號，其他狀態顯示「播放」符號
	for (QPushButton *b : rowsPanel_->findChildren<QPushButton *>(QStringLiteral("mediaPlay"))) {
		Input *in = engine_.FindInput(S(b->property("media").toString()));
		if (!in || !in->source)
			continue;
		const bool playing = obs_source_media_get_state(in->source) == OBS_MEDIA_STATE_PLAYING;
		const QString icon = playing ? QStringLiteral("pause") : QStringLiteral("play");
		if (b->property("icon").toString() != icon) {
			b->setProperty("icon", icon);
			b->setIcon(MediaIcon(icon));
			b->setToolTip(playing ? QStringLiteral("暫停") : QStringLiteral("播放"));
		}
	}
}

void MainWindow::RebuildBus()
{
	rowSig_.clear();
	RefreshBusState();
}

void MainWindow::RebuildScenes()
{
	ClearCells(sceneLayout_, sceneGrid_);
	int n = 0;
	for (Input *sc : engine_.Scenes()) {
		n++;
		auto *b = new RowButton(QString::number(n), Q(sc->name), false);
		b->setObjectName(QStringLiteral("sceneButton"));
		b->setProperty("uid", Q(sc->uid));
		b->setFocusPolicy(Qt::NoFocus);
		b->setContextMenuPolicy(Qt::CustomContextMenu);
		b->setToolTip(QStringLiteral("%1%2\n點一下放到預覽並顯示這個場景的來源，送出後再按一次撤回；按住拖曳可以換順序；右鍵更多")
				      .arg(Q(sc->name), n <= 12 ? QStringLiteral("（F%1）").arg(n) : QString()));
		const std::string uid = sc->uid;
		connect(b, &QPushButton::clicked, this, [this, uid] { SelectScene(uid); });
		connect(b, &QPushButton::customContextMenuRequested, this,
			[this, b, uid](const QPoint &pos) { ShowSceneMenu(b, pos, uid); });
		sceneDrag_->Attach(b);
		AddCell(sceneLayout_, b, sceneGrid_);
	}
	if (n == 0) {
		auto *hint = new QLabel(QStringLiteral("還沒有場景。按下面「＋ 新增場景」。"));
		hint->setObjectName(QStringLiteral("hint"));
		hint->setWordWrap(true);
		sceneLayout_->addWidget(hint, 0, 0, 1, sceneGrid_ ? 2 : 1);
	}
	rowSig_.clear();
	RefreshBusState();
}

void MainWindow::RefreshBusState()
{
	const Input *pvw = engine_.Preview(), *pgm = engine_.Program();
	Input *cur = CurrentScene();

	auto setProp = [](QWidget *w, const char *name, const QVariant &value) {
		if (w->property(name) != value) {
			w->setProperty(name, value);
			w->update(); // 按鈕自己畫，不用重新套樣式
		}
	};

	// 場景：綠框綠燈＝預覽、紅框紅燈＝播出；黃色直條＝目前場景（來源區塊顯示的那一個）
	for (int i = 0; i < sceneLayout_->count(); i++) {
		auto *b = dynamic_cast<RowButton *>(sceneLayout_->itemAt(i)->widget());
		if (!b)
			continue;
		const std::string uid = S(b->property("uid").toString());
		setProp(b, "state", pgm && pgm->uid == uid   ? QStringLiteral("pgm")
				    : pvw && pvw->uid == uid ? QStringLiteral("pvw")
							     : QString());
		setProp(b, "selected", cur && cur->uid == uid);
		b->setColor(QColor(Q(ButtonColor(uid))));
	}

	// 目前場景的內容有變（新增、移除、改名、換場景）就重建來源清單
	QString sig = cur ? Q(cur->uid) : QString();
	const auto layers = engine_.SceneLayers(cur);
	for (const auto &l : layers)
		sig += QStringLiteral("|%1:%2").arg(l.id).arg(Q(l.name));
	if (sig != rowSig_) {
		rowSig_ = sig;
		RebuildRows();
	}

	// 來源：不亮燈＝隱藏；顯示中＝綠框綠燈（場景在預覽）或紅框紅燈（場景播出中）；黃色直條＝預覽裡選到的那一層
	const bool live = cur && pgm == cur;
	for (QGridLayout *lay : {busLayout_, ovlLayout_}) {
		for (int i = 0; i < lay->count(); i++) {
			QWidget *w = lay->itemAt(i)->widget();
			auto *b = dynamic_cast<RowButton *>(w);
			if (!b && w) // 媒體訊號源：按鈕包在含播放控制的方塊裡
				b = dynamic_cast<RowButton *>(w->findChild<QPushButton *>(QStringLiteral("busButton")));
			if (!b)
				continue;
			const int64_t id = b->property("layer").toLongLong();
			setProp(b, "selected", engine_.Preview() == cur && engine_.Selection() == EditTarget{std::string(), id});
			setProp(b, "state", !engine_.LayerVisible(cur, id) ? QString() : live ? QStringLiteral("pgm") : QStringLiteral("pvw"));
			b->setColor(QColor(Q(ButtonColor(S(b->property("uid").toString())))));
		}
	}
	if (live)
		busGroup_->setToolTip(QStringLiteral("這個場景正在播出：開關會立即反映在播出畫面"));
	else
		busGroup_->setToolTip(QString());

	const bool withdraw = engine_.WillWithdraw();
	cutButton_->setText(withdraw ? QStringLiteral("撤回 CUT") : QStringLiteral("送出 CUT"));
	autoButton_->setText(withdraw ? QStringLiteral("撤回 AUTO") : QStringLiteral("送出 AUTO"));
}

void MainWindow::RebuildSourceList()
{
	sourceList_->clear();
	for (const auto &in : engine_.Inputs()) {
		const QString icon = in->isScene     ? QStringLiteral("▦  ")
				     : in->audioOnly ? QStringLiteral("🔊  ")
						     : QStringLiteral("🎥  ");
		auto *it = new QListWidgetItem(icon + Q(in->name));
		it->setData(Qt::UserRole, Q(in->uid));
		sourceList_->addItem(it);
	}
}

void MainWindow::SourcesChanged()
{
	RebuildScenes();
	RebuildBus();
	RebuildSourceList();
	mixer_->Rebuild();
	ScheduleSave();
}

void MainWindow::AddSourceOfType(const QString &kind)
{
	auto countOf = [this](const std::string &type) {
		int n = 0;
		for (const auto &in : engine_.Inputs())
			if (in->typeId == type)
				n++;
		return std::to_string(n + 1);
	};

	std::string type, name;
	obs_data_t *s = obs_data_create();
	bool openProps = true;
	auto cancel = [&s] {
		obs_data_release(s);
		s = nullptr;
	};

	if (kind == QLatin1String("camera")) {
		type = platform::kCamera;
		name = "攝影機 " + countOf(type);
		const char *prop = platform::kTextIsGdi ? "video_device_id" : "device";
		auto devices = engine_.ListProperty(type.c_str(), prop);
		for (const auto &d : devices) {
			if (d.id.empty())
				continue;
			obs_data_set_string(s, prop, d.id.c_str());
			name = d.name;
			break;
		}
	} else if (kind == QLatin1String("screen")) {
		type = platform::kScreen;
		name = "螢幕擷取 " + countOf(type);
	} else if (kind == QLatin1String("window")) {
		type = platform::kWindow;
		name = "視窗擷取 " + countOf(type);
#ifdef __APPLE__
		obs_data_set_int(s, "type", 1); // ScreenCaptureKit：單一視窗
#endif
	} else if (kind == QLatin1String("game")) {
		type = platform::kGame ? platform::kGame : "";
		name = "遊戲擷取 " + countOf(type);
	} else if (kind == QLatin1String("url")) {
		bool ok = false;
		const QString url = QInputDialog::getText(
				    this, QStringLiteral("加入網路影片"),
				    IsStoreEdition()
					    ? QStringLiteral("貼上串流網址：rtmp://、srt://、rtsp://、\n"
							     "https://….m3u8 或影片檔網址（.mp4 等）")
					    : QStringLiteral("貼上網址：YouTube、Facebook 影片或直播網址，\n"
							     "或 rtmp://、srt://、rtsp://、https://….m3u8 串流網址"),
				    QLineEdit::Normal, QString(), &ok)
					    .trimmed();
		if (!ok || url.isEmpty()) {
			cancel();
			return;
		}
		type = "ffmpeg_source";
		name = "網路影片 " + countOf(type);
		obs_data_set_bool(s, "is_local_file", false);
		bool live = true;
		QString playUrl = url;
		if (IsPageUrl(url)) {
			// YouTube／Facebook 等網頁網址：先解析成可以播放的串流網址
			ResolvedMedia media;
			QString err;
			if (!ResolveWithUi(this, url, media, err)) {
				QMessageBox::warning(this, windowTitle(), QStringLiteral("這個網址無法播放：\n%1").arg(err));
				cancel();
				return;
			}
			playUrl = media.url;
			live = media.live;
			obs_data_set_string(s, "meikou_page_url", S(url).c_str()); // 串流網址會過期，下次開啟時重新解析
			if (!media.title.isEmpty())
				name = S(media.title.left(24));
		}
		obs_data_set_string(s, "input", S(playUrl).c_str());
		// 影片：送出時從頭播放；直播：保持連線不重來
		obs_data_set_bool(s, "restart_on_activate", !live);
		obs_data_set_bool(s, "close_when_inactive", false);
		obs_data_set_int(s, "reconnect_delay_sec", 3);
		obs_data_set_int(s, "buffering_mb", 1);
		obs_data_set_bool(s, "hw_decode", true);
		openProps = false;
	} else if (kind == QLatin1String("ndi")) {
		if (!EnsureNdiRuntime()) {
			cancel();
			return;
		}
		const QString picked = PickNdiSource(QString());
		if (picked.isEmpty()) {
			cancel();
			return;
		}
		type = kNdiSourceId;
		// 「電腦 (來源)」取括號裡的來源名稱當訊號源名稱
		QString shortName = picked;
		const int lp = picked.lastIndexOf(u'('), rp = picked.lastIndexOf(u')');
		if (lp >= 0 && rp > lp + 1)
			shortName = picked.mid(lp + 1, rp - lp - 1);
		name = "NDI " + S(shortName.left(24));
		obs_data_set_string(s, "ndi_name", S(picked).c_str());
		openProps = false;
	} else if (kind == QLatin1String("phone")) {
		cancel();
		// 已經有沒在用的手機攝影機（沒有手機連著）：先沿用號碼最小的那台，不要一直新增 CAM
		std::string uid = FreePhoneCamera();
		if (uid.empty())
			uid = AddPhoneCamera();
		if (!uid.empty())
			ShowPhoneDialog(uid);
		return;
	} else if (kind == QLatin1String("media")) {
		const QString f = QFileDialog::getOpenFileName(
			this, QStringLiteral("選擇影片或音樂"), QString(),
			QStringLiteral("影音檔 (*.mp4 *.mov *.mkv *.avi *.webm *.ts *.flv *.mp3 *.wav *.aac *.m4a *.flac);;所有檔案 (*.*)"));
		if (f.isEmpty()) {
			cancel();
			return;
		}
		type = "ffmpeg_source";
		name = S(QFileInfo(f).completeBaseName());
		obs_data_set_bool(s, "is_local_file", true);
		obs_data_set_string(s, "local_file", S(f).c_str());
		obs_data_set_bool(s, "looping", true);
		obs_data_set_bool(s, "restart_on_activate", true);
		obs_data_set_bool(s, "hw_decode", true);
		openProps = false;
	} else if (kind == QLatin1String("image")) {
		const QString f = QFileDialog::getOpenFileName(
			this, QStringLiteral("選擇圖片"), QString(),
			QStringLiteral("圖片 (*.png *.jpg *.jpeg *.bmp *.gif *.webp);;所有檔案 (*.*)"));
		if (f.isEmpty()) {
			cancel();
			return;
		}
		type = "image_source";
		name = S(QFileInfo(f).completeBaseName());
		obs_data_set_string(s, "file", S(f).c_str());
		openProps = false;
	} else if (kind == QLatin1String("color")) {
		const QColor c = QColorDialog::getColor(QColor(30, 40, 80), this, QStringLiteral("選擇顏色"));
		if (!c.isValid()) {
			cancel();
			return;
		}
		type = "color_source_v3";
		name = "純色 " + S(c.name().toUpper());
		obs_data_set_int(s, "color",
				 (long long)(((uint32_t)255 << 24) | ((uint32_t)c.blue() << 16) |
					     ((uint32_t)c.green() << 8) | (uint32_t)c.red()));
		obs_data_set_int(s, "width", 1920);
		obs_data_set_int(s, "height", 1080);
		openProps = false;
	} else if (kind == QLatin1String("text")) {
		type = platform::kText;
		name = "文字 " + countOf(type);
		obs_data_set_string(s, "text", "Meikou Live Studio");
	} else if (kind == QLatin1String("mic")) {
		type = platform::kAudioIn;
		name = "麥克風 " + countOf(type);
		obs_data_set_string(s, "device_id", "default");
	} else if (kind == QLatin1String("desktop")) {
		type = platform::kAudioOut;
		name = "系統聲音 " + countOf(type);
		obs_data_set_string(s, "device_id", "default");
#ifdef __APPLE__
		obs_data_set_int(s, "type", 0); // ScreenCaptureKit：整台電腦的聲音
#endif
	} else if (kind == QLatin1String("app")) {
		type = platform::kAppAudio;
		name = "程式聲音 " + countOf(type);
#ifdef __APPLE__
		obs_data_set_int(s, "type", 1); // ScreenCaptureKit：只擷取指定應用程式的聲音
#endif
	}

	Input *in = type.empty() ? nullptr : engine_.AddInput(type, name, s);
	obs_data_release(s);
	if (!in) {
		QMessageBox::warning(this, windowTitle(), QStringLiteral("無法建立這個訊號源（這台電腦可能不支援）。"));
		return;
	}
	if (!in->audioOnly) {
		if (Input *scene = EnsureScene())
			engine_.AddSourceToScene(scene, in); // 新的影像訊號源直接放進目前場景
	}
	SourcesChanged();
	if (openProps)
		EditSource(in->uid);
}

std::string MainWindow::AddPhoneCamera()
{
	const std::string name = NextPhoneCamName(engine_);
	obs_data_t *s = obs_data_create();
	ApplyPhoneSettings(s, NextPhonePort(engine_), NewPhonePass());
	Input *in = engine_.AddInput("ffmpeg_source", name, s);
	obs_data_release(s);
	if (!in) {
		QMessageBox::warning(this, windowTitle(), QStringLiteral("無法建立手機攝影機訊號源。"));
		return std::string();
	}
	if (Input *scene = EnsureScene())
		engine_.AddSourceToScene(scene, in);
	SourcesChanged();
	UpdatePhoneButton();
	phone_->RefreshRemotePorts(); // 外網連線開著時，新的埠也一起開
	return in->uid;
}

std::string MainWindow::FreePhoneCamera()
{
	if (!phone_)
		return std::string();
	std::vector<PhoneCam> cams = PhoneCams(engine_);
	std::sort(cams.begin(), cams.end(), [](const PhoneCam &a, const PhoneCam &b) { return a.port < b.port; });
	for (const auto &cam : cams) {
		if (!phone_->DeviceFor(cam.uid).isEmpty())
			continue;
		Input *in = engine_.FindInput(cam.uid);
		if (!in)
			continue;
		// 沿用的攝影機不在目前場景裡，就放進來（和新增時一樣）
		if (Input *scene = EnsureScene()) {
			obs_scene_t *sc = obs_scene_from_source(scene->source);
			if (sc && !obs_scene_find_source(sc, obs_source_get_name(in->source))) {
				engine_.AddSourceToScene(scene, in);
				SourcesChanged();
			}
		}
		return cam.uid;
	}
	return std::string();
}

void MainWindow::ShowPhoneDialog(const std::string &focusUid)
{
	if (!phone_)
		return;
	PhoneDialog dlg(engine_, *phone_, [this] { return AddPhoneCamera(); }, focusUid, this);
	dlg.SetBackupHandler([this](QWidget *parent) {
		BackupDialog bd(backup_->Settings(), parent);
		if (bd.exec() != QDialog::Accepted)
			return;
		const BackupSettings s = bd.Result();
		s.Save();
		backup_->SetSettings(s);
	});
	dlg.exec();
	UpdatePhoneButton();
}

void MainWindow::UpdatePhoneButton()
{
	if (!phoneBtn_ || !phone_)
		return;
	if (backup_ && backup_->Showing()) {
		phoneText_[0] = QStringLiteral("● 手機斷線，備用影片播出中");
		phoneText_[1] = QStringLiteral("● 手機斷線");
	} else {
		const int n = phone_->ConnectedCount();
		phoneText_[0] = n > 0 ? QStringLiteral("手機攝影機（%1 台連線）").arg(n) : QStringLiteral("手機攝影機");
		phoneText_[1] = n > 0 ? QStringLiteral("手機攝影機（%1）").arg(n) : QStringLiteral("手機攝影機");
	}
	FitTopBar();
}

void MainWindow::FitTopBar()
{
	if (!topBar_ || !topBar_->layout())
		return;
	// 每秒會更新一次，文字和寬度都沒變就不用重排
	const QString sig = QStringList{statsText_[0], recText_[0], phoneText_[0], updateText_[0], liveLabel_->text(), layoutBtn_->text(),
					QString::number(width()), QString::number(!updateBtn_->isHidden())}
				    .join(u'|');
	if (sig == topBarSig_)
		return;
	topBarSig_ = sig;
	auto apply = [this](int level) { // 0＝完整、1＝精簡、2＝精簡而且不顯示用量
		const int i = level > 0 ? 1 : 0;
		statsLabel_->setText(statsText_[i]);
		statsLabel_->setVisible(level < 2);
		recLabel_->setText(recText_[i]);
		phoneBtn_->setText(phoneText_[i]);
		updateBtn_->setText(updateText_[i]);
		topBar_->layout()->invalidate();
		return topBar_->layout()->minimumSize().width();
	};
	topBar_->setMinimumWidth(apply(2)); // 視窗可以縮到這麼窄，不會被長文字撐住
	for (int level = 0; level < 2; level++)
		if (apply(level) <= width())
			break;
		else if (level == 1)
			apply(2);
	statsLabel_->setToolTip(statsText_[0]);
	recLabel_->setToolTip(recText_[0]);
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
	QMainWindow::resizeEvent(event);
	FitTopBar();
}

void MainWindow::OpenVideoEffects(const std::string &uid)
{
	Input *in = engine_.FindInput(uid);
	if (!in || in->audioOnly)
		return;
	auto *dlg = new VideoEffectsDialog(in->source, Q(in->name), this);
	connect(dlg, &VideoEffectsDialog::Changed, this, [this] { ScheduleSave(); });
	dlg->show();
}

void MainWindow::EditSource(const std::string &uid)
{
	Input *in = engine_.FindInput(uid);
	if (!in || !in->source || in->isScene)
		return;
	PropertiesDialog dlg(in->source, QStringLiteral("設定：%1").arg(Q(in->name)), this);
	dlg.exec();
	// 設定改變可能讓「只有聲音」的狀態或音軌變化，重建一次比較穩
	SourcesChanged();
}

void MainWindow::ComposeSource(const std::string &uid)
{
	Input *src = engine_.FindInput(uid);
	if (!src || src->audioOnly || src->isScene)
		return;
	Input *scene = EnsureScene();
	if (!scene)
		return;
	engine_.AddSourceToScene(scene, src);
	rowSig_.clear();
	RebuildSourceList();
	RefreshBusState();
	ScheduleSave();
}

void MainWindow::NewScene()
{
	Input *scene = engine_.CreateScene(engine_.NextSceneName());
	if (!scene)
		return;
	SourcesChanged();
	SelectScene(scene->uid);
	if (outputStatus_)
		outputStatus_->setText(QStringLiteral("已新增「%1」。用下面的「＋ 新增訊號源」「＋ 新增疊加」把內容放進這個場景。")
					       .arg(Q(scene->name)));
}

void MainWindow::AddOverlayToCurrentScene(const std::string &overlayUid)
{
	Overlay *ov = engine_.FindOverlay(overlayUid);
	Input *scene = EnsureScene();
	if (!ov || !scene)
		return;
	engine_.AddOverlayToScene(scene, ov);
	rowSig_.clear();
	RefreshBusState();
	ScheduleSave();
}

void MainWindow::RenameSource(const std::string &uid)
{
	Input *in = engine_.FindInput(uid);
	if (!in)
		return;
	bool ok = false;
	const QString name = QInputDialog::getText(this, QStringLiteral("重新命名"), QStringLiteral("名稱："),
						   QLineEdit::Normal, Q(in->name), &ok);
	if (!ok || name.trimmed().isEmpty())
		return;
	engine_.RenameInput(uid, S(name.trimmed()));
	SourcesChanged();
}

void MainWindow::RemoveSource(const std::string &uid)
{
	Input *in = engine_.FindInput(uid);
	if (!in)
		return;
	const QString question = engine_.Program() == in
					 ? QStringLiteral("「%1」正在播出，確定要移除嗎？").arg(Q(in->name))
					 : QStringLiteral("確定要移除「%1」嗎？").arg(Q(in->name));
	if (QMessageBox::question(this, windowTitle(), question) != QMessageBox::Yes)
		return;
	engine_.RemoveInput(uid);
	SourcesChanged();
}

// ---------------------------------------------------------------- 疊加

void MainWindow::RebuildOverlayButtons()
{
	rowSig_.clear();
	RefreshBusState();
}

void MainWindow::RefreshOverlayButtons()
{
	RefreshBusState();
}

void MainWindow::RebuildOverlayList()
{
	overlayList_->clear();
	for (const auto &ov : engine_.Overlays()) {
		auto *it = new QListWidgetItem(QStringLiteral("［%1］%2").arg(KindName(ov->kind), Q(ov->name)));
		it->setData(Qt::UserRole, Q(ov->uid));
		overlayList_->addItem(it);
	}
}

void MainWindow::AddOverlayOfKind(const QString &kind)
{
	GraphicSpec g;
	g.kind = S(kind);
	QString name;
	if (kind == QLatin1String("logo") || kind == QLatin1String("image")) {
		const QString f = QFileDialog::getOpenFileName(
			this, kind == QLatin1String("logo") ? QStringLiteral("選擇台標圖片（取消＝做文字台標）") : QStringLiteral("選擇圖片"),
			QString(), QStringLiteral("圖片 (*.png *.jpg *.jpeg *.gif *.webp *.bmp)"));
		if (f.isEmpty() && kind == QLatin1String("image"))
			return;
		g.file = S(f);
		name = (kind == QLatin1String("logo") ? QStringLiteral("台標 ") : QStringLiteral("圖片 ")) +
		       (f.isEmpty() ? QStringLiteral("文字") : QFileInfo(f).completeBaseName());
		if (f.isEmpty() || kind == QLatin1String("logo"))
			g.text1 = f.isEmpty() ? "MEIKOU LIVE" : ""; // 選了圖片：文字留空，要的話再填
	} else if (kind == QLatin1String("lower")) {
		name = QStringLiteral("姓名條");
		g.text1 = "王小明";
		g.text2 = "主持人";
	} else if (kind == QLatin1String("ticker")) {
		name = QStringLiteral("跑馬燈");
		g.text1 = "歡迎收看本節目　記得訂閱、按讚、開啟小鈴鐺";
	} else if (kind == QLatin1String("clock")) {
		name = QStringLiteral("時鐘");
		g.text1 = "LIVE";
	} else {
		name = QStringLiteral("文字");
		g.text1 = "Meikou Live Studio";
	}
	ApplyGraphicDefaults(g);

	OverlayDialog dlg(g, name, this);
	if (dlg.exec() != QDialog::Accepted)
		return;
	Overlay *ov = engine_.AddOverlay(dlg.Spec(), S(dlg.Name()));
	if (!ov) {
		QMessageBox::warning(this, windowTitle(), QStringLiteral("無法建立這個疊加素材。"));
		return;
	}
	if (Input *scene = EnsureScene())
		engine_.AddOverlayToScene(scene, ov); // 新的疊加直接放進目前場景
	RebuildOverlayButtons();
	RebuildOverlayList();
	ScheduleSave();
}

void MainWindow::EditOverlay(const std::string &uid)
{
	Overlay *ov = engine_.FindOverlay(uid);
	if (!ov)
		return;
	OverlayDialog dlg(*ov, Q(ov->name), this);
	if (dlg.exec() != QDialog::Accepted)
		return;
	ov = engine_.FindOverlay(uid);
	if (!ov)
		return;
	const bool wasVertical = ov->vertical;
	static_cast<GraphicSpec &>(*ov) = dlg.Spec();
	ov->name = S(dlg.Name());
	engine_.UpdateOverlay(ov);
	if (ov->vertical != wasVertical)
		engine_.ResetOverlayPosition(ov); // 橫直切換後放回該方向的預設位置
	RebuildOverlayButtons();
	RebuildOverlayList();
	ScheduleSave();
}

// ---------------------------------------------------------------- 切換與輸出

void MainWindow::DoCut()
{
	engine_.Cut();
	RefreshBusState();
	RefreshOverlayButtons();
	ScheduleSave();
}

void MainWindow::DoAuto()
{
	engine_.Auto();
	RefreshBusState();
	RefreshOverlayButtons();
	ScheduleSave();
}

// 推流目標：每個目標一張卡片。上面一列是啟用／平台／狀態，下面是網址與金鑰（上下排列、完整寬度）。
// 填好後可以收合成一行摘要，點摘要就展開修改。
void MainWindow::RebuildTargets()
{
	while (QLayoutItem *it = targetLayout_->takeAt(0)) {
		delete it->widget();
		delete it;
	}
	targetRows_.clear();
	auto &ts = engine_.Targets();
	targetRows_.resize(ts.size());
	for (int r = 0; r < (int)ts.size(); r++) {
		auto *card = new QFrame;
		card->setObjectName(QStringLiteral("targetCard"));
		auto *cv = new QVBoxLayout(card);
		cv->setContentsMargins(10, 8, 10, 10);
		cv->setSpacing(6);

		// 第一列：啟用、平台、狀態、移除
		auto *head = new QHBoxLayout;
		auto *en = new QCheckBox(QStringLiteral("啟用"));
		en->setChecked(ts[r].enabled);
		connect(en, &QCheckBox::toggled, this, [this, r](bool on) {
			if (r < (int)engine_.Targets().size())
				engine_.Targets()[r].enabled = on;
			ScheduleSave();
		});
		auto *plat = new QComboBox;
		for (const auto &p : kPlatforms)
			plat->addItem(QString::fromUtf8(p.name), QString::fromUtf8(p.server));
		int idx = plat->count() - 1;
		for (int i = 0; i < plat->count() - 1; i++) {
			const QString pv = plat->itemData(i).toString();
			// 完整網址要一樣；只有開頭（srt://、https://）的選項比對開頭
			if (pv == Q(ts[r].server) ||
			    (pv.endsWith(QStringLiteral("://")) && Q(ts[r].server).startsWith(pv, Qt::CaseInsensitive)))
				idx = i;
		}
		plat->setCurrentIndex(idx);
		auto *status = new QLabel(Q(ts[r].status));
		status->setObjectName(QStringLiteral("hint"));
		auto *del = new QPushButton(QStringLiteral("移除"));
		del->setToolTip(QStringLiteral("移除這個推流目標"));
		head->addWidget(en);
		head->addWidget(plat, 1);
		head->addWidget(del);
		cv->addLayout(head);
		status->setVisible(!status->text().isEmpty()); // 狀態自己一列，再長也不會擠到平台名稱
		status->setWordWrap(true);
		cv->addWidget(status);

		// 收合時的摘要：點一下展開
		auto *summary = new SummaryButton;
		summary->setObjectName(QStringLiteral("targetSummary"));
		summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
		summary->setCursor(Qt::PointingHandCursor);
		summary->setToolTip(QStringLiteral("點一下展開修改網址與金鑰"));
		cv->addWidget(summary);

		// 展開時：網址、金鑰上下排列，完整寬度
		auto *detail = new QWidget;
		auto *dv = new QVBoxLayout(detail);
		dv->setContentsMargins(0, 0, 0, 0);
		dv->setSpacing(4);
		dv->addWidget(new QLabel(QStringLiteral("伺服器網址")));
		auto *server = new QLineEdit(Q(ts[r].server));
		server->setPlaceholderText(QStringLiteral("rtmp://、srt://、https://"));
		server->setToolTip(QStringLiteral("網址開頭決定推流方式：rtmp(s):// 用 RTMP；srt://、rist:// 用 SRT；https:// 用 WebRTC（WHIP）"));
		server->setClearButtonEnabled(true);
		dv->addWidget(server);
		dv->addSpacing(4);
		dv->addWidget(new QLabel(QStringLiteral("串流金鑰（只存在這台電腦）")));
		auto *keyRow = new QHBoxLayout;
		auto *key = new QLineEdit(Q(ts[r].key));
		key->setEchoMode(QLineEdit::Password);
		key->setPlaceholderText(QStringLiteral("貼上串流金鑰"));
		key->setToolTip(QStringLiteral("貼上平台給的串流金鑰。SRT 填 streamid、WHIP 填 Bearer token，沒有就留空"));
		auto *show = new QPushButton(QStringLiteral("顯示"));
		show->setCheckable(true);
		show->setToolTip(QStringLiteral("暫時顯示金鑰內容，方便核對"));
		connect(show, &QPushButton::toggled, this, [key, show](bool on) {
			key->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password);
			show->setText(on ? QStringLiteral("隱藏") : QStringLiteral("顯示"));
		});
		keyRow->addWidget(key, 1);
		keyRow->addWidget(show);
		dv->addLayout(keyRow);
		auto *done = new QPushButton(QStringLiteral("完成（收合）"));
		auto *doneRow = new QHBoxLayout;
		doneRow->addStretch(1);
		doneRow->addWidget(done);
		dv->addLayout(doneRow);
		cv->addWidget(detail);

		targetRows_[r] = {server, key, status, summary, detail};

		connect(summary, &QPushButton::clicked, this, [this, r, server] {
			SetTargetExpanded(r, true);
			server->setFocus();
		});
		connect(done, &QPushButton::clicked, this, [this, r, server, key, show] {
			if (r < (int)engine_.Targets().size()) {
				engine_.Targets()[r].server = S(server->text().trimmed());
				engine_.Targets()[r].key = S(key->text().trimmed());
			}
			show->setChecked(false);
			ScheduleSave();
			SetTargetExpanded(r, false);
		});
		connect(del, &QPushButton::clicked, this, [this, r] {
			auto &list = engine_.Targets();
			if (r >= (int)list.size() || engine_.Streaming())
				return;
			if (QMessageBox::question(this, windowTitle(),
						  QStringLiteral("確定要移除「%1」這個推流目標嗎？").arg(Q(list[r].name))) !=
			    QMessageBox::Yes)
				return;
			list.erase(list.begin() + r);
			QTimer::singleShot(0, this, [this] { RebuildTargets(); });
			ScheduleSave();
		});
		connect(plat, &QComboBox::activated, this, [this, r, plat, server](int) {
			const QString sv = plat->currentData().toString();
			if (!sv.isEmpty())
				server->setText(sv);
			if (r < (int)engine_.Targets().size()) {
				engine_.Targets()[r].server = S(server->text().trimmed());
				engine_.Targets()[r].name = S(plat->currentText());
			}
			UpdateTargetSummary(r);
			ScheduleSave();
		});
		connect(server, &QLineEdit::editingFinished, this, [this, r, server] {
			if (r < (int)engine_.Targets().size())
				engine_.Targets()[r].server = S(server->text().trimmed());
			UpdateTargetSummary(r);
			ScheduleSave();
		});
		connect(key, &QLineEdit::editingFinished, this, [this, r, key] {
			if (r < (int)engine_.Targets().size())
				engine_.Targets()[r].key = S(key->text().trimmed());
			UpdateTargetSummary(r);
			ScheduleSave();
		});

		targetLayout_->addWidget(card);
		UpdateTargetSummary(r);
		// 還沒填完的目標展開，填好的收合成一行
		SetTargetExpanded(r, ts[r].server.empty() || ts[r].key.empty());
	}
	if (ts.empty()) {
		auto *hint = new QLabel(QStringLiteral("還沒有推流目標。按「＋ 新增目標」加入 YouTube、Facebook、Twitch 或自訂伺服器。"));
		hint->setObjectName(QStringLiteral("hint"));
		hint->setWordWrap(true);
		targetLayout_->addWidget(hint);
	}
	MakeShrinkable(targetBox_); // 卡片也跟著面板寬度縮放
}

void MainWindow::SetTargetExpanded(int row, bool expanded)
{
	if (row < 0 || row >= (int)targetRows_.size())
		return;
	targetRows_[row].detail->setVisible(expanded);
	targetRows_[row].summary->setVisible(!expanded);
}

void MainWindow::UpdateTargetSummary(int row)
{
	if (row < 0 || row >= (int)targetRows_.size())
		return;
	const TargetRow &tr = targetRows_[row];
	const QString server = tr.server->text().trimmed();
	const QString key = tr.key->text().trimmed();
	QString keyText;
	if (key.isEmpty())
		keyText = QStringLiteral("金鑰：尚未填寫");
	else
		keyText = QStringLiteral("金鑰：已填（••••%1）").arg(key.right(4));
	static_cast<SummaryButton *>(tr.summary)->SetFullText(QStringLiteral("%1\n%2　　✎ 點一下修改")
				    .arg(server.isEmpty() ? QStringLiteral("伺服器網址：尚未填寫") : server, keyText));
	tr.summary->setToolTip(server);
}

void MainWindow::RefreshTargetStatus()
{
	auto &ts = engine_.Targets();
	for (int r = 0; r < (int)ts.size() && r < (int)targetRows_.size(); r++) {
		QString st = Q(ts[r].status);
		if (ts[r].active && !ts[r].reconnecting)
			st = QStringLiteral("推流中 %1 kbps・%2")
				     .arg(ts[r].kbps, 0, 'f', 0)
				     .arg(QString::fromUtf8(CodecName(engine_.ActiveCodec())));
		if (QLabel *l = targetRows_[r].status; l && l->text() != st) {
			l->setText(st);
			l->setVisible(!st.isEmpty());
		}
	}
}

EncodeConfig MainWindow::CurrentEncodeConfig() const
{
	EncodeConfig cfg;
	cfg.encoderId = S(encoderBox_->currentData().toString());
	cfg.videoKbps = bitrateBox_->value();
	cfg.codec = S(codecBox_->currentData().toString());
	cfg.lowLatency = lowLatencyBox_->isChecked();
	cfg.dynamicBitrate = dynBitrateBox_->isChecked();
	cfg.delaySec = delayBox_->value();
	return cfg;
}

void MainWindow::ToggleStream()
{
	if (engine_.Streaming()) {
		if (QMessageBox::question(this, windowTitle(), QStringLiteral("確定要停止直播嗎？")) != QMessageBox::Yes)
			return;
		stoppingStream_ = true;
		streamButton_->setEnabled(false);
		outputStatus_->setText(QStringLiteral("正在停止推流…"));
		engine_.StopStreaming();
		return;
	}
	// 先把表格裡還沒離開欄位的內容寫回去
	auto &ts = engine_.Targets();
	for (int r = 0; r < (int)ts.size() && r < (int)targetRows_.size(); r++) {
		ts[r].server = S(targetRows_[r].server->text().trimmed());
		ts[r].key = S(targetRows_[r].key->text().trimmed());
		UpdateTargetSummary(r);
		SetTargetExpanded(r, false);
	}
	SaveSettings();
	SaveProject();
	std::string err;
	if (!engine_.StartStreaming(CurrentEncodeConfig(), err)) {
		RefreshTargetStatus();
		QMessageBox::warning(this, windowTitle(), Q(err));
		return;
	}
	stoppingStream_ = false;
	outputStatus_->setText(QStringLiteral("正在連線…"));
	RefreshTargetStatus();
	UpdateStats();
}

void MainWindow::ToggleRecord()
{
	if (engine_.Recording()) {
		recordButton_->setEnabled(false);
		engine_.StopRecording();
		return;
	}
	const QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) +
			    QStringLiteral("/Meikou Live Studio");
	QDir().mkpath(dir);
	const QString path =
		dir + QStringLiteral("/Meikou %1.mkv")
			      .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")));
	SaveSettings();
	std::string err;
	if (!engine_.StartRecording(CurrentEncodeConfig(), S(QDir::toNativeSeparators(path)), err)) {
		QMessageBox::warning(this, windowTitle(), Q(err));
		return;
	}
	UpdateStats();
}

void MainWindow::OnOutputEvent(int index, const QString &kind, const QString &message)
{
	if (index < 0) { // 錄影
		recordButton_->setEnabled(true);
		if (kind == QLatin1String("failed"))
			QMessageBox::warning(this, windowTitle(), QStringLiteral("錄影停止：%1").arg(message));
		else if (kind == QLatin1String("stopped"))
			outputStatus_->setText(QStringLiteral("錄影已存檔：%1").arg(Q(engine_.RecordingPath())));
	} else if (!engine_.Streaming()) {
		streamButton_->setEnabled(true);
		if (!stoppingStream_ && kind == QLatin1String("failed"))
			outputStatus_->setText(QStringLiteral("推流停止：%1").arg(message));
		else if (kind == QLatin1String("stopped") || kind == QLatin1String("failed"))
			outputStatus_->setText(QStringLiteral("未推流"));
		stoppingStream_ = false;
	} else if (kind == QLatin1String("failed")) {
		outputStatus_->setText(QStringLiteral("有一個目標停止：%1（其他目標繼續推流）").arg(message));
	}
	RefreshTargetStatus();
	UpdateStats();
}

void MainWindow::ApplyFps()
{
	const int i = fpsBox_->currentIndex();
	if (i == appliedFpsIndex_ || i < 0)
		return;
	if (engine_.OutputsActive()) {
		fpsBox_->setCurrentIndex(appliedFpsIndex_);
		return;
	}
	std::string err;
	pvwDisplay_->DestroyDisplay();
	pgmDisplay_->DestroyDisplay();
	const bool ok = engine_.ResetVideo(kFps[i].num, kFps[i].den, err);
	// 送一次 resize 讓兩個畫面重新建立 obs_display
	for (Display *d : {pvwDisplay_, pgmDisplay_}) {
		QResizeEvent e(d->size(), d->size());
		QApplication::sendEvent(d, &e);
	}
	if (!ok) {
		fpsBox_->setCurrentIndex(appliedFpsIndex_);
		QMessageBox::warning(this, windowTitle(), Q(err));
		return;
	}
	appliedFpsIndex_ = i;
	SaveSettings();
}

void MainWindow::UpdateStats()
{
	KeepFfmpegLogCapture();
	engine_.Tick();
	RefreshMediaLabels();
	const Stats s = engine_.QueryStats();
	clockLabel_->setText(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")));

	if (s.streaming) {
		double kbps = 0;
		int dropped = 0;
		bool reconnecting = false;
		for (const auto &t : engine_.Targets()) {
			kbps += t.kbps;
			dropped += t.dropped;
			reconnecting = reconnecting || t.reconnecting;
		}
		liveLabel_->setText(QStringLiteral("● LIVE %1").arg(FmtTime(s.streamStartNs)));
		SetState(liveLabel_, reconnecting ? QStringLiteral("warn") : QStringLiteral("live"));
		if (!stoppingStream_)
			outputStatus_->setText(QStringLiteral("推流中 · 合計 %1 kbps · 網路掉格 %2%3")
						       .arg(kbps, 0, 'f', 0)
						       .arg(dropped)
						       .arg(reconnecting ? QStringLiteral(" · 有目標正在自動重連")
									 : QString()));
		streamButton_->setText(QStringLiteral("停止推流"));
		SetState(streamButton_, QStringLiteral("on"));
	} else {
		liveLabel_->setText(QStringLiteral("● 未直播"));
		SetState(liveLabel_, QString());
		streamButton_->setText(QStringLiteral("開始推流"));
		SetState(streamButton_, QString());
	}
	if (s.recording) {
		recText_[1] = QStringLiteral("● REC %1").arg(FmtTime(s.recordStartNs));
		recText_[0] = recText_[1] + QStringLiteral("　%1 MB").arg((qulonglong)(s.recordBytes / 1048576ULL));
		SetState(recLabel_, QStringLiteral("live"));
		recordButton_->setText(QStringLiteral("停止錄影"));
		SetState(recordButton_, QStringLiteral("on"));
	} else {
		recText_[0] = recText_[1] = QStringLiteral("● 未錄影");
		SetState(recLabel_, QString());
		recordButton_->setText(QStringLiteral("開始錄影"));
		SetState(recordButton_, QString());
	}

	const bool busy = s.streaming || s.recording;
	encoderBox_->setEnabled(!busy);
	codecBox_->setEnabled(!busy);
	bitrateBox_->setEnabled(!busy);
	fpsBox_->setEnabled(!busy);
	lowLatencyBox_->setEnabled(!busy);
	dynBitrateBox_->setEnabled(!busy);
	delayBox_->setEnabled(!busy);
	targetBox_->setEnabled(!s.streaming);

	statsText_[0] = QStringLiteral("CPU %1%　%2 fps　渲染掉格 %3　編碼掉格 %4")
				.arg(s.cpu, 0, 'f', 0)
				.arg(s.renderFps, 0, 'f', 1)
				.arg(s.laggedFrames)
				.arg(s.skippedFrames);
	statsText_[1] = QStringLiteral("CPU %1%　%2 fps　掉格 %3")
				.arg(s.cpu, 0, 'f', 0)
				.arg(s.renderFps, 0, 'f', 0)
				.arg(s.laggedFrames + s.skippedFrames);
	FitTopBar();
	// 每分鐘記一次用量：使用者覺得耗電、會卡時，問題報告裡看得到
	if (++perfTicks_ >= 60) {
		perfTicks_ = 0;
		blog(LOG_INFO, "[perf] cpu %.1f%%, render %.2f ms/frame, %.1f fps, lagged %d/%d, encoder skipped %d%s%s%s", s.cpu,
		     (double)obs_get_average_frame_time_ns() / 1e6, s.renderFps, (int)s.laggedFrames, (int)s.totalFrames,
		     (int)s.skippedFrames, s.streaming ? ", streaming" : "", s.recording ? ", recording" : "",
		     isMinimized() ? ", minimized" : "");
	}
	RefreshTargetStatus();
	RefreshBusState();
	RefreshOverlayButtons();
}

// ---------------------------------------------------------------- 存檔

void MainWindow::ScheduleSave()
{
	saveTimer_->start();
}

void MainWindow::SaveProject()
{
	QSaveFile f(projectPath_);
	if (f.open(QIODevice::WriteOnly)) {
		f.write(QByteArray::fromStdString(engine_.SaveProjectJson()));
		f.commit();
	}
}

void MainWindow::LoadSettings()
{
	QSettings st;
	const int enc = encoderBox_->findData(st.value("output/encoder").toString());
	if (enc >= 0)
		encoderBox_->setCurrentIndex(enc);
	bitrateBox_->setValue(st.value("output/kbps", 6000).toInt());
	const int codec = codecBox_->findData(st.value("output/codec", QStringLiteral("h264")).toString());
	codecBox_->setCurrentIndex(codec >= 0 ? codec : 0);
	// 低延遲以前預設開啟（同樣流量畫質明顯較差）：更新後改成關閉一次，之後照使用者自己的選擇
	if (!st.value("output/qualityByDefault", false).toBool()) {
		st.setValue("output/qualityByDefault", true);
		st.setValue("output/lowLatency", false);
	}
	lowLatencyBox_->setChecked(st.value("output/lowLatency", false).toBool());
	// 這個選項以前預設關閉，而且每次關程式都會存下來：更新後改成開啟一次，之後照使用者自己的選擇
	if (!st.value("output/dynBitrateOnByDefault", false).toBool()) {
		st.setValue("output/dynBitrateOnByDefault", true);
		st.setValue("output/dynBitrate", true);
	}
	dynBitrateBox_->setChecked(st.value("output/dynBitrate", true).toBool());
	delayBox_->setValue(st.value("output/delaySec", 0).toInt());
	// main.cpp 已依這個設定啟動視訊，這裡只同步畫面上的選項
	appliedFpsIndex_ = std::clamp(st.value("output/fpsIndex", 3).toInt(), 0, kFpsCount - 1);
	fpsBox_->setCurrentIndex(appliedFpsIndex_);
	const bool locked = st.value("window/layoutLocked", false).toBool();
	if (locked) { // 鎖定的版面：一律恢復鎖定當下的大小、位置與比例
		restoreGeometry(st.value("window/lockedGeometry").toByteArray());
		mainSplit_->restoreState(st.value("window/lockedMainSplit").toByteArray());
		bottomSplit_->restoreState(st.value("window/lockedBottomSplit").toByteArray());
		rowsSplit_->restoreState(st.value("window/lockedRowsSplit").toByteArray());
	} else {
		restoreGeometry(st.value("window/geometry").toByteArray());
		mainSplit_->restoreState(st.value("window/mainSplit2").toByteArray());
		bottomSplit_->restoreState(st.value("window/bottomSplit2").toByteArray());
		rowsSplit_->restoreState(st.value("window/rowsSplit").toByteArray());
	}
	replaySeconds_->setValue(st.value("replay/seconds", 20).toInt());
	replayToPreview_->setChecked(st.value("replay/toPreview", true).toBool());
	replayBox_->blockSignals(true);
	replayBox_->setChecked(st.value("replay/enabled", false).toBool());
	replayBox_->blockSignals(false);
	QTimer::singleShot(0, this, [this] { ApplyReplay(false); }); // 上次開著：啟動後自動開始保留
	if (st.value("vcam/enabled", false).toBool())
		QTimer::singleShot(0, this, [this] {
			std::string e;
			if (vcam::Installed() && !engine_.StartVirtualCam(e))
				blog(LOG_WARNING, "[vcam] auto start failed: %s", e.c_str());
		});
	ndiNameEdit_->setText(st.value("ndi/outputName", QStringLiteral("Meikou Live Studio")).toString());
	ndiOutBox_->blockSignals(true);
	ndiOutBox_->setChecked(st.value("ndi/outputEnabled", false).toBool());
	ndiOutBox_->blockSignals(false);
	if (ndiOutBox_->isChecked())
		QTimer::singleShot(0, this, [this] { ApplyNdiOutput(false); }); // 上次開著：啟動後自動接上
	else
		UpdateNdiStatus();
	if (ndi::Available())
		ndi::Sources(); // 先在背景開始搜尋區網的 NDI 來源
	lockAction_->blockSignals(true);
	lockAction_->setChecked(locked);
	lockAction_->blockSignals(false);
	SetLayoutLocked(locked, false);
}

void MainWindow::SaveSettings()
{
	QSettings st;
	st.setValue("output/encoder", encoderBox_->currentData().toString());
	st.setValue("output/kbps", bitrateBox_->value());
	st.setValue("output/codec", codecBox_->currentData().toString());
	st.setValue("output/lowLatency", lowLatencyBox_->isChecked());
	st.setValue("output/dynBitrate", dynBitrateBox_->isChecked());
	st.setValue("output/delaySec", delayBox_->value());
	st.setValue("output/fpsIndex", appliedFpsIndex_);
	st.setValue("ndi/outputEnabled", ndiOutBox_->isChecked());
	st.setValue("ndi/outputName", ndiNameEdit_->text().trimmed());
}

// YouTube／Facebook 的串流網址幾個小時就會過期：開啟專案時用原本的網頁網址重新解析
void MainWindow::RefreshPageStreams()
{
	for (const auto &up : engine_.Inputs()) {
		Input *in = up.get();
		if (!in->source || in->typeId != "ffmpeg_source")
			continue;
		obs_data_t *st = obs_source_get_settings(in->source);
		const QString page = QString::fromUtf8(obs_data_get_string(st, "meikou_page_url"));
		obs_data_release(st);
		if (page.isEmpty())
			continue;
		if (IsStoreEdition()) {
			outputStatus_->setText(QStringLiteral("「%1」是網頁影片，Microsoft Store 版不能播放。").arg(Q(in->name)));
			continue;
		}
		if (!ToolsReady()) {
			outputStatus_->setText(QStringLiteral("「%1」是網頁影片，需要解析工具：請刪除後重新加入一次。").arg(Q(in->name)));
			continue;
		}
		const std::string uid = in->uid;
		outputStatus_->setText(QStringLiteral("正在更新「%1」的影片串流…").arg(Q(in->name)));
		ResolveInBackground(this, page, [this, uid](bool ok, const ResolvedMedia &media, const QString &err) {
			Input *target = engine_.FindInput(uid);
			if (!target || !target->source)
				return;
			if (!ok) {
				outputStatus_->setText(QStringLiteral("「%1」無法播放：%2").arg(Q(target->name), err));
				return;
			}
			obs_data_t *u = obs_data_create();
			obs_data_set_string(u, "input", S(media.url).c_str());
			obs_data_set_bool(u, "restart_on_activate", false);
			obs_data_set_bool(u, "meikou_restart_on_send", !media.live);
			obs_source_update(target->source, u);
			obs_data_release(u);
			outputStatus_->setText(QStringLiteral("「%1」已就緒。").arg(Q(target->name)));
		});
	}
}

void MainWindow::OpenUpdateDialog(bool useKnownRelease)
{
	UpdateDialog dlg(this, engine_.Streaming() || engine_.Recording());
	connect(&dlg, &UpdateDialog::installRequested, this, [this, &dlg] {
		if (engine_.Streaming() || engine_.Recording()) {
			QMessageBox::information(this, windowTitle(), QStringLiteral("直播或錄影中不能更新，結束後再安裝。"));
			return;
		}
		dlg.accept();
		// 存檔後關閉程式；main() 在引擎關閉後啟動安裝檔
		QTimer::singleShot(0, this, [this] { close(); });
	});
	if (useKnownRelease && !newRelease_.version.isEmpty())
		dlg.ShowRelease(newRelease_);
	else
		dlg.StartCheck();
	dlg.exec();
	if (PendingInstaller().isEmpty() || dlg.result() != QDialog::Accepted)
		SetPendingInstaller(QString()); // 沒按安裝就不要在關閉時偷偷安裝
}

void MainWindow::StartAutoUpdateCheck()
{
	if (IsStoreEdition())
		return; // 由 Microsoft Store 更新
	QSettings st;
	if (!st.value("update/autoCheck", true).toBool())
		return;
	CheckForUpdateInBackground(this, [this](const ReleaseInfo &rel) {
		newRelease_ = rel;
		updateText_[0] = QStringLiteral("有新版 %1").arg(rel.version);
		updateText_[1] = QStringLiteral("有新版");
		updateBtn_->setToolTip(QStringLiteral("%1：點一下查看更新內容並安裝").arg(updateText_[0]));
		updateBtn_->setVisible(true);
		FitTopBar();
	});
}

void MainWindow::ExportReport()
{
	SaveProject();
	QString err;
	const QString dir = ExportProblemReport(QFileInfo(projectPath_).absolutePath(), err);
	if (dir.isEmpty()) {
		QMessageBox::warning(this, windowTitle(), err);
		return;
	}
	QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
	QMessageBox::information(this, windowTitle(),
				 QStringLiteral("問題報告已放在：\n%1\n\n請在「系統資訊.txt」寫下發生了什麼事，"
						"再把整個資料夾壓縮後傳給開發者。")
					 .arg(QDir::toNativeSeparators(dir)));
}

void MainWindow::ShowUncleanShutdownNotice()
{
	const auto r = QMessageBox::question(
		this, windowTitle(),
		QStringLiteral("上次 Meikou Live Studio 沒有正常關閉（可能當機或被強制結束）。\n\n"
			       "要匯出問題報告嗎？報告裡有上次的紀錄檔，可以幫助找出原因。"));
	if (r == QMessageBox::Yes)
		ExportReport();
}

void MainWindow::SetLayoutLocked(bool locked, bool save)
{
	layoutLocked_ = locked;
	for (QSplitter *sp : {mainSplit_, bottomSplit_, rowsSplit_}) {
		for (int i = 1; i < sp->count(); i++) {
			QSplitterHandle *hd = sp->handle(i);
			hd->setEnabled(!locked);
			hd->setCursor(locked ? Qt::ArrowCursor
					     : (sp->orientation() == Qt::Vertical ? Qt::SplitVCursor : Qt::SplitHCursor));
		}
	}
	layoutBtn_->setText(locked ? QStringLiteral("版面：已鎖定") : QStringLiteral("版面：可調整"));
	layoutBtn_->setToolTip(locked ? QStringLiteral("分隔線已固定，每次開啟都恢復鎖定時的大小與位置。要調整請先解除鎖定。")
				      : QStringLiteral("拖曳分隔線調整各區大小，調好後選「鎖定版面」"));
	resetLayoutAction_->setEnabled(!locked);
	if (!save)
		return;
	QSettings st;
	st.setValue("window/layoutLocked", locked);
	if (locked) {
		st.setValue("window/lockedGeometry", saveGeometry());
		st.setValue("window/lockedMainSplit", mainSplit_->saveState());
		st.setValue("window/lockedBottomSplit", bottomSplit_->saveState());
		st.setValue("window/lockedRowsSplit", rowsSplit_->saveState());
		blog(LOG_INFO, "Layout locked");
	}
}

void MainWindow::closeEvent(QCloseEvent *event)
{
	if (engine_.Streaming() || engine_.Recording()) {
		const auto r = QMessageBox::question(this, windowTitle(),
						     QStringLiteral("目前正在推流或錄影，關閉會立即停止。確定要關閉嗎？"));
		if (r != QMessageBox::Yes) {
			event->ignore();
			return;
		}
	}
	SaveSettings();
	SaveProject();
	if (!layoutLocked_) { // 鎖定時不覆蓋，保留鎖定當下的版面
		QSettings().setValue("window/geometry", saveGeometry());
		QSettings().setValue("window/mainSplit2", mainSplit_->saveState());
		QSettings().setValue("window/bottomSplit2", bottomSplit_->saveState());
		QSettings().setValue("window/rowsSplit", rowsSplit_->saveState());
	}
	statsTimer_->stop();
	saveTimer_->stop();
	CloseProjectors(); // 全螢幕輸出要在引擎關閉前釋放
	engine_.onReplaySaved = nullptr;
	pvwDisplay_->DestroyDisplay();
	pgmDisplay_->DestroyDisplay();
	event->accept();
}

} // namespace meikou
