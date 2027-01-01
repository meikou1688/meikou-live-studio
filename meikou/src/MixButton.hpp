#pragma once

#include <QColor>
#include <QPainter>
#include <QPushButton>
#include <QRadialGradient>
#include <QStyle>
#include <QStyleOptionButton>
#include <QStylePainter>

namespace meikou {

// 混音台按鈕：文字左邊有一顆燈，運作中亮紅燈、沒運作是暗的。
// 燈的位置固定保留，亮或不亮按鈕大小都不變。
class MixButton : public QPushButton {
public:
	explicit MixButton(const QString &text, QWidget *parent = nullptr) : QPushButton(text, parent)
	{
		setObjectName(QStringLiteral("mixBtn"));
		setFixedWidth(58);
		setLit(false);
		connect(this, &QPushButton::toggled, this, [this](bool on) { setLit(on); });
	}

	bool lit() const { return property("lit").toBool(); }
	void setLit(bool on)
	{
		if (property("lit").isValid() && lit() == on)
			return;
		setProperty("lit", on);
		setAccessibleDescription(on ? QStringLiteral("運作中") : QStringLiteral("未運作"));
		style()->unpolish(this); // 重新套用 [lit="true"] 的樣式
		style()->polish(this);
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		constexpr int kLamp = 8, kGap = 5;
		QStylePainter p(this);
		QStyleOptionButton opt;
		initStyleOption(&opt);
		const QString label = opt.text;
		opt.text.clear();
		p.drawControl(QStyle::CE_PushButton, opt); // 底色與外框照樣式表

		const int textW = fontMetrics().horizontalAdvance(label);
		const int x = (width() - (kLamp + kGap + textW)) / 2;
		const QRectF lamp(x, (height() - kLamp) / 2.0, kLamp, kLamp);

		p.setRenderHint(QPainter::Antialiasing);
		p.setPen(Qt::NoPen);
		if (lit()) {
			// 整軌關閉時，靜音、監聽不能按：燈還在但變暗
			const int a = isEnabled() ? 255 : 110;
			QRadialGradient halo(lamp.center(), kLamp * 0.95); // 光暈
			halo.setColorAt(0.4, QColor(255, 45, 60, a * 3 / 4));
			halo.setColorAt(1, QColor(255, 45, 60, 0));
			p.setBrush(halo);
			p.drawEllipse(lamp.adjusted(-3.5, -3.5, 3.5, 3.5));
			QRadialGradient bulb(lamp.center() - QPointF(1.2, 1.4), 4.5);
			bulb.setColorAt(0, QColor(255, 170, 176, a));
			bulb.setColorAt(0.6, QColor(255, 45, 60, a));
			p.setBrush(bulb);
		} else {
			p.setBrush(QColor(74, 79, 94));
		}
		p.drawEllipse(lamp);

		p.setPen(isEnabled() ? QColor(230, 232, 236) : QColor(106, 111, 124));
		p.drawText(QRect(x + kLamp + kGap, 0, textW + 2, height()), Qt::AlignLeft | Qt::AlignVCenter, label);
	}
};

} // namespace meikou
