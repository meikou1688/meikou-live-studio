#pragma once

#include <QDialog>
#include <QEvent>
#include <QLayout>

#include <algorithm>

namespace meikou {

// 視窗縮小時，會自動換行的文字需要更高的空間；Qt 不會算進視窗的最小高度，文字就會被壓到看不見。
// 這個小幫手跟著寬度調整最小高度（最多 maxHeight，小螢幕也放得下）。
class DialogFit : public QObject {
public:
	explicit DialogFit(QDialog *dialog, int maxHeight = 640) : QObject(dialog), dialog_(dialog), max_(maxHeight)
	{
		dialog->installEventFilter(this);
	}

protected:
	bool eventFilter(QObject *o, QEvent *e) override
	{
		if (o == dialog_ && (e->type() == QEvent::Show || e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest))
			Update();
		return QObject::eventFilter(o, e);
	}

private:
	void Update()
	{
		QLayout *l = dialog_->layout();
		if (!l || !l->hasHeightForWidth())
			return;
		const int h = std::min(max_, std::max(l->totalMinimumSize().height(), l->totalMinimumHeightForWidth(dialog_->width())));
		if (dialog_->minimumHeight() != h)
			dialog_->setMinimumHeight(h);
	}

	QDialog *dialog_;
	int max_;
};

} // namespace meikou
