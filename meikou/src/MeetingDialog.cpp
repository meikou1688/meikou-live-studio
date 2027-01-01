#include "MeetingDialog.hpp"

#include "NdiRuntime.hpp"

#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace meikou {

namespace {

constexpr const char *kToolsUrl = "https://ndi.video/tools/download/";

QLabel *Text(const QString &html)
{
	auto *l = new QLabel(html);
	l->setWordWrap(true);
	l->setTextFormat(Qt::RichText);
	l->setOpenExternalLinks(true);
	return l;
}

QString Ok(bool ok, const QString &yes, const QString &no)
{
	return ok ? QStringLiteral("<span style='color:#34c759'>✔</span> ") + yes
		  : QStringLiteral("<span style='color:#ff9f0a'>●</span> ") + no;
}

#ifdef __APPLE__
constexpr bool kMac = true;
#else
constexpr bool kMac = false;
#endif

} // namespace

QString MeetingDialog::FindNdiWebcamTool()
{
	QStringList roots;
#ifdef _WIN32
	for (const char *var : {"ProgramFiles", "ProgramFiles(x86)", "ProgramW6432"}) {
		const QString base = qEnvironmentVariable(var);
		if (!base.isEmpty())
			roots << QDir(base).filePath(QStringLiteral("NDI"));
	}
	roots << QStringLiteral("C:/Program Files/NDI");
	roots.removeDuplicates();
	for (const QString &root : roots) {
		if (!QFileInfo(root).isDir())
			continue;
		QDirIterator it(root, {QStringLiteral("*.exe")}, QDir::Files, QDirIterator::Subdirectories);
		while (it.hasNext()) {
			const QString p = it.next();
			const QString n = QFileInfo(p).fileName();
			if (n.contains(QStringLiteral("Webcam"), Qt::CaseInsensitive) ||
			    n.contains(QStringLiteral("Virtual Input"), Qt::CaseInsensitive))
				return QDir::toNativeSeparators(p);
		}
	}
#elif defined(__APPLE__)
	roots << QStringLiteral("/Applications") << QStringLiteral("/Applications/NDI")
	      << QStringLiteral("/Applications/NDI Tools") << QDir::homePath() + QStringLiteral("/Applications");
	for (const QString &root : roots) {
		QDir d(root);
		for (const QString &n : d.entryList({QStringLiteral("*.app")}, QDir::Dirs))
			if (n.contains(QStringLiteral("Virtual Input"), Qt::CaseInsensitive) ||
			    n.contains(QStringLiteral("Webcam"), Qt::CaseInsensitive))
				return d.filePath(n);
	}
#endif
	return QString();
}

MeetingDialog::MeetingDialog(Hooks hooks, QWidget *parent) : QDialog(parent), hooks_(std::move(hooks))
{
	setObjectName(QStringLiteral("meetingDialog"));
	setWindowTitle(QStringLiteral("會議模式：把播出畫面帶進 Zoom、Meet、WebEx、Teams"));
	setAttribute(Qt::WA_DeleteOnClose);
	// 內容可以捲動：筆電小螢幕也看得完整，縮小視窗時文字不會被壓扁
	auto *outer = new QVBoxLayout(this);
	auto *scroll = new QScrollArea;
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	auto *page = new QWidget;
	auto *v = new QVBoxLayout(page);
	v->setContentsMargins(0, 0, 6, 0);
	scroll->setWidget(page);
	outer->addWidget(scroll, 1);
	setMinimumSize(560, 360);
	const QScreen *sc = parent ? parent->screen() : QGuiApplication::primaryScreen();
	resize(640, std::min(700, sc ? sc->availableGeometry().height() - 60 : 640));
	v->addWidget(Text(QStringLiteral(
		"<b>做法：</b>Meikou 用 NDI 把播出畫面與聲音送出 → NDI 官方免費的 NDI Tools 把它變成電腦裡的攝影機與麥克風 → "
		"在會議軟體裡選「NDI Video」。照下面三個步驟做，打 ✔ 就完成。")));

	// 做法一（Windows）：內建虛擬攝影機
	const bool vcam = hooks_.vcamSupported && hooks_.vcamSupported();
	if (vcam) {
		auto *g0 = new QGroupBox(QStringLiteral("做法一（推薦）：內建虛擬攝影機「Meikou Virtual Camera」"));
		auto *v0 = new QVBoxLayout(g0);
		v0->addWidget(Text(QStringLiteral(
			"不用安裝其他軟體。第一次要按「安裝虛擬攝影機」，Windows 會跳出視窗請你允許系統管理員權限（只需要一次）。<br>"
			"開啟後，在會議軟體的攝影機選 <b>Meikou Virtual Camera</b>。<br>"
			"<span style='color:#8a90a0'>虛擬攝影機只有畫面；聲音請在會議軟體選你的麥克風，或改用下面的 NDI 做法（畫面和聲音一起）。</span>")));
		vcamStatus_ = Text(QString());
		vcamInstallBtn_ = new QPushButton;
		vcamInstallBtn_->setObjectName(QStringLiteral("vcamInstallBtn"));
		vcamOnBtn_ = new QPushButton;
		vcamOnBtn_->setObjectName(QStringLiteral("vcamOnBtn"));
		auto *r0 = new QHBoxLayout;
		r0->addWidget(vcamOnBtn_);
		r0->addWidget(vcamInstallBtn_);
		r0->addStretch(1);
		v0->addWidget(vcamStatus_);
		v0->addLayout(r0);
		v->addWidget(g0);
		connect(vcamInstallBtn_, &QPushButton::clicked, this, [this] {
			if (!hooks_.installVcam)
				return;
			const bool installed = hooks_.vcamInstalled && hooks_.vcamInstalled();
			QString err;
			if (installed && hooks_.vcamOn && hooks_.vcamOn() && hooks_.setVcam) {
				QString ignored;
				hooks_.setVcam(false, ignored);
			}
			if (!hooks_.installVcam(!installed, err))
				vcamStatus_->setText(QStringLiteral("<span style='color:#ff453a'>✖</span> ") + err.toHtmlEscaped());
			else
				Refresh();
		});
		connect(vcamOnBtn_, &QPushButton::clicked, this, [this] {
			if (!hooks_.setVcam)
				return;
			QString err;
			const bool on = hooks_.vcamOn && hooks_.vcamOn();
			if (!hooks_.setVcam(!on, err)) {
				vcamStatus_->setText(QStringLiteral("<span style='color:#ff453a'>✖</span> ") + err.toHtmlEscaped());
				return;
			}
			Refresh();
		});
	}

	// 步驟 1：NDI 輸出
	auto *g1 = new QGroupBox(vcam ? QStringLiteral("做法二（畫面＋聲音）步驟 1　在 Meikou 開啟 NDI 輸出")
				      : QStringLiteral("步驟 1　在 Meikou 開啟 NDI 輸出"));
	auto *v1 = new QVBoxLayout(g1);
	runtimeStatus_ = Text(QString());
	outputStatus_ = Text(QString());
	outputBtn_ = new QPushButton;
	outputBtn_->setObjectName(QStringLiteral("meetingNdiBtn"));
	auto *rtBtn = new QPushButton(QStringLiteral("下載 NDI Runtime（官方免費）"));
	connect(rtBtn, &QPushButton::clicked, this,
		[] { QDesktopServices::openUrl(QUrl(QString::fromLatin1(ndi::kRuntimeUrl))); });
	rtBtn->setVisible(!ndi::Available());
	auto *r1 = new QHBoxLayout;
	r1->addWidget(outputBtn_);
	r1->addWidget(rtBtn);
	r1->addStretch(1);
	v1->addWidget(runtimeStatus_);
	v1->addWidget(outputStatus_);
	v1->addLayout(r1);
	v->addWidget(g1);
	connect(outputBtn_, &QPushButton::clicked, this, [this] {
		if (hooks_.setNdiOutput)
			hooks_.setNdiOutput(!(hooks_.ndiOutputOn && hooks_.ndiOutputOn()));
		Refresh();
	});

	// 步驟 2：NDI Tools
	auto *g2 = new QGroupBox(kMac ? QStringLiteral("步驟 2　安裝並開啟 NDI Tools 的「Virtual Input」")
				      : QStringLiteral("步驟 2　安裝並開啟 NDI Tools 的「Webcam Input」"));
	auto *v2 = new QVBoxLayout(g2);
	toolStatus_ = Text(QString());
	toolBtn_ = new QPushButton;
	toolBtn_->setObjectName(QStringLiteral("meetingToolBtn"));
	auto *recheck = new QPushButton(QStringLiteral("重新檢查"));
	connect(recheck, &QPushButton::clicked, this, [this] { Refresh(); });
	auto *r2 = new QHBoxLayout;
	r2->addWidget(toolBtn_);
	r2->addWidget(recheck);
	r2->addStretch(1);
	v2->addWidget(toolStatus_);
	v2->addLayout(r2);
	toolHintTemplate_ =
		kMac ? QStringLiteral("開啟後看螢幕上方選單列的 NDI 圖示，來源選「<b>你的電腦名稱 (%1)</b>」。<br>"
				      "第一次使用 macOS 會要求安裝「NDI 相機延伸功能」，請到「系統設定」允許，然後重新開啟 Virtual Input。")
		     : QStringLiteral("開啟後它會在右下角工作列（系統匣）出現圖示：按右鍵，來源選「<b>你的電腦名稱 (%1)</b>」。");
	toolHint_ = Text(QString());
	v2->addWidget(toolHint_);
	v->addWidget(g2);
	connect(toolBtn_, &QPushButton::clicked, this, [this] {
		if (toolPath_.isEmpty())
			QDesktopServices::openUrl(QUrl(QString::fromLatin1(kToolsUrl)));
		else
			QDesktopServices::openUrl(QUrl::fromLocalFile(toolPath_));
	});

	// 步驟 3：會議軟體
	auto *g3 = new QGroupBox(QStringLiteral("步驟 3　在會議軟體選 NDI 攝影機與麥克風"));
	auto *v3 = new QVBoxLayout(g3);
	auto *tabs = new QTabWidget;
	const QString mic = QStringLiteral("麥克風選名稱裡有「NDI」的那一個（Meikou 混音後的聲音）");
	tabs->addTab(Text(QStringLiteral("1. Zoom →「設定」→「視訊」：攝影機選 <b>NDI Video</b>。<br>"
					 "2. 取消勾選「鏡像我的影片」、「修飾我的外貌」、「低光源調整」。<br>"
					 "3.「音訊」：%1；建議開啟「原始音訊」，避免 Zoom 把音樂當噪音消掉。")
				      .arg(mic)),
		     QStringLiteral("Zoom"));
	tabs->addTab(Text(QStringLiteral("1. 會議中按「⋮」→「設定」→「視訊」：攝影機選 <b>NDI Video</b>。<br>"
					 "2.「音訊」：%1。<br>3. Meet 自己看到的畫面是鏡像，對方看到的是正的。")
				      .arg(mic)),
		     QStringLiteral("Google Meet"));
	tabs->addTab(Text(QStringLiteral("1. 會議中按攝影機按鈕旁的「∨」：選 <b>NDI Video</b>。<br>"
					 "2. 麥克風按鈕旁的「∨」：%1。<br>3. 建議關閉「背景雜訊消除」。")
				      .arg(mic)),
		     QStringLiteral("WebEx"));
	tabs->addTab(Text(QStringLiteral("1. 會議中按「⋯」→「設定」→「裝置設定」：相機選 <b>NDI Video</b>。<br>"
					 "2. 麥克風：%1；「雜訊抑制」建議選「低」或「關閉」。")
				      .arg(mic)),
		     QStringLiteral("Teams"));
	for (int i = 0; i < tabs->count(); i++)
		if (auto *l = qobject_cast<QLabel *>(tabs->widget(i))) {
			l->setMargin(8);
			l->setAlignment(Qt::AlignTop | Qt::AlignLeft);
		}
	v3->addWidget(tabs);
	v->addWidget(g3);

	// 另一種做法
	auto *g4 = new QGroupBox(QStringLiteral("另一種做法（不用安裝）：分享視窗"));
	auto *v4 = new QVBoxLayout(g4);
	v4->addWidget(Text(QStringLiteral(
		"開「播出畫面獨立視窗」，在會議軟體按「分享螢幕」選這個視窗，並勾選「分享電腦聲音」。畫質與流暢度會比 NDI 差一些。")));
	auto *proj = new QPushButton(QStringLiteral("開啟播出畫面獨立視窗"));
	connect(proj, &QPushButton::clicked, this, [this] {
		if (hooks_.openWindowProjector)
			hooks_.openWindowProjector();
	});
	auto *r4 = new QHBoxLayout;
	r4->addWidget(proj);
	r4->addStretch(1);
	v4->addLayout(r4);
	v->addWidget(g4);

	auto *close = new QPushButton(QStringLiteral("完成"));
	connect(close, &QPushButton::clicked, this, &QDialog::accept);
	auto *rc = new QHBoxLayout;
	rc->addStretch(1);
	rc->addWidget(close);
	outer->addLayout(rc);

	Refresh();
}

void MeetingDialog::Refresh()
{
	if (vcamStatus_) {
		const bool inst = hooks_.vcamInstalled && hooks_.vcamInstalled();
		const bool on = hooks_.vcamOn && hooks_.vcamOn();
		if (!inst)
			vcamStatus_->setText(Ok(false, QString(), QStringLiteral("虛擬攝影機還沒安裝：按「安裝虛擬攝影機」，Windows 問你時按「是」")));
		else
			vcamStatus_->setText(Ok(on, QStringLiteral("虛擬攝影機開啟中：會議軟體選「Meikou Virtual Camera」就看得到播出畫面"),
						QStringLiteral("虛擬攝影機已安裝，還沒開啟")));
		vcamInstallBtn_->setText(inst ? QStringLiteral("移除虛擬攝影機") : QStringLiteral("安裝虛擬攝影機（需要系統管理員）"));
		vcamOnBtn_->setText(on ? QStringLiteral("關閉虛擬攝影機") : QStringLiteral("開啟虛擬攝影機"));
		vcamOnBtn_->setEnabled(inst);
	}
	const bool rt = ndi::Available();
	runtimeStatus_->setText(Ok(rt, QStringLiteral("NDI Runtime 已安裝"),
				   QStringLiteral("還沒有安裝 NDI Runtime：先按右邊下載安裝，裝好後重新開啟 Meikou")));
	const bool on = hooks_.ndiOutputOn && hooks_.ndiOutputOn();
	const QString name = hooks_.ndiName ? hooks_.ndiName() : QStringLiteral("Meikou Live Studio");
	outputStatus_->setText(Ok(on, QStringLiteral("NDI 輸出已開啟，名稱「%1」").arg(name.toHtmlEscaped()),
				  QStringLiteral("NDI 輸出還沒開啟")));
	outputBtn_->setText(on ? QStringLiteral("關閉 NDI 輸出") : QStringLiteral("開啟 NDI 輸出"));
	outputBtn_->setEnabled(rt);

	toolPath_ = FindNdiWebcamTool();
	const QString tool = kMac ? QStringLiteral("Virtual Input") : QStringLiteral("Webcam Input");
	toolStatus_->setText(Ok(!toolPath_.isEmpty(),
				QStringLiteral("找到 NDI %1：%2").arg(tool, QDir::toNativeSeparators(toolPath_).toHtmlEscaped()),
				QStringLiteral("還沒有安裝 NDI Tools：按「下載 NDI Tools」，安裝時勾選 %1").arg(tool)));
	toolBtn_->setText(toolPath_.isEmpty() ? QStringLiteral("下載 NDI Tools（官方免費）")
					      : QStringLiteral("開啟 NDI %1").arg(tool));

	toolHint_->setText(toolHintTemplate_.arg(name.toHtmlEscaped()));
}

} // namespace meikou
