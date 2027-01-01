#include "UiAudit.hpp"

#include "AudioMixer.hpp"
#include "BackupCover.hpp"
#include "Display.hpp"
#include "Engine.hpp"
#include "MainWindow.hpp"
#include "OverlayDialog.hpp"
#include "Platform.hpp"
#include "PropertiesDialog.hpp"
#include "RowButton.hpp"
#include "StoreEdition.hpp"
#include "Updater.hpp"
#include "VideoEffectsDialog.hpp"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSizeGrip>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <iterator>

namespace meikou {

namespace {

// 筆電 1920×1080 放大 150% 時，可用的範圍大約是 1280×680：每個視窗都要放得下
constexpr QSize kSmallScreen(1280, 680);

void Settle(int ms)
{
	QElapsedTimer t;
	t.start();
	do {
		QApplication::processEvents(QEventLoop::AllEvents, 20);
	} while (t.elapsed() < ms);
}

// 等到已經排隊的動作（放開滑鼠後才換順序、重建清單）都做完，而且新的按鍵都排到定位。
// 測試機很慢時，光等固定的毫秒數不夠：按鍵還疊在一起就量位置，會拖到錯的那一個
void Arranged()
{
	bool done = false;
	QTimer::singleShot(0, qApp, [&done] { done = true; }); // 排在前面的都做完才會輪到它
	while (!done)
		QApplication::processEvents(QEventLoop::AllEvents, 20);
	for (int i = 0; i < 4; i++) // 巢狀的版面要一層一層往上更新
		QApplication::sendPostedEvents();
	Settle(20);
}

QString Plain(const QString &text)
{
	QString t = Qt::mightBeRichText(text) ? QTextDocumentFragment::fromHtml(text).toPlainText() : text;
	t.remove(u'&');
	return t;
}

QString Describe(const QWidget *w)
{
	QString text;
	if (auto *b = qobject_cast<const QAbstractButton *>(w))
		text = b->text();
	else if (auto *l = qobject_cast<const QLabel *>(w))
		text = Plain(l->text());
	else if (auto *g = qobject_cast<const QGroupBox *>(w))
		text = g->title();
	else if (auto *c = qobject_cast<const QComboBox *>(w))
		text = c->currentText();
	else if (auto *e = qobject_cast<const QLineEdit *>(w))
		text = e->text().isEmpty() ? e->placeholderText() : QStringLiteral("輸入框"); // 不記錄輸入內容（可能是金鑰）
	QString name = QString::fromLatin1(w->metaObject()->className());
	name.remove(QStringLiteral("meikou::"));
	if (!w->objectName().isEmpty())
		name += u'#' + w->objectName();
	return QStringLiteral("%1「%2」").arg(name, text.simplified().left(24));
}

// Qt 元件自己內部的小零件（捲軸、輸入框的清除鈕…）不檢查
bool Internal(const QWidget *w)
{
	const QWidget *p = w->parentWidget();
	return w->objectName().startsWith(QLatin1String("qt_")) || qobject_cast<const QScrollBar *>(w) || qobject_cast<const QSizeGrip *>(w) ||
	       (p && (qobject_cast<const QComboBox *>(p) || qobject_cast<const QAbstractSpinBox *>(p) || qobject_cast<const QLineEdit *>(p) ||
		      qobject_cast<const QTabBar *>(p) || qobject_cast<const QHeaderView *>(p)));
}

// 這個元件的內容放不下時，回傳說明；放得下回傳空字串
QString TextProblem(const QWidget *w)
{
	const QFontMetrics fm = w->fontMetrics();
	auto need = [](const QString &what, int want, int have) {
		return QStringLiteral("%1（需要 %2、只有 %3）").arg(what).arg(want).arg(have);
	};
	if (const auto *row = dynamic_cast<const RowButton *>(w)) { // 名稱太長會自動加「…」，滑鼠移上去看得到全名
		if (row->height() < RowButton::kHeight)
			return need(QStringLiteral("按鍵被壓扁"), RowButton::kHeight, row->height());
		return row->toolTip().isEmpty() ? QStringLiteral("沒有提示文字，名稱太長時看不到全名") : QString();
	}
	if (auto *l = qobject_cast<const QLabel *>(w)) {
		if (l->text().isEmpty())
			return QString();
		if (!l->wordWrap() && l->sizeHint().width() > l->width() + 1 && l->toolTip().isEmpty() && l->sizePolicy().horizontalPolicy() != QSizePolicy::Ignored)
			return need(QStringLiteral("文字被切掉"), l->sizeHint().width(), l->width());
		const int h = l->wordWrap() ? l->heightForWidth(l->width()) : fm.height();
		if (h > l->height() + 1)
			return need(QStringLiteral("文字高度被切掉"), h, l->height());
		if (l->wordWrap()) { // 網址這類不能斷行的長字
			static const QRegularExpression space(QStringLiteral("[\\s\\x{3000}]+"));
			for (const QString &word : Plain(l->text()).split(space, Qt::SkipEmptyParts)) {
				const bool latin = std::all_of(word.begin(), word.end(), [](QChar c) { return c.unicode() < 128 && c.isLetterOrNumber(); });
				if (latin && fm.horizontalAdvance(word) > l->width())
					return need(QStringLiteral("長字「%1」被切掉").arg(word.left(20)), fm.horizontalAdvance(word), l->width());
			}
		}
		return QString();
	}
	if (qobject_cast<const QCheckBox *>(w) || qobject_cast<const QRadioButton *>(w)) {
		if (w->sizeHint().width() > w->width() + 1 || w->height() < fm.height())
			return need(QStringLiteral("文字被切掉"), w->sizeHint().width(), w->width());
		return QString();
	}
	if (auto *b = qobject_cast<const QAbstractButton *>(w)) {
		if (b->text().isEmpty() && b->icon().isNull() && !b->inherits("QToolButton") && b->accessibleName().isEmpty())
			return QStringLiteral("按鈕是空白的");
		const auto *pb = qobject_cast<const QPushButton *>(b);
		int text = 0;
		for (const QString &line : Plain(b->text()).split(u'\n'))
			text = std::max(text, fm.horizontalAdvance(line));
		const int want = text + (b->icon().isNull() ? 0 : b->iconSize().width() + 4) +
				 (pb && pb->menu() ? 14 : 0) + 4;
		if (!b->text().isEmpty() && want > b->width())
			return need(QStringLiteral("按鈕文字被切掉"), want, b->width());
		if (!b->text().isEmpty() && b->height() < fm.height() + 2)
			return need(QStringLiteral("按鈕被壓扁"), fm.height() + 2, b->height());
		return QString();
	}
	if (auto *g = qobject_cast<const QGroupBox *>(w)) {
		const int want = fm.horizontalAdvance(g->title()) + 20;
		return want > g->width() && g->toolTip().isEmpty() ? need(QStringLiteral("區塊標題被切掉"), want, g->width()) : QString();
	}
	if (auto *c = qobject_cast<const QComboBox *>(w)) {
		const int want = fm.horizontalAdvance(c->currentText()) + 26;
		if (c->height() < fm.height() + 4)
			return need(QStringLiteral("選單被壓扁"), fm.height() + 4, c->height());
		return want > c->width() && c->toolTip().isEmpty() ? need(QStringLiteral("選項文字被切掉"), want, c->width()) : QString();
	}
	if (auto *s = qobject_cast<const QAbstractSpinBox *>(w)) {
		const int want = fm.horizontalAdvance(s->text()) + 24;
		if (s->height() < fm.height() + 4)
			return need(QStringLiteral("數字框被壓扁"), fm.height() + 4, s->height());
		return want > s->width() ? need(QStringLiteral("數字被切掉"), want, s->width()) : QString();
	}
	if (auto *e = qobject_cast<const QLineEdit *>(w)) {
		if (e->height() < fm.height() + 4)
			return need(QStringLiteral("輸入框被壓扁"), fm.height() + 4, e->height());
		const int want = fm.horizontalAdvance(e->placeholderText()) + 12;
		return e->text().isEmpty() && want > e->width() && e->toolTip().isEmpty()
			       ? need(QStringLiteral("輸入框的提示文字被切掉"), want, e->width())
			       : QString();
	}
	if (auto *t = qobject_cast<const QTabBar *>(w)) {
		for (int i = 0; i < t->count(); i++)
			if (t->isTabVisible(i) && fm.horizontalAdvance(t->tabText(i)) + 8 > t->tabRect(i).width())
				return need(QStringLiteral("分頁「%1」文字被切掉").arg(t->tabText(i)), fm.horizontalAdvance(t->tabText(i)) + 8, t->tabRect(i).width());
		if (t->count() > 0 && t->tabRect(t->count() - 1).right() > t->width() + 1)
			return need(QStringLiteral("分頁放不下"), t->tabRect(t->count() - 1).right(), t->width());
		return QString();
	}
	if (auto *list = qobject_cast<const QListWidget *>(w)) {
		for (int i = 0; i < list->count(); i++) {
			const QListWidgetItem *it = list->item(i);
			if (!it->isHidden() && it->toolTip().isEmpty() && list->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff &&
			    list->sizeHintForIndex(list->model()->index(i, 0)).width() > list->viewport()->width() + 2)
				return QStringLiteral("清單項目「%1」被切掉").arg(it->text().left(16));
		}
		return QString();
	}
	if (auto *table = qobject_cast<const QTableWidget *>(w)) {
		for (int c = 0; c < table->columnCount(); c++) {
			const auto *head = table->horizontalHeaderItem(c);
			if (!table->horizontalHeader()->isHidden() && head && !table->isColumnHidden(c) &&
			    fm.horizontalAdvance(head->text()) + 8 > table->columnWidth(c))
				return need(QStringLiteral("欄位標題「%1」被切掉").arg(head->text()), fm.horizontalAdvance(head->text()) + 8, table->columnWidth(c));
			for (int r = 0; r < table->rowCount(); r++) {
				const auto *it = table->item(r, c);
				if (it && it->toolTip().isEmpty() && !table->isColumnHidden(c) &&
				    fm.horizontalAdvance(it->text()) + 6 > table->columnWidth(c))
					return need(QStringLiteral("表格「%1」被切掉").arg(it->text().left(16)), fm.horizontalAdvance(it->text()) + 6, table->columnWidth(c));
			}
		}
		return QString();
	}
	if (auto *sa = qobject_cast<const QScrollArea *>(w)) {
		if (sa->widget() && sa->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff && sa->widget()->width() > sa->viewport()->width() + 1)
			return need(QStringLiteral("內容比欄位寬，右邊被切掉"), sa->widget()->width(), sa->viewport()->width());
		if (sa->horizontalScrollBar()->maximum() > 0 && sa->horizontalScrollBarPolicy() != Qt::ScrollBarAlwaysOff)
			return need(QStringLiteral("內容超出右邊，要左右捲動才看得到"), sa->widget() ? sa->widget()->width() : 0, sa->viewport()->width());
		if (sa->viewport()->height() < 40)
			return need(QStringLiteral("捲動區被壓扁"), 40, sa->viewport()->height());
	}
	return QString();
}

void Shot(QWidget *w, const QString &dir, const QString &name)
{
	if (!dir.isEmpty())
		w->grab().save(QDir(dir).filePath(name + QStringLiteral(".png")));
}

} // namespace

QStringList AuditWidget(QWidget *top, const QString &where)
{
	QStringList out;
	auto add = [&](const QWidget *w, const QString &problem) {
		out << QStringLiteral("%1：%2 %3").arg(where, Describe(w), problem);
	};
	QList<QWidget *> all = top->findChildren<QWidget *>();
	all.prepend(top);
	for (QWidget *w : all) {
		if (!w->isVisibleTo(top) || (w != top && (w->isWindow() || w->window() != top)) || Internal(w))
			continue;
		if (w->width() <= 1 || w->height() <= 1) {
			if (!w->inherits("QSplitterHandle") && (w->layout() || !TextProblem(w).isEmpty()))
				add(w, QStringLiteral("沒有大小，看不到"));
			continue;
		}
		if (const QString p = TextProblem(w); !p.isEmpty())
			add(w, p);

		// 子元件：不能超出外框，也不能互相蓋住
		if (qobject_cast<QAbstractScrollArea *>(w) || qobject_cast<QTabWidget *>(w) || qobject_cast<QStackedWidget *>(w) ||
		    qobject_cast<QComboBox *>(w) || qobject_cast<QAbstractSpinBox *>(w) || qobject_cast<QTabBar *>(w) || qobject_cast<Display *>(w))
			continue;
		const bool viewport = qobject_cast<QAbstractScrollArea *>(w->parentWidget()) != nullptr; // 可以上下捲動
		QList<QWidget *> kids;
		for (QObject *o : w->children()) {
			auto *k = qobject_cast<QWidget *>(o);
			if (k && !k->isWindow() && k->isVisibleTo(top) && !Internal(k) && k->width() > 1 && k->height() > 1)
				kids << k;
		}
		for (int i = 0; i < kids.size(); i++) {
			const QRect r = kids[i]->geometry();
			if (!viewport && !w->rect().adjusted(-1, -1, 1, 1).contains(r))
				add(kids[i], QStringLiteral("超出外框（%1,%2 %3×%4，外框 %5×%6）")
						     .arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()).arg(w->width()).arg(w->height()));
			for (int j = i + 1; j < kids.size(); j++) {
				const QRect both = r.intersected(kids[j]->geometry());
				if (both.width() > 1 && both.height() > 1)
					add(kids[i], QStringLiteral("和 %1 疊在一起（%2×%3）").arg(Describe(kids[j])).arg(both.width()).arg(both.height()));
			}
		}
	}
	return out;
}

QStringList AuditMenu(QMenu *menu, const QString &where)
{
	QStringList out;
	const QSize hint = menu->sizeHint();
	if (hint.width() > kSmallScreen.width() || hint.height() > kSmallScreen.height())
		out << QStringLiteral("%1：選單太大，小螢幕放不下（%2×%3）").arg(where).arg(hint.width()).arg(hint.height());
	int items = 0;
	for (QAction *a : menu->actions()) {
		if (!a->isVisible())
			continue;
		if (a->isSeparator())
			continue;
		items++;
		if (a->text().trimmed().isEmpty())
			out << QStringLiteral("%1：有一項沒有文字").arg(where);
		if (a->menu())
			out += AuditMenu(a->menu(), where + QStringLiteral("＞") + a->text());
	}
	if (items == 0)
		out << QStringLiteral("%1：選單是空的").arg(where);
	if (menu->isVisible()) {
		const QScreen *sc = menu->screen();
		if (sc && !sc->geometry().contains(menu->geometry()))
			out << QStringLiteral("%1：選單超出螢幕").arg(where);
		for (QAction *a : menu->actions())
			if (a->isVisible() && !menu->rect().contains(menu->actionGeometry(a)))
				out << QStringLiteral("%1：「%2」超出選單").arg(where, a->text());
	}
	return out;
}

void RunUiAudit(Engine &engine, MainWindow *window, const QString &shotsDir,
		const std::function<void(const QString &, bool, const QString &)> &report)
{
	auto check = [&](const QString &item, QStringList problems, const QString &ok = QString()) {
		problems.removeDuplicates();
		const int n = (int)problems.size();
		report(item, n == 0, n == 0 ? ok : QStringLiteral("%1 個問題：").arg(n) + problems.mid(0, 12).join(QStringLiteral("；")));
	};

	auto reload = [&] {
		window->SourcesChanged();
		window->RebuildOverlayButtons();
		window->RebuildOverlayList();
	};

	// ---------------------------------------------------------------- 測試內容：場景多、名稱長
	std::vector<std::string> inputs, overlays;
	const std::string previewBefore = engine.Preview() ? engine.Preview()->uid : std::string();
	const char *sceneNames[] = {"開場",   "主持人單機",         "雙人訪談（左右各半）", "產品特寫", "投影片",
				    "觀眾席", "中場休息 Break Time", "很長很長的場景名稱測試 Long Scene Name 1234567890", "抽獎", "片尾", "備用"};
	const char *colors[] = {"", "#2563a8", "#6b3fa0", "", "#b45a14", "#0f7285", "", "#8a6d10", "#a8326b", "#f2f2f2", "#5a6072"};
	Input *first = nullptr;
	for (size_t i = 0; i < std::size(sceneNames); i++) {
		Input *s = engine.CreateScene(sceneNames[i]);
		if (!s)
			continue;
		s->buttonColor = colors[i];
		inputs.push_back(s->uid);
		if (!first)
			first = s;
	}
	const char *sourceNames[] = {"攝影機 1", "擷取卡 HDMI", "筆電畫面", "很長很長的訊號源名稱測試 Long Source Name 1234567890", "背景圖"};
	std::vector<Input *> sources;
	for (size_t i = 0; i < std::size(sourceNames); i++) {
		obs_data_t *d = obs_data_create();
		obs_data_set_int(d, "color", 0xFF804020 + (long long)i * 0x1500);
		obs_data_set_int(d, "width", 1920);
		obs_data_set_int(d, "height", 1080);
		// 其中一個是影片（按鍵下面多一排播放控制，格子比較高），檔案不存在也沒關係
		obs_data_set_bool(d, "is_local_file", true);
		Input *in = engine.AddInput(i == 2 ? "ffmpeg_source" : "color_source_v3", sourceNames[i], d);
		obs_data_release(d);
		if (!in)
			continue;
		in->buttonColor = i == 1 ? "#2563a8" : i == 4 ? "#8a6d10" : "";
		sources.push_back(in);
		inputs.push_back(in->uid);
	}
	for (Input *in : sources)
		if (first)
			engine.AddSourceToScene(first, in);
	const char *kinds[][2] = {{"lower", "姓名條"}, {"clock", "時鐘"}, {"ticker", "很長很長的跑馬燈名稱測試 Long Ticker Name"}, {"text", "文字"}};
	for (const auto &k : kinds) {
		GraphicSpec g;
		g.kind = k[0];
		g.text1 = "Meikou";
		ApplyGraphicDefaults(g);
		if (Overlay *ov = engine.AddOverlay(g, k[1])) {
			ov->buttonColor = std::string(k[0]) == "clock" ? "#6b3fa0" : "";
			overlays.push_back(ov->uid);
			if (first)
				engine.AddOverlayToScene(first, ov);
		}
	}
	reload();
	if (first)
		window->SelectScene(first->uid);

	// ---------------------------------------------------------------- 主視窗
	auto *tabs = window->findChild<QTabWidget *>();
	auto *bottom = window->findChild<QSplitter *>(QStringLiteral("bottomSplit"));
	auto *rows = window->findChild<QSplitter *>(QStringLiteral("rowsSplit"));
	auto *mainSplit = window->findChild<QSplitter *>(QStringLiteral("mainSplit"));
	auto setView = [&](bool grid) {
		for (QPushButton *b : window->findChildren<QPushButton *>(QStringLiteral("viewBtn")))
			if (b->property("grid").toBool() == grid)
				b->click();
		Settle(30);
	};
	const QSize sizeBefore = window->size();
	const bool gridBefore = [&] {
		for (QPushButton *b : window->findChildren<QPushButton *>(QStringLiteral("viewBtn")))
			if (b->property("grid").toBool() && b->isChecked())
				return true;
		return false;
	}();
	QStringList bad;
	if (!tabs || !bottom || !rows || !mainSplit)
		bad << QStringLiteral("找不到主視窗的區塊");
	const QSize smallest = window->minimumSizeHint().expandedTo(window->minimumSize());
	if (smallest.width() > kSmallScreen.width() || smallest.height() > kSmallScreen.height())
		bad << QStringLiteral("主視窗最小也要 %1×%2，放大 150% 的筆電螢幕放不下").arg(smallest.width()).arg(smallest.height());
	const QList<int> bottomBefore = bottom ? bottom->sizes() : QList<int>(), rowsBefore = rows ? rows->sizes() : QList<int>();
	const QList<int> mainBefore = mainSplit ? mainSplit->sizes() : QList<int>();
	auto tour = [&](const QString &where) {
		for (int i = 0; i < tabs->count(); i++) {
			tabs->setCurrentIndex(i);
			Settle(40);
			bad += AuditWidget(window, where + u'／' + tabs->tabText(i));
		}
		tabs->setCurrentIndex(0);
	};
	if (bad.isEmpty() || (tabs && bottom && rows && mainSplit)) {
		for (const QSize &size : {smallest, kSmallScreen, QSize(1366, 728), QSize(1600, 940), QSize(1920, 1040)}) {
			window->resize(size);
			Settle(60);
			const QString name = QStringLiteral("%1×%2").arg(window->width()).arg(window->height());
			for (const bool grid : {false, true}) {
				setView(grid);
				tour(name + (grid ? QStringLiteral(" 表格") : QStringLiteral(" 清單")));
				if (size == kSmallScreen || size == QSize(1600, 940))
					Shot(window, shotsDir, QStringLiteral("audit-%1-%2").arg(size.width()).arg(grid ? QStringLiteral("grid") : QStringLiteral("list")));
			}
		}
		window->resize(1600, 940);
		Settle(60);
		for (const bool grid : {false, true}) {
			setView(grid);
			const QString view = grid ? QStringLiteral(" 表格") : QStringLiteral(" 清單");
			bottom->setSizes({10, 4000});
			rows->setSizes({4000, 10});
			tour(QStringLiteral("來源欄最窄") + view);
			rows->setSizes({10, 4000});
			tour(QStringLiteral("場景欄最窄") + view);
			Shot(window, shotsDir, grid ? QStringLiteral("audit-narrow-grid") : QStringLiteral("audit-narrow-list"));
			bottom->setSizes({4000, 10});
			tour(QStringLiteral("功能區最窄") + view);
			bottom->setSizes(bottomBefore);
			rows->setSizes(rowsBefore);
			mainSplit->setSizes({10, 4000});
			tour(QStringLiteral("下方最高") + view);
			mainSplit->setSizes({4000, 10});
			tour(QStringLiteral("下方最矮") + view);
			mainSplit->setSizes(mainBefore);
		}
		for (int i = 0; i < tabs->count(); i++) {
			tabs->setCurrentIndex(i);
			Settle(60);
			Shot(window, shotsDir, QStringLiteral("audit-tab%1").arg(i + 1));
		}
		tabs->setCurrentIndex(0);
	}
	check(QStringLiteral("主視窗：5 種大小、4 個分頁、清單與表格、各區拉到最窄最矮"), bad, QStringLiteral("最小 %1×%2").arg(smallest.width()).arg(smallest.height()));

	// 頂列文字最長的時候（直播中、錄影中、查到新版、手機斷線）
	{
		auto longest = [&] {
			window->liveLabel_->setText(QStringLiteral("● LIVE 12:34:56"));
			window->recText_[1] = QStringLiteral("● REC 12:34:56");
			window->recText_[0] = QStringLiteral("● REC 12:34:56　123456 MB");
			window->statsText_[0] = QStringLiteral("CPU 100%　59.9 fps　渲染掉格 12345　編碼掉格 12345");
			window->statsText_[1] = QStringLiteral("CPU 100%　60 fps　掉格 24690");
			window->updateText_[0] = QStringLiteral("有新版 2.0.0-m2.999");
			window->updateText_[1] = QStringLiteral("有新版");
			window->updateBtn_->setVisible(true);
			window->phoneText_[0] = QStringLiteral("● 手機斷線，備用影片播出中");
			window->phoneText_[1] = QStringLiteral("● 手機斷線");
			window->FitTopBar();
			window->autoButton_->setText(QStringLiteral("撤回 AUTO"));
		};
		QStringList top;
		for (const QSize &size : {kSmallScreen, QSize(1600, 940)}) {
			window->resize(size);
			Settle(60);
			longest(); // 每秒會更新一次，所以改完文字馬上檢查
			Settle(1);
			if (window->width() > size.width())
				top << QStringLiteral("文字最長時視窗被撐寬成 %1").arg(window->width());
			top += AuditWidget(window, QStringLiteral("%1×%2").arg(window->width()).arg(window->height()));
			Shot(window, shotsDir, QStringLiteral("audit-topbar-%1").arg(size.width()));
		}
		window->updateBtn_->setVisible(false);
		window->UpdatePhoneButton();
		window->UpdateStats();
		check(QStringLiteral("頂列：直播、錄影、新版、手機斷線同時出現"), top);
	}
	// 反覆切換排列、換場景、改顏色：按鍵數量要一直正確，不能殘留或消失
	{
		QStringList wrong;
		const auto scenes = engine.Scenes();
		std::vector<std::string> colorsBefore;
		for (Input *sc : scenes)
			colorsBefore.push_back(sc->buttonColor);
		auto count = [&](const char *name) { return window->findChildren<QPushButton *>(QString::fromLatin1(name)).size(); };
		const auto layers = first ? engine.SceneLayers(first).size() : 0;
		for (int i = 0; i < 40 && !scenes.empty(); i++) {
			setView(i % 2 == 0);
			window->SelectScene(scenes[i % scenes.size()]->uid);
			window->SetButtonColor(scenes[i % scenes.size()]->uid, i % 3 ? "#2563a8" : "");
			if (i % 10 == 9) {
				window->SelectScene(first->uid);
				Settle(30);
				if (count("sceneButton") != (qsizetype)scenes.size() || count("busButton") + count("ovlButton") != (qsizetype)layers)
					wrong << QStringLiteral("第 %1 次：場景 %2／%3、來源 %4／%5")
							 .arg(i + 1).arg(count("sceneButton")).arg(scenes.size())
							 .arg(count("busButton") + count("ovlButton")).arg(layers);
			}
		}
		for (size_t i = 0; i < scenes.size(); i++)
			scenes[i]->buttonColor = colorsBefore[i];
		check(QStringLiteral("反覆切換排列、場景、按鍵顏色 40 次"), wrong, QStringLiteral("%1 個場景").arg(scenes.size()));
	}
	// 換順序：用滑鼠拖曳、用右鍵選單。按鍵順序、快捷鍵、實際圖層三者要一直一致
	if (first) {
		QStringList wrong;
		window->resize(1600, 940);
		window->SelectScene(first->uid);
		int drags = 0;
		auto names = [&](const char *name) { // 畫面上的按鍵，依照排列的位置
			QList<QPushButton *> list;
			for (QPushButton *b : window->findChildren<QPushButton *>(QString::fromLatin1(name)))
				list << b;
			std::stable_sort(list.begin(), list.end(), [&](QPushButton *a, QPushButton *b) {
				const QPoint pa = a->mapTo(window, QPoint(0, 0)), pb = b->mapTo(window, QPoint(0, 0));
				return std::abs(pa.y() - pb.y()) > 4 ? pa.y() < pb.y() : pa.x() < pb.x();
			});
			return list;
		};
		auto id = [](const QPushButton *b) { return b->property("uid").toString(); };
		auto ids = [&](const char *name) {
			QStringList out;
			for (QPushButton *b : names(name))
				out << id(b);
			return out;
		};
		auto expected = [&](const char *name) { // 引擎裡真正的順序
			QStringList out;
			if (QLatin1String(name) == QLatin1String("sceneButton")) {
				for (Input *sc : engine.Scenes())
					out << QString::fromStdString(sc->uid);
			} else {
				for (const auto &l : engine.SceneLayers(first))
					if (l.isOverlay == (QLatin1String(name) == QLatin1String("ovlButton")))
						out << QString::fromStdString(l.uid);
			}
			return out;
		};
		auto stack = [&] { // 整個場景由上到下，加上顯示或隱藏
			QStringList out;
			for (const auto &l : engine.SceneLayers(first))
				out << QString::fromStdString(l.uid) + (l.visible ? QStringLiteral("+") : QStringLiteral("-"));
			return out;
		};
		auto mouse = [](QWidget *w, QEvent::Type type, const QPoint &global, Qt::MouseButton button, Qt::MouseButtons buttons) {
			QMouseEvent e(type, w->mapFromGlobal(QPointF(global)), QPointF(global), button, buttons, Qt::NoModifier);
			QApplication::sendEvent(w, &e);
		};
		// 按住 b 拖到 to 再放開；shot 不是空的就在放開前拍一張
		auto drag = [&](QPushButton *b, const QPoint &to, const QString &shot = QString()) {
			drags++;
			QPointer<QPushButton> alive = b;
			const QPoint from = b->mapToGlobal(QPoint(40, b->height() / 2));
			mouse(b, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
			for (int i = 1; i <= 4 && alive; i++)
				mouse(b, QEvent::MouseMove, from + (to - from) * i / 4, Qt::NoButton, Qt::LeftButton);
			if (!shot.isEmpty() && alive) {
				Settle(40);
				bool marker = false;
				for (QWidget *m : window->findChildren<QWidget *>(QStringLiteral("rowMarker")))
					marker = marker || m->isVisible();
				if (!marker)
					wrong << QStringLiteral("拖曳時沒有顯示會插入的位置");
				Shot(window, shotsDir, shot);
			}
			if (alive)
				mouse(b, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
			Arranged();
		};
		auto edge = [](QPushButton *b, bool after, bool grid) { // 這一格的前緣或後緣
			QWidget *cell = b->parentWidget()->objectName() == QLatin1String("rowInner") ? b : b->parentWidget(); // 影片包在方塊裡
			return cell->mapToGlobal(grid ? QPoint(after ? cell->width() - 6 : 6, cell->height() / 2)
						      : QPoint(cell->width() / 2, after ? cell->height() - 4 : 4));
		};
		auto lampsSame = [&](const std::string &pvw, const QString &when) {
			if ((engine.Preview() ? engine.Preview()->uid : std::string()) != pvw)
				wrong << QStringLiteral("%1：拖曳時不小心切換了場景").arg(when);
		};
		for (const bool grid : {false, true}) {
			setView(grid);
			Arranged();
			const QString view = grid ? QStringLiteral("表格") : QStringLiteral("清單");
			for (const auto &kind : {std::pair<const char *, const char *>{"sceneButton", "場景"}, {"busButton", "訊號源"}, {"ovlButton", "疊加"}}) {
				const QString what = view + QString::fromUtf8(kind.second);
				// 往前、往後、移到最前、移到最後、相鄰互換、原地不動
				const int moves[][3] = {{2, 0, 0}, {0, 2, 1}, {3, 1, 0}, {1, 2, 1}, {1, 3, 1}, {2, 1, 0}, {1, 1, 1}, {1, 2, 0}};
				for (const auto &mv : moves) {
					const auto buttons = names(kind.first);
					if (buttons.size() < 4) {
						wrong << QStringLiteral("%1：只有 %2 個按鍵").arg(what).arg(buttons.size());
						break;
					}
					const int from = mv[0], target = mv[1];
					const bool after = mv[2] != 0;
					for (QPushButton *b : {buttons[from], buttons[target]})
						for (QWidget *p = b->parentWidget(); p; p = p->parentWidget())
							if (auto *sa = qobject_cast<QScrollArea *>(p))
								sa->ensureWidgetVisible(b, 0, 30);
					QStringList want = ids(kind.first);
					const QString moved = want.takeAt(from);
					int at = target + (after ? 1 : 0);
					if (at > from)
						at--;
					want.insert(at, moved);
					const std::string pvw = engine.Preview() ? engine.Preview()->uid : std::string();
					QStringList visible = stack();
					visible.sort();
					drag(buttons[from], edge(buttons[target], after, grid),
					     &mv == &moves[0] ? QStringLiteral("audit-drag-%1-%2").arg(QString::fromLatin1(kind.first)).arg(grid) : QString());
					QStringList visibleAfter = stack();
					visibleAfter.sort();
					if (ids(kind.first) != want || expected(kind.first) != want)
						wrong << QStringLiteral("%1：第 %2 個拖到第 %3 個%4，順序不對").arg(what).arg(from + 1).arg(target + 1)
								 .arg(after ? QStringLiteral("後面") : QStringLiteral("前面"));
					if (visible != visibleAfter)
						wrong << QStringLiteral("%1：拖曳時不小心改了顯示或隱藏").arg(what);
					lampsSame(pvw, what);
				}
				// 拖到區塊外面放開＝取消
				const QStringList before = ids(kind.first);
				drag(names(kind.first)[0], window->mapToGlobal(QPoint(window->width() / 2, 60)));
				if (ids(kind.first) != before || expected(kind.first) != before)
					wrong << QStringLiteral("%1：拖到外面放開，順序卻變了").arg(what);
			}
			// 跨段：訊號源拖到第一個疊加的前面＝蓋在所有疊加上面；疊加拖到最後一個訊號源後面＝最下層
			auto layers = [&] { return engine.SceneLayers(first); };
			window->RebuildBus();
			Arranged();
			drag(names("busButton").back(), edge(names("ovlButton").front(), false, grid));
			const QString up = ids("busButton").front();
			if (QString::fromStdString(layers().front().uid) != up || layers().front().isOverlay)
				wrong << QStringLiteral("%1：訊號源拖到疊加上面，沒有變成最上層").arg(view);
			drag(names("ovlButton").back(), edge(names("busButton").back(), true, grid));
			if (!layers().back().isOverlay)
				wrong << QStringLiteral("%1：疊加拖到訊號源下面，沒有變成最下層").arg(view);
			Shot(window, shotsDir, QStringLiteral("audit-layers-%1").arg(grid));
			if (ids("busButton") != expected("busButton") || ids("ovlButton") != expected("ovlButton"))
				wrong << QStringLiteral("%1：跨段拖曳後清單和實際圖層不同").arg(view);
			// 還原成疊加在上、訊號源在下
			const auto now = layers();
			for (auto it = now.rbegin(); it != now.rend(); ++it)
				if (it->isOverlay)
					engine.LayerOrderIn(first, it->id, OBS_ORDER_MOVE_TOP);
			window->RebuildBus();
			Arranged();
		}

		// 右鍵選單：上一層、下一層、最上層、最下層
		auto choose = [&](QPushButton *b, const QString &item) {
			bool enabled = false, seen = false;
			QTimer timer;
			QObject::connect(&timer, &QTimer::timeout, window, [&] {
				auto *m = qobject_cast<QMenu *>(QApplication::activePopupWidget());
				if (!m)
					return;
				timer.stop();
				for (QAction *a : m->actions()) {
					if (a->text() != item)
						continue;
					seen = true;
					enabled = a->isEnabled();
					if (enabled) {
						m->setActiveAction(a);
						QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
						QApplication::sendEvent(m, &press);
						return;
					}
				}
				m->close();
			});
			timer.start(20);
			emit b->customContextMenuRequested(b->rect().center());
			timer.stop();
			Arranged();
			if (!seen)
				wrong << QStringLiteral("右鍵選單沒有「%1」").arg(item);
			return enabled;
		};
		for (const auto &kind : {std::pair<const char *, const char *>{"sceneButton", "場景"}, {"busButton", "訊號源"}, {"ovlButton", "疊加"}}) {
			const QString what = QString::fromUtf8(kind.second);
			struct Step {
				const char *item;
				int from, to; // -1＝最後一個
			};
			for (const Step &s : {Step{"上一層", 2, 1}, {"下一層", 0, 1}, {"移到最下層", 1, -1}, {"移到最上層", 2, 0}, {"上一層", 1, 0}}) {
				const QString item = QString::fromUtf8(s.item);
				QStringList want = ids(kind.first);
				const QString moved = want.takeAt(s.from);
				want.insert(s.to < 0 ? want.size() : s.to, moved);
				if (!choose(names(kind.first)[s.from], item))
					wrong << QStringLiteral("%1右鍵「%2」不能按").arg(what, item);
				if (ids(kind.first) != want || expected(kind.first) != want)
					wrong << QStringLiteral("%1右鍵「%2」後順序不對").arg(what, item);
			}
		}
		if (choose(names("sceneButton").front(), QStringLiteral("上一層")) || choose(names("sceneButton").back(), QStringLiteral("下一層")))
			wrong << QStringLiteral("場景已經在兩端，還能再往外移");
		// 訊號源已經是第一個，但疊加還在上面：再按上一層要跨過疊加，一直到真正的最上層
		for (int i = 0; i < 10 && choose(names("busButton").front(), QStringLiteral("上一層")); i++)
			;
		if (engine.SceneLayers(first).front().isOverlay)
			wrong << QStringLiteral("訊號源一直按上一層，到不了最上層");

		// 換過順序之後，F1 到 F3 仍然對應畫面上的第 1 到第 3 個場景
		const auto scenesNow = names("sceneButton");
		for (int i = 0; i < 3 && i < scenesNow.size(); i++) {
			const QString want = id(scenesNow[i]);
			if (QString::fromStdString(engine.Program() ? engine.Program()->uid : std::string()) == want)
				continue; // 播出中的場景只選取，不會進預覽
			for (QShortcut *sc : window->findChildren<QShortcut *>())
				if (sc->key() == QKeySequence(Qt::Key_F1 + i))
					emit sc->activated();
			if (!engine.Preview() || QString::fromStdString(engine.Preview()->uid) != want)
				wrong << QStringLiteral("F%1 沒有對應到第 %1 個場景").arg(i + 1);
		}
		// 一般的點擊（手稍微抖一下）仍然是點擊
		window->SelectScene(first->uid);
		for (QPushButton *b : names("sceneButton")) {
			if (id(b) == QString::fromStdString(first->uid) || (engine.Program() && id(b) == QString::fromStdString(engine.Program()->uid)))
				continue;
			const QString want = id(b);
			const QPoint at = b->mapToGlobal(QPoint(40, 15));
			mouse(b, QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
			mouse(b, QEvent::MouseMove, at + QPoint(2, 1), Qt::NoButton, Qt::LeftButton);
			mouse(b, QEvent::MouseButtonRelease, at + QPoint(2, 1), Qt::LeftButton, Qt::NoButton);
			Arranged();
			if (!engine.Preview() || QString::fromStdString(engine.Preview()->uid) != want)
				wrong << QStringLiteral("點場景沒有放到預覽");
			break;
		}
		window->SelectScene(first->uid);
		check(QStringLiteral("拖曳與右鍵換順序：場景、訊號源、疊加（清單與表格），編號與實際圖層一致"), wrong, QStringLiteral("拖曳 %1 次").arg(drags));
	}
	window->resize(sizeBefore);
	setView(gridBefore);
	Settle(60);

	// ---------------------------------------------------------------- 選單
	bad.clear();
	int menus = 0;
	for (QPushButton *b : window->findChildren<QPushButton *>()) {
		if (!b->menu() || !b->isVisible())
			continue;
		QMenu *m = b->menu();
		m->popup(b->mapToGlobal(QPoint(0, b->height())));
		Settle(60);
		bad += AuditMenu(m, b->text());
		Shot(m, shotsDir, QStringLiteral("audit-menu%1").arg(++menus));
		m->close();
		Settle(20);
	}
	// 右鍵選單會停在 exec()，所以先排好「檢查完就關掉」
	auto context = [&](const char *objectName, const QString &name) {
		QPushButton *target = nullptr;
		for (QPushButton *b : window->findChildren<QPushButton *>(QString::fromLatin1(objectName)))
			if (b->isVisible() && !target)
				target = b;
		if (!target) {
			bad << QStringLiteral("%1：找不到按鍵").arg(name);
			return;
		}
		bool seen = false;
		QTimer timer;
		QObject::connect(&timer, &QTimer::timeout, window, [&] {
			auto *m = qobject_cast<QMenu *>(QApplication::activePopupWidget());
			if (!m)
				return;
			seen = true;
			bad += AuditMenu(m, name);
			Shot(m, shotsDir, QStringLiteral("audit-menu%1").arg(++menus));
			timer.stop();
			m->close();
		});
		timer.start(80);
		emit target->customContextMenuRequested(target->rect().center());
		timer.stop();
		if (!seen)
			bad << QStringLiteral("%1：右鍵選單沒有出現").arg(name);
	};
	context("sceneButton", QStringLiteral("場景右鍵"));
	context("busButton", QStringLiteral("訊號源右鍵"));
	context("ovlButton", QStringLiteral("疊加右鍵"));
	check(QStringLiteral("每個功能表與右鍵選單"), bad, QStringLiteral("%1 個選單").arg(menus));

	// ---------------------------------------------------------------- 對話視窗
	bad.clear();
	int dialogs = 0;
	auto auditDialog = [&](QWidget *d, const QString &name) {
		dialogs++;
		const QSize opened = d->size(), least = d->minimumSizeHint().expandedTo(d->minimumSize());
		if (least.width() > kSmallScreen.width() || least.height() > kSmallScreen.height())
			bad << QStringLiteral("%1：最小也要 %2×%3，小螢幕放不下").arg(name).arg(least.width()).arg(least.height());
		auto pages = [&](const QString &where) {
			auto *tw = d->findChild<QTabWidget *>();
			for (int i = 0; i < (tw ? tw->count() : 1); i++) {
				if (tw)
					tw->setCurrentIndex(i);
				Settle(60);
				bad += AuditWidget(d, tw ? where + u'／' + tw->tabText(i) : where);
				Shot(d, shotsDir, QStringLiteral("audit-dialog%1%2").arg(dialogs).arg(tw ? QStringLiteral("-%1").arg(i + 1) : QString()));
			}
			if (tw)
				tw->setCurrentIndex(0);
		};
		pages(name);
		d->resize(least);
		Settle(60);
		bad += AuditWidget(d, name + QStringLiteral("（縮到最小）"));
		d->resize(opened);
	};
	// 會停在 exec() 的視窗：打開後由計時器檢查，再關掉
	auto modal = [&](const QString &name, const std::function<void()> &open) {
		bool seen = false, busy = false;
		QTimer timer;
		QObject::connect(&timer, &QTimer::timeout, window, [&] {
			auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
			if (!d || busy)
				return;
			busy = seen = true;
			timer.stop();
			auditDialog(d, name);
			d->reject();
		});
		timer.start(200);
		open();
		if (!seen)
			bad << QStringLiteral("%1：視窗沒有出現").arg(name);
	};
	modal(QStringLiteral("更新歷程"), [&] { ShowChangelogDialog(window); });
	modal(QStringLiteral("關於"), [&] { ShowAboutDialog(window); });
	modal(QStringLiteral("手機攝影機"), [&] { window->ShowPhoneDialog(); });
	for (const auto &k : {std::pair<const char *, const char *>{"logo", "台標"}, {"lower", "姓名條"}, {"ticker", "跑馬燈"},
			      {"clock", "時鐘"}, {"image", "圖片疊加"}, {"text", "文字疊加"}}) {
		GraphicSpec g;
		g.kind = k.first;
		g.text1 = "王小明";
		g.text2 = "主持人";
		ApplyGraphicDefaults(g);
		OverlayDialog dlg(g, QString::fromUtf8(k.second), window);
		dlg.show();
		Settle(100);
		auditDialog(&dlg, QString::fromUtf8(k.second));
	}
	if (!sources.empty())
		modal(QStringLiteral("訊號源設定"), [&] { window->EditSource(sources.front()->uid); });
	struct Kind {
		const char *id, *name;
	};
	const Kind kindsOfSource[] = {
		{"ffmpeg_source", "影片／網路影片設定"},
		{platform::kText, "文字設定"},
		{"image_source", "圖片設定"},
#ifndef __APPLE__ // Mac 會跳出系統的螢幕錄製、攝影機授權視窗，測試機沒有人可以按
		{platform::kScreen, "螢幕擷取設定"},
		{platform::kCamera, "攝影機設定"},
		{platform::kWindow, "視窗擷取設定"},
#endif
	};
	for (const Kind &k : kindsOfSource) {
		obs_source_t *s = k.id ? obs_source_create_private(k.id, "audit", nullptr) : nullptr;
		if (!s)
			continue;
		{
			PropertiesDialog dlg(s, QStringLiteral("設定：%1").arg(QString::fromUtf8(k.name)), window);
			dlg.show();
			Settle(150);
			auditDialog(&dlg, QString::fromUtf8(k.name));
		}
		obs_source_release(s);
	}
	if (!sources.empty()) {
		VideoEffectsDialog dlg(sources.front()->source, QStringLiteral("很長很長的訊號源名稱測試 Long Source Name"), window);
		dlg.show();
		Settle(100);
		auditDialog(&dlg, QStringLiteral("畫面效果"));
	}
	for (const auto &in : engine.Inputs()) {
		if (!in->audioOnly)
			continue;
		AudioEffectsDialog dlg(in->source, QString::fromUtf8(in->name.c_str()), window);
		dlg.show();
		Settle(100);
		auditDialog(&dlg, QStringLiteral("聲音效果"));
		break;
	}
	{
		BackupDialog dlg(BackupSettings(), window);
		dlg.show();
		Settle(100);
		auditDialog(&dlg, QStringLiteral("斷線備用影片"));
	}
	if (!IsStoreEdition()) {
		UpdateDialog dlg(window, false);
		ReleaseInfo rel;
		rel.version = QStringLiteral("2.0.0-m2.9999");
		rel.notes = QStringLiteral("- 測試內容");
		rel.assetName = QStringLiteral("MeikouLiveStudio-2.0.0-m2.9999-Windows-x64-Setup.exe");
		dlg.ShowRelease(rel);
		dlg.show();
		Settle(100);
		auditDialog(&dlg, QStringLiteral("檢查更新"));
	}
	window->OpenMeetingDialog();
	Settle(200);
	for (QDialog *d : window->findChildren<QDialog *>())
		if (d->isVisible() && d->inherits("meikou::MeetingDialog")) {
			auditDialog(d, QStringLiteral("會議模式"));
			d->close();
		}
	check(QStringLiteral("每個對話視窗（打開時與縮到最小）"), bad, QStringLiteral("%1 個視窗").arg(dialogs));

	// ---------------------------------------------------------------- 收尾
	for (const auto &uid : overlays)
		engine.RemoveOverlay(uid);
	for (const auto &uid : inputs)
		engine.RemoveInput(uid);
	reload();
	if (engine.FindInput(previewBefore))
		window->SelectScene(previewBefore);
	Settle(100);
}

int RunUiCheck(const QString &configDir, const QString &shotsDir)
{
	QDir().mkpath(shotsDir);
	int failed = 0;
	Engine engine;
	std::string error;
	if (!engine.Startup(configDir.toUtf8().toStdString(), 30, 1, error)) {
		blog(LOG_ERROR, "[uicheck] %s", error.c_str());
		return 1;
	}
	engine.CreateDefaultAudio();
	{
		Target yt, custom; // 一個填好的（收合）、一個沒填完的（展開）
		yt.name = "YouTube";
		yt.server = "rtmp://a.rtmp.youtube.com/live2";
		yt.key = "abcd";
		custom.name = "自訂 RTMP／RTMPS";
		engine.Targets() = {yt, custom};
		MainWindow window(engine, QDir(configDir).filePath(QStringLiteral("project.json")));
		window.resize(1600, 940);
		window.show();
		Settle(800);
		RunUiAudit(engine, &window, shotsDir, [&](const QString &item, bool ok, const QString &detail) {
			failed += ok ? 0 : 1;
			blog(ok ? LOG_INFO : LOG_WARNING, "[uicheck] %s: %s %s", ok ? "PASS" : "FAIL", item.toUtf8().constData(),
			     detail.toUtf8().constData());
		});
		window.close();
	}
	engine.Shutdown();
	return failed;
}

} // namespace meikou
