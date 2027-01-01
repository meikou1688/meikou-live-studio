#pragma once

#include <QApplication>
#include <QColor>
#include <QContextMenuEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QPushButton>

#include <algorithm>
#include <functional>

namespace meikou {

// 場景、訊號源、疊加共用的按鈕（清單與表格兩種排列都用它）。
// 由左到右：燈號、小號的編號或快捷鍵、名稱（放不下用 … 省略）、眼睛（訊號源與疊加才有）。
// 狀態用外框加燈號表示，跟混音台的「靜音」同一種做法（property "state"：pgm＝紅、pvw＝綠、空白＝暗），
// 底色留給使用者自訂。property "selected"：正在編輯的那一個，左邊有黃色直條。
class RowButton : public QPushButton {
public:
	static constexpr int kHeight = 34; // 下面 2 像素是立體陰影
	RowButton(const QString &key, const QString &name, bool eye, QWidget *parent = nullptr)
		: QPushButton(name, parent),
		  key_(key),
		  eye_(eye)
	{
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setAccessibleName(name);
		setAttribute(Qt::WA_Hover);
	}

	// 名稱再長也不會把欄位撐寬
	QSize sizeHint() const override { return QSize(160, kHeight); }
	QSize minimumSizeHint() const override { return QSize(104, kHeight); }

	QColor color() const { return color_; }
	void setColor(const QColor &c) // 無效的顏色＝預設底色
	{
		if (color_ == c)
			return;
		color_ = c;
		update();
	}
	// 名稱右邊的小標籤（按鍵很窄時讓位給名稱，說明文字裡也有同樣的內容）
	void setBadge(const QString &badge) { badge_ = badge; }

	// 拖曳換順序（RowDrag 使用）：拖曳時不算點擊
	std::function<void(const QPoint &global)> onDragMove;
	std::function<void(bool dropped)> onDragEnd; // false＝取消

protected:
	void mousePressEvent(QMouseEvent *e) override
	{
		if (dragging_) { // 拖曳中按其他鍵＝取消
			EndDrag(false);
			return;
		}
		if (e->button() == Qt::LeftButton)
			pressAt_ = e->globalPosition().toPoint();
		QPushButton::mousePressEvent(e);
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		const QPoint at = e->globalPosition().toPoint();
		if (dragging_ && !(e->buttons() & Qt::LeftButton)) { // 放開的事件被別的視窗拿走了
			EndDrag(false);
			return;
		}
		if (!dragging_ && onDragMove && isDown() && (e->buttons() & Qt::LeftButton) &&
		    (at - pressAt_).manhattanLength() >= QApplication::startDragDistance()) {
			dragging_ = true;
			setDown(false);
			setCursor(Qt::ClosedHandCursor);
			onDragMove(pressAt_); // 從按下的那一點開始算，按鍵才會黏在游標上
		}
		if (dragging_) {
			onDragMove(at);
			return;
		}
		QPushButton::mouseMoveEvent(e);
	}
	void mouseReleaseEvent(QMouseEvent *e) override
	{
		if (dragging_) {
			if (e->button() == Qt::LeftButton)
				EndDrag(true);
			return;
		}
		QPushButton::mouseReleaseEvent(e);
	}
	bool event(QEvent *e) override
	{
		if (e->type() == QEvent::ContextMenu && dragging_) { // 拖曳中不要跳出選單
			EndDrag(false);
			e->accept();
			return true;
		}
		return QPushButton::event(e);
	}

	void paintEvent(QPaintEvent *) override
	{
		const QString state = property("state").toString();
		const bool pgm = state == QLatin1String("pgm"), pvw = state == QLatin1String("pvw");
		const bool selected = property("selected").toBool();

		QColor bg = color_.isValid() ? color_ : pgm ? QColor(67, 34, 43) : pvw ? QColor(27, 56, 42) : QColor(42, 45, 56);
		if (underMouse() && !isDown())
			bg = bg.lighter(115);
		// 自訂的底色可能很淺：文字改用深色才看得清楚
		const bool light = qGray(bg.rgb()) > 150;
		QColor fg = light ? QColor(16, 18, 24) : QColor(240, 242, 246);
		if (!pgm && !pvw)
			fg.setAlpha(color_.isValid() ? 225 : 190);
		QColor dim = fg;
		dim.setAlpha(pgm || pvw ? 200 : 150);

		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		if (property("dragging").toBool())
			p.setOpacity(0.35);
		const bool down = isDown(), lit = pgm || pvw;
		const QColor lampOn = pgm ? QColor(255, 45, 60) : QColor(46, 224, 116);

		// 立體感：平常凸出（下方陰影、上亮下暗），按下時凹陷（沒有陰影、上暗下亮）
		const QRectF body = QRectF(rect()).adjusted(1, 1, -1, -3);
		p.setPen(Qt::NoPen);
		if (!down) {
			p.setBrush(QColor(0, 0, 0, 60));
			p.drawRoundedRect(body.adjusted(-0.5, 1, 0.5, 2.5), 6, 6);
			p.setBrush(QColor(0, 0, 0, 110));
			p.drawRoundedRect(body.adjusted(0, 1, 0, 1.5), 5, 5);
		}
		QLinearGradient face(body.topLeft(), body.bottomLeft());
		face.setColorAt(0, down ? bg.darker(135) : bg.lighter(122));
		face.setColorAt(down ? 0.3 : 0.5, bg);
		face.setColorAt(1, down ? bg.lighter(106) : bg.darker(118));
		p.setBrush(face);
		p.drawRoundedRect(body, 5, 5);
		p.setBrush(Qt::NoBrush);
		if (lit) { // 光暈：由外框往內淡出
			for (int i = 3; i >= 1; i--) {
				QColor glow = lampOn;
				glow.setAlpha(22 + (3 - i) * 20);
				p.setPen(QPen(glow, 1.4));
				p.drawRoundedRect(body.adjusted(i + 0.6, i + 0.6, -i - 0.6, -i - 0.6), 4, 4);
			}
			p.setPen(QPen(pgm ? QColor(255, 77, 94) : QColor(46, 204, 113), 2));
			p.drawRoundedRect(body.adjusted(1, 1, -1, -1), 4.5, 4.5);
		} else {
			p.setPen(QPen(QColor(14, 15, 20), 1));
			p.drawRoundedRect(body.adjusted(0.5, 0.5, -0.5, -0.5), 5, 5);
			p.setPen(QPen(QColor(255, 255, 255, down ? 12 : 46), 1)); // 上緣的亮邊
			p.drawLine(QPointF(body.left() + 5, body.top() + 1.5), QPointF(body.right() - 5, body.top() + 1.5));
		}
		const qreal mid = body.center().y() + (down ? 1 : 0);
		const QRectF line(0, mid - 12, width(), 24);
		if (selected) {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(255, 202, 64));
			p.drawRoundedRect(QRectF(5, mid - 9, 3, 18), 1.5, 1.5);
		}

		// 燈：深色底座讓燈在任何底色上都看得清楚
		const QPointF c(18, mid);
		p.setPen(Qt::NoPen);
		if (lit) {
			p.setBrush(QColor(12, 14, 18, color_.isValid() ? 200 : 90));
			p.drawEllipse(c, 7.5, 7.5);
			QRadialGradient halo(c, 7.5);
			QColor inner = lampOn, outer = lampOn;
			inner.setAlpha(190);
			outer.setAlpha(0);
			halo.setColorAt(0.45, inner);
			halo.setColorAt(1, outer);
			p.setBrush(halo);
			p.drawEllipse(c, 7.5, 7.5);
			QRadialGradient bulb(c - QPointF(1.2, 1.4), 4.5);
			bulb.setColorAt(0, lampOn.lighter(165));
			bulb.setColorAt(0.6, lampOn);
			p.setBrush(bulb);
		} else {
			p.setBrush(color_.isValid() ? QColor(12, 14, 18, 130) : QColor(20, 22, 28));
		}
		p.drawEllipse(c, 4, 4);

		int x = 29;
		if (!key_.isEmpty()) {
			QFont f = font();
			f.setPixelSize(11);
			p.setFont(f);
			p.setPen(dim);
			const int w = std::max(10, p.fontMetrics().horizontalAdvance(key_));
			p.drawText(QRectF(x, line.top(), w + 1, line.height()), Qt::AlignLeft | Qt::AlignVCenter, key_);
			x += w + 7;
		}

		const bool eye = eye_ && width() >= 130; // 很窄時讓位給名稱，燈號一樣看得出來
		int right = width() - (eye ? 32 : 8);
		if (!badge_.isEmpty() && width() >= 190) {
			QFont small = font();
			small.setPixelSize(10);
			p.setFont(small);
			const int w = p.fontMetrics().horizontalAdvance(badge_) + 10;
			const QRectF pill(right - w, mid - 8, w, 16);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(12, 14, 18, 150));
			p.drawRoundedRect(pill, 4, 4);
			p.setPen(QColor(255, 214, 110));
			p.drawText(pill, Qt::AlignCenter, badge_);
			right -= w + 5;
		}
		QFont f = font();
		f.setBold(true);
		p.setFont(f);
		p.setPen(fg);
		const QRectF r(x, line.top(), std::max(0, right - x), line.height());
		p.drawText(r, Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(text(), Qt::ElideRight, (int)r.width()));
		if (eye)
			DrawEye(p, QRectF(width() - 27, mid - 8, 18, 16), lit, dim);
	}

private:
	void EndDrag(bool dropped)
	{
		dragging_ = false;
		setDown(false);
		unsetCursor();
		if (onDragEnd)
			onDragEnd(dropped);
	}

	static void DrawEye(QPainter &p, const QRectF &r, bool open, const QColor &color)
	{
		const QPointF c = r.center();
		QPainterPath lid;
		lid.moveTo(r.left() + 1, c.y());
		lid.quadTo(c.x(), c.y() - 10, r.right() - 1, c.y());
		lid.quadTo(c.x(), c.y() + 10, r.left() + 1, c.y());
		p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.setBrush(Qt::NoBrush);
		p.drawPath(lid);
		if (open) {
			p.setPen(Qt::NoPen);
			p.setBrush(color);
			p.drawEllipse(c, 2.6, 2.6);
		} else {
			p.drawLine(QPointF(r.left() + 3, r.bottom() - 1.5), QPointF(r.right() - 3, r.top() + 1.5));
		}
	}

	QString key_;
	bool eye_ = false;
	QColor color_;
	QString badge_;
	QPoint pressAt_;
	bool dragging_ = false;
};

} // namespace meikou
