#pragma once

#include "RowButton.hpp"

#include <QCursor>
#include <QGridLayout>
#include <QLabel>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>

#include <functional>
#include <utility>
#include <vector>

namespace meikou {

// 用滑鼠拖曳場景、訊號源、疊加的按鍵來換順序（清單與表格兩種排列都可以）。
// 拖曳中：原本的按鍵變淡、游標旁跟著半透明的按鍵、放開後會插入的位置顯示一條亮線；
// 靠近上下邊緣自動捲動。在區塊外面放開、或拖曳中按右鍵＝取消。
// 只處理畫面上的操作；真正換順序由 drop 交給引擎，而且是在滑鼠事件結束之後才做（重建清單會刪掉按鍵）。
class RowDrag : public QObject {
public:
	// 放到第 section 段、排在第 index 個（不算被拖曳的那一個，0＝最前面）
	using DropFn = std::function<void(QPushButton *dragged, int section, int index)>;

	RowDrag(QScrollArea *area, std::vector<QGridLayout *> sections, std::function<bool()> grid, DropFn drop)
		: QObject(area),
		  area_(area),
		  sections_(std::move(sections)),
		  grid_(std::move(grid)),
		  drop_(std::move(drop))
	{
		ghost_ = new QLabel(area->viewport());
		ghost_->setObjectName(QStringLiteral("rowGhost"));
		ghost_->setAttribute(Qt::WA_TransparentForMouseEvents);
		ghost_->hide();
		marker_ = new Marker(area->widget());
		marker_->setObjectName(QStringLiteral("rowMarker"));
		marker_->setAttribute(Qt::WA_TransparentForMouseEvents);
		marker_->hide();
		timer_.setInterval(30);
		connect(&timer_, &QTimer::timeout, this, [this] { AutoScroll(); });
	}

	void Attach(RowButton *b)
	{
		b->onDragMove = [this, b](const QPoint &global) { Move(b, global); };
		b->onDragEnd = [this](bool dropped) { End(dropped); };
	}

private:
	struct Marker : QWidget {
		using QWidget::QWidget;
		void paintEvent(QPaintEvent *) override
		{
			QPainter p(this);
			p.setRenderHint(QPainter::Antialiasing);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(90, 190, 255));
			p.drawRoundedRect(QRectF(rect()), 2, 2);
		}
	};

	struct Cell {
		QWidget *widget;
		QRect rect;
	};

	// 這一段的每一格（不含「還沒有…」的說明文字）
	std::vector<Cell> Cells(int section) const
	{
		std::vector<Cell> out;
		QGridLayout *lay = sections_[(size_t)section];
		for (int i = 0; i < lay->count(); i++) {
			QWidget *w = lay->itemAt(i)->widget();
			if (w && !qobject_cast<QLabel *>(w))
				out.push_back({w, w->geometry()});
		}
		return out;
	}

	void Move(RowButton *b, const QPoint &global)
	{
		if (dragged_ != b) {
			dragged_ = b;
			if (QLayout *l = area_->widget()->layout())
				l->activate(); // 清單剛重建、電腦又很忙時，先把位置排好再算
			QPixmap shot = b->grab();
			QPixmap faded(shot.size());
			faded.setDevicePixelRatio(shot.devicePixelRatio());
			faded.fill(Qt::transparent);
			QPainter p(&faded);
			p.setOpacity(0.75);
			p.drawPixmap(0, 0, shot);
			p.end();
			ghost_->setPixmap(faded);
			ghost_->resize(b->size());
			grip_ = b->mapFromGlobal(global);
			b->setProperty("dragging", true);
			b->update();
			timer_.start();
		}
		at_ = global;
		Update();
	}

	void Update()
	{
		if (!dragged_) { // 拖曳到一半，清單因為別的原因重建了（例如遙控換場景）
			Clear();
			return;
		}
		const QPoint view = area_->viewport()->mapFromGlobal(at_);
		ghost_->move(view - grip_);
		ghost_->show();
		ghost_->raise();
		section_ = -1;
		marker_->hide();
		if (!area_->viewport()->rect().adjusted(-24, -24, 24, 24).contains(view))
			return; // 在區塊外面放開＝取消

		const QPoint p = area_->widget()->mapFromGlobal(at_);
		std::vector<std::vector<Cell>> all;
		for (int s = 0; s < (int)sections_.size(); s++)
			all.push_back(Cells(s));
		// 哪一段：離游標最近的那一段
		int section = -1, best = 0;
		for (int s = 0; s < (int)all.size(); s++) {
			if (all[s].empty())
				continue;
			int top = all[s].front().rect.top(), bottom = 0;
			for (const Cell &c : all[s])
				bottom = std::max(bottom, c.rect.bottom());
			const int away = p.y() < top ? top - p.y() : p.y() > bottom ? p.y() - bottom : 0;
			if (section < 0 || away < best) {
				section = s;
				best = away;
			}
		}
		if (section < 0)
			return;

		const std::vector<Cell> &cells = all[(size_t)section];
		const int n = (int)cells.size(), columns = grid_() ? 2 : 1;
		int insert = n;
		for (int i = 0; i < n; i += columns) {
			int bottom = cells[i].rect.bottom();
			if (i + 1 < n && columns == 2)
				bottom = std::max(bottom, cells[i + 1].rect.bottom());
			if (columns == 1) {
				if (p.y() < cells[i].rect.center().y()) {
					insert = i;
					break;
				}
			} else if (p.y() <= bottom + 2) {
				insert = p.x() < cells[i].rect.center().x()                     ? i
					 : i + 1 >= n || p.x() < cells[i + 1].rect.center().x() ? i + 1
												: i + 2;
				break;
			}
		}

		// 亮線：清單畫在兩列中間，表格畫在兩格中間
		const bool after = insert == n || (columns == 2 && insert % 2 == 0 && insert > 0 && p.y() < cells[insert].rect.top());
		const QRect ref = cells[(size_t)(after ? insert - 1 : insert)].rect;
		if (columns == 1)
			marker_->setGeometry(ref.left(), (after ? ref.bottom() + 1 : ref.top() - 4), ref.width(), 4);
		else
			marker_->setGeometry(after ? ref.right() + 1 : ref.left() - 4, ref.top(), 4, ref.height());
		marker_->show();
		marker_->raise();

		section_ = section;
		index_ = insert;
		for (int i = 0; i < n; i++) // 換算成「不算自己」的位置
			if (cells[i].widget == dragged_ || cells[i].widget->isAncestorOf(dragged_))
				if (insert > i)
					index_--;
	}

	void AutoScroll()
	{
		if (!dragged_) {
			Clear();
			return;
		}
		const QPoint view = area_->viewport()->mapFromGlobal(at_);
		const int h = area_->viewport()->height(), edge = 22;
		const int step = view.y() < edge ? -9 : view.y() > h - edge ? 9 : 0;
		if (!step || view.x() < 0 || view.x() > area_->viewport()->width())
			return;
		QScrollBar *bar = area_->verticalScrollBar();
		const int before = bar->value();
		bar->setValue(before + step);
		if (bar->value() != before)
			Update();
	}

	void End(bool dropped)
	{
		const QPointer<QPushButton> b = dragged_;
		const int section = section_, index = index_;
		Clear();
		if (!dropped || !b || section < 0)
			return;
		QTimer::singleShot(0, this, [this, b, section, index] {
			if (b)
				drop_(b, section, index);
		});
	}

	void Clear()
	{
		timer_.stop();
		ghost_->hide();
		marker_->hide();
		if (dragged_) {
			dragged_->setProperty("dragging", false);
			dragged_->update();
		}
		dragged_ = nullptr;
		section_ = -1;
	}

	QScrollArea *area_;
	std::vector<QGridLayout *> sections_;
	std::function<bool()> grid_;
	DropFn drop_;
	QLabel *ghost_ = nullptr;
	QWidget *marker_ = nullptr;
	QTimer timer_;
	QPointer<QPushButton> dragged_;
	QPoint at_, grip_;
	int section_ = -1, index_ = 0;
};

} // namespace meikou
