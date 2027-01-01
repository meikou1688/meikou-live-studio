#pragma once

#include <QColor>
#include <QString>

namespace meikou {

// 顏色按鈕：底色照選的顏色，邊線上亮下暗，看起來是凸出的
inline QString SwatchStyle(const QColor &c)
{
	return QStringLiteral("QPushButton { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 %1, stop:0.35 %2, stop:1 %2); color: %3; "
			      "border: 1px solid #555a6a; border-top-color: %4; border-bottom-color: #0d0e13; min-width: 70px; }"
			      "QPushButton:hover { border-color: #00e5c0; }")
		.arg(c.lighter(118).name(), c.name(), c.lightness() > 140 ? QStringLiteral("#000") : QStringLiteral("#fff"),
		     c.lighter(160).name());
}

} // namespace meikou
