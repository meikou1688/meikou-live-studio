#pragma once

#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QStyleOptionButton>
#include <QStylePainter>

namespace meikou {

// 直式清單的一列（訊號源、疊加）：左邊是快捷鍵，中間是名稱（放不下用 … 省略），
// 右邊是眼睛（顯示中／隱藏）。底色照樣式表的 state：綠＝預覽、紅＝播出、灰＝隱藏。
class RowButton : public QPushButton {
public:
	RowButton(const QString &key, const QString &name, QWidget *parent = nullptr) : QPushButton(name, parent), key_(key)
	{
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setAccessibleName(name);
	}

	// 名稱再長也不會把欄位撐寬
	QSize sizeHint() const override { return QSize(160, kHeight); }
	QSize minimumSizeHint() const override { return QSize(80, kHeight); }

protected:
	void paintEvent(QPaintEvent *) override
	{
		QStylePainter p(this);
		QStyleOptionButton opt;
		initStyleOption(&opt);
		const QString name = opt.text;
		opt.text.clear();
		p.drawControl(QStyle::CE_PushButton, opt); // 底色與外框照樣式表

		const bool shown = !property("state").toString().isEmpty();
		const QColor fg = shown ? QColor(255, 255, 255) : QColor(176, 181, 193);
		p.setRenderHint(QPainter::Antialiasing);

		// 快捷鍵：沒有快捷鍵的列也留同樣的位置，名稱才會對齊
		const QRect chip(7, (height() - 18) / 2, 20, 18);
		if (!key_.isEmpty()) {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 70));
			p.drawRoundedRect(chip, 4, 4);
			p.setPen(fg);
			p.drawText(chip, Qt::AlignCenter, key_);
		}

		const QRectF eye(width() - 27, (height() - 16) / 2.0, 18, 16);
		const QRect text(chip.right() + 9, 0, (int)eye.left() - chip.right() - 15, height());
		p.setPen(fg);
		p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter, fontMetrics().elidedText(name, Qt::ElideRight, text.width()));
		DrawEye(p, eye, shown, fg);
	}

private:
	static constexpr int kHeight = 32;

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
};

} // namespace meikou
