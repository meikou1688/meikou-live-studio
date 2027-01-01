#include "Display.hpp"

#include "Engine.hpp"

#include <graphics/vec4.h>

#include <QMenu>
#include <QMouseEvent>
#include <QPlatformSurfaceEvent>
#include <QResizeEvent>
#include <QShowEvent>
#include <QWheelEvent>
#include <QWindow>

#include <algorithm>
#include <cmath>

namespace meikou {

Display::Display(Engine &engine, Mode mode, QWidget *parent) : QWidget(parent), engine_(engine), mode_(mode)
{
	setAttribute(Qt::WA_PaintOnScreen);
	setAttribute(Qt::WA_NativeWindow);
	setAttribute(Qt::WA_NoSystemBackground);
	setAttribute(Qt::WA_OpaquePaintEvent);
	setAttribute(Qt::WA_DontCreateNativeAncestors);
	setMinimumSize(320, 180);
	setMouseTracking(mode == Mode::Preview);
	setFocusPolicy(Qt::NoFocus);
}

Display::~Display()
{
	DestroyDisplay();
}

QSize Display::PixelSize() const
{
	const qreal ratio = devicePixelRatioF();
	return QSize(std::max(1, (int)(width() * ratio)), std::max(1, (int)(height() * ratio)));
}

void Display::CreateDisplay()
{
	if (display_ || !windowHandle())
		return;

	// 關閉視窗時，Qt 會先拿掉原生視窗，這個元件還在；要趕在那之前停止繪製（見 eventFilter）
	windowHandle()->removeEventFilter(this);
	windowHandle()->installEventFilter(this);

	QSize px = PixelSize();
	struct gs_init_data info = {};
	info.cx = (uint32_t)px.width();
	info.cy = (uint32_t)px.height();
	info.format = GS_BGRA;
	info.zsformat = GS_ZS_NONE;
#if defined(_WIN32)
	info.window.hwnd = (void *)winId();
#elif defined(__APPLE__)
	info.window.view = (id)winId();
#else
	info.window.id = (uint32_t)winId();
#endif

	display_ = obs_display_create(&info, 0x2A2622); // 畫面外的區域用深灰（0xBBGGRR），和黑色畫面區分
	if (display_)
		obs_display_add_draw_callback(display_, Draw, this);
	UpdateDrawing();
}

void Display::UpdateDrawing()
{
	if (display_)
		obs_display_set_enabled(display_, isVisible() && !window()->isMinimized());
}

void Display::DestroyDisplay()
{
	if (display_) {
		obs_display_remove_draw_callback(display_, Draw, this);
		obs_display_destroy(display_);
		display_ = nullptr;
	}
}

void Display::showEvent(QShowEvent *event)
{
	QWidget::showEvent(event);
	// 縮到最小是外層視窗的狀態，自己收不到通知，所以看著外層視窗
	window()->removeEventFilter(this);
	window()->installEventFilter(this);
	CreateDisplay();
	UpdateDrawing();
}

void Display::hideEvent(QHideEvent *event)
{
	QWidget::hideEvent(event);
	UpdateDrawing();
}

bool Display::eventFilter(QObject *watched, QEvent *event)
{
	if (watched == window() && (event->type() == QEvent::WindowStateChange || event->type() == QEvent::Show))
		UpdateDrawing();
	// 原生視窗即將消失：不先釋放的話，libobs 會繼續畫到已經不存在的視窗（macOS 會當機）。
	// 視窗再打開時 showEvent 會重新建立
	if (event->type() == QEvent::PlatformSurface && qobject_cast<QWindow *>(watched) &&
	    static_cast<QPlatformSurfaceEvent *>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
		DestroyDisplay();
	return QWidget::eventFilter(watched, event);
}

void Display::resizeEvent(QResizeEvent *event)
{
	QWidget::resizeEvent(event);
	if (!display_) {
		CreateDisplay();
		return;
	}
	QSize px = PixelSize();
	obs_display_resize(display_, (uint32_t)px.width(), (uint32_t)px.height());
}

void Display::paintEvent(QPaintEvent *) {}

QRectF Display::ComputeView() const
{
	const QRectF canvas(0, 0, 1920, 1080);
	if (mode_ != Mode::Preview)
		return canvas;
	const EditTarget sel = engine_.Selection();
	CanvasRect r;
	if (!sel.Valid() || !engine_.TargetRect(sel, r))
		return canvas;
	const QRectF item(QPointF(std::min(r.x0, r.x1), std::min(r.y0, r.y1)),
			  QPointF(std::max(r.x0, r.x1), std::max(r.y0, r.y1)));
	if (canvas.contains(item))
		return canvas;
	// 圖層有一部分在畫面外：把畫面和圖層一起放進來，四周留一點空間
	QRectF u = canvas.united(item);
	const double maxSpan = 1920.0 * 12; // 太遠的話最多縮到 12 倍
	if (u.width() > maxSpan || u.height() > maxSpan * 9 / 16)
		u = u.intersected(QRectF(-maxSpan / 2, -maxSpan * 9 / 32, maxSpan + 1920, maxSpan * 9 / 16 + 1080));
	const double m = std::max(u.width(), u.height()) * 0.04;
	return u.adjusted(-m, -m, m, m);
}

QRectF Display::ViewRect() const
{
	std::lock_guard<std::mutex> lock(viewMutex_);
	return viewFrozen_ ? frozenView_ : ComputeView();
}

void Display::Mapping(float pixelW, float pixelH, float &scale, float &left, float &top) const
{
	const QRectF v = ViewRect();
	scale = std::min(pixelW / (float)v.width(), pixelH / (float)v.height());
	if (scale <= 0.0f)
		scale = 1.0f;
	left = (float)v.x() - (pixelW - (float)v.width() * scale) / 2.0f / scale;
	top = (float)v.y() - (pixelH - (float)v.height() * scale) / 2.0f / scale;
}

bool Display::ToCanvas(const QPointF &p, float &x, float &y) const
{
	float scale, left, top;
	Mapping((float)width(), (float)height(), scale, left, top);
	x = left + (float)p.x() / scale;
	y = top + (float)p.y() / scale;
	return x >= 0 && y >= 0 && x <= 1920.0f && y <= 1080.0f;
}

float Display::CanvasPerPixel() const
{
	float scale, left, top;
	Mapping((float)width(), (float)height(), scale, left, top);
	return 1.0f / scale;
}

int Display::HitHandle(float x, float y) const
{
	const EditTarget sel = engine_.Selection();
	CanvasRect r;
	if (!sel.Valid() || !engine_.TargetRect(sel, r))
		return -1;
	const float tol = 9.0f * CanvasPerPixel();
	const float mx = (r.x0 + r.x1) * 0.5f, my = (r.y0 + r.y1) * 0.5f;
	// 0–3 四個角、4 上、5 右、6 下、7 左（角落優先）
	const float cx[8] = {r.x0, r.x1, r.x1, r.x0, mx, r.x1, mx, r.x0};
	const float cy[8] = {r.y0, r.y0, r.y1, r.y1, r.y0, my, r.y1, my};
	for (int i = 0; i < 8; i++)
		if (std::fabs(x - cx[i]) <= tol && std::fabs(y - cy[i]) <= tol)
			return i;
	return -1;
}

void Display::mousePressEvent(QMouseEvent *event)
{
	if (mode_ == Mode::Projector) {
		event->ignore(); // 交給外框（雙擊切換全螢幕、右鍵選單）
		return;
	}
	if (mode_ != Mode::Preview)
		return;
	float x, y;
	ToCanvas(event->position(), x, y);

	if (event->button() == Qt::RightButton) {
		EditTarget t = engine_.HitPreview(x, y);
		engine_.SetSelection(t);
		if (t.Valid())
			ShowContextMenu(event->globalPosition().toPoint(), t);
		return;
	}
	if (event->button() != Qt::LeftButton)
		return;

	lastX_ = x;
	lastY_ = y;
	pressX_ = x;
	pressY_ = y;
	dragged_ = false;
	cycleOnRelease_ = false;
	{
		// 拖曳期間固定顯示範圍
		std::lock_guard<std::mutex> lock(viewMutex_);
		frozenView_ = ComputeView();
		viewFrozen_ = true;
	}
	dragCorner_ = HitHandle(x, y);
	if (dragCorner_ >= 0) {
		drag_ = engine_.Selection();
		engine_.TargetRect(drag_, dragStart_);
		engine_.SnapLines(drag_, snapXs_, snapYs_);
		return;
	}
	// 點在目前選取的圖層上：先保留（可以直接拖曳）；放開時沒拖動，就改選它下面的那一層
	const std::vector<EditTarget> hits = engine_.HitPreviewAll(x, y);
	const EditTarget cur = engine_.Selection();
	EditTarget t;
	if (cur.Valid() && std::find(hits.begin(), hits.end(), cur) != hits.end()) {
		t = cur;
		cycleOnRelease_ = hits.size() > 1;
	} else if (!hits.empty()) {
		t = hits.front();
	}
	engine_.SetSelection(t);
	// 填滿整個畫面的圖層只選取、不拖動，避免不小心把主畫面拖歪；要縮小請拖角落
	drag_ = (t.Valid() && !engine_.IsLocked(t)) ? t : EditTarget();
	if (drag_.Valid()) {
		engine_.TargetRect(drag_, dragStart_);
		engine_.SnapLines(drag_, snapXs_, snapYs_);
	}
	if (onSelectionChanged)
		onSelectionChanged();
}

void Display::mouseMoveEvent(QMouseEvent *event)
{
	float x, y;
	ToCanvas(event->position(), x, y);
	if (!drag_.Valid()) {
		if (mode_ == Mode::Preview && !(event->buttons() & Qt::LeftButton)) {
			const int corner = HitHandle(x, y);
			if (corner == 0 || corner == 2)
				setCursor(Qt::SizeFDiagCursor);
			else if (corner == 1 || corner == 3)
				setCursor(Qt::SizeBDiagCursor);
			else if (corner == 4 || corner == 6)
				setCursor(Qt::SizeVerCursor);
			else if (corner == 5 || corner == 7)
				setCursor(Qt::SizeHorCursor);
			else {
				EditTarget t = engine_.HitPreview(x, y);
				setCursor(t.Valid() && !engine_.IsLocked(t) ? Qt::SizeAllCursor : Qt::ArrowCursor);
			}
		}
		return;
	}
	// 靠近畫面邊緣、中線或其他圖層的邊時自動吸過去；按住 Ctrl（Mac 是 Command）暫時不吸附
	const bool snap = !event->modifiers().testFlag(Qt::ControlModifier);
	const float tol = 10.0f * CanvasPerPixel(); // 約 10 個螢幕像素
	std::vector<float> gx, gy;
	if (dragCorner_ >= 0) {
		const int h = dragCorner_;
		if (snap) {
			float g;
			bool hit;
			if (h != 4 && h != 6) { // 會動到左右邊
				x += SnapPoint(x, snapXs_, tol, g, hit);
				if (hit)
					gx.push_back(g);
			}
			if (h != 5 && h != 7) { // 會動到上下邊
				y += SnapPoint(y, snapYs_, tol, g, hit);
				if (hit)
					gy.push_back(g);
			}
		}
		// 按住 Shift：角落也自由縮放（跟 OBS 一樣）
		engine_.ResizeTarget(drag_, dragCorner_, x, y, event->modifiers().testFlag(Qt::ShiftModifier));
	} else {
		// 用「起點＋滑鼠總位移」算位置，吸附後放開一點點不會黏住或越拖越偏
		CanvasRect want = dragStart_;
		const float dx = x - pressX_, dy = y - pressY_;
		want.x0 += dx;
		want.x1 += dx;
		want.y0 += dy;
		want.y1 += dy;
		if (snap) {
			float g;
			bool hit;
			const float ox = SnapOffset(want.x0, want.x1, snapXs_, tol, g, hit);
			if (hit)
				gx.push_back(g);
			const float oy = SnapOffset(want.y0, want.y1, snapYs_, tol, g, hit);
			if (hit)
				gy.push_back(g);
			want.x0 += ox;
			want.y0 += oy;
		}
		CanvasRect cur;
		if (engine_.TargetRect(drag_, cur))
			engine_.MoveTarget(drag_, want.x0 - cur.x0, want.y0 - cur.y0);
	}
	SetGuides(std::move(gx), std::move(gy));
	dragged_ = true;
	lastX_ = x;
	lastY_ = y;
}

void Display::mouseReleaseEvent(QMouseEvent *)
{
	if (drag_.Valid() && dragged_ && onOverlayChanged)
		onOverlayChanged();
	if (cycleOnRelease_ && !dragged_) {
		// 同一點再點一次：選下一層（到最底層後回到最上層）
		const std::vector<EditTarget> hits = engine_.HitPreviewAll(pressX_, pressY_);
		const EditTarget cur = engine_.Selection();
		auto it = std::find(hits.begin(), hits.end(), cur);
		if (it != hits.end() && hits.size() > 1) {
			++it;
			engine_.SetSelection(it == hits.end() ? hits.front() : *it);
			if (onSelectionChanged)
				onSelectionChanged();
		}
	}
	cycleOnRelease_ = false;
	drag_ = EditTarget();
	dragCorner_ = -1;
	dragged_ = false;
	std::lock_guard<std::mutex> lock(viewMutex_);
	viewFrozen_ = false;
	guideX_.clear();
	guideY_.clear();
}

void Display::SetGuides(std::vector<float> xs, std::vector<float> ys)
{
	std::lock_guard<std::mutex> lock(viewMutex_);
	guideX_ = std::move(xs);
	guideY_ = std::move(ys);
}

void Display::wheelEvent(QWheelEvent *event)
{
	if (mode_ != Mode::Preview)
		return;
	float x, y;
	ToCanvas(event->position(), x, y);
	EditTarget t = engine_.HitPreview(x, y);
	if (!t.Valid())
		return;
	engine_.SetSelection(t);
	engine_.ScaleTarget(t, event->angleDelta().y() > 0 ? 1.05f : 1.0f / 1.05f);
	if (onOverlayChanged)
		onOverlayChanged();
	event->accept();
}

void Display::ShowContextMenu(const QPoint &globalPos, const EditTarget &t)
{
	QMenu menu(this);
	const QString name = QString::fromUtf8(engine_.TargetName(t).c_str());
	menu.addSection(name.isEmpty() ? QStringLiteral("圖層") : name);
	QAction *fill = nullptr, *top = nullptr, *up = nullptr, *down = nullptr, *bottom = nullptr, *remove = nullptr,
		*reset = nullptr, *aspect = nullptr;
	if (t.layerId) {
		fill = menu.addAction(QStringLiteral("填滿畫面"));
		menu.addSeparator();
		top = menu.addAction(QStringLiteral("移到最上層"));
		up = menu.addAction(QStringLiteral("上一層"));
		down = menu.addAction(QStringLiteral("下一層"));
		bottom = menu.addAction(QStringLiteral("移到最下層"));
		Input *pvw = engine_.Preview();
		if (pvw && pvw->isScene) {
			const auto layers = engine_.SceneLayers(pvw);
			const bool first = layers.empty() || layers.front().id == t.layerId;
			const bool last = layers.empty() || layers.back().id == t.layerId;
			top->setEnabled(!first);
			up->setEnabled(!first);
			down->setEnabled(!last);
			bottom->setEnabled(!last);
			menu.addSeparator();
			remove = menu.addAction(QStringLiteral("從這個畫面移除"));
		}
	} else {
		reset = menu.addAction(QStringLiteral("重設位置與大小"));
	}
	if (engine_.IsStretched(t)) {
		menu.addSeparator();
		aspect = menu.addAction(QStringLiteral("恢復原始比例"));
	}
	QAction *chosen = menu.exec(globalPos);
	if (!chosen)
		return;
	if (chosen == fill || chosen == reset)
		engine_.LayerFill(t);
	else if (chosen == aspect)
		engine_.LayerKeepAspect(t);
	else if (chosen == top)
		engine_.LayerOrder(t, OBS_ORDER_MOVE_TOP);
	else if (chosen == up || chosen == down)
		engine_.LayerStep(engine_.Preview(), t.layerId, chosen == up);
	else if (chosen == bottom)
		engine_.LayerOrder(t, OBS_ORDER_MOVE_BOTTOM);
	else if (chosen == remove) {
		engine_.LayerRemove(t);
	}
	if ((chosen == top || chosen == up || chosen == down || chosen == bottom || chosen == remove) && onLayersChanged)
		onLayersChanged(); // 左下清單的順序與編號跟著更新
	if (onOverlayChanged)
		onOverlayChanged();
}

void Display::Draw(void *param, uint32_t cx, uint32_t cy)
{
	auto *self = static_cast<Display *>(param);
	self->drawn_++;
	struct obs_video_info ovi;
	if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height)
		return;

	// 顯示範圍平常就是 1920×1080 畫面；選到畫面外的圖層時會自動放大範圍
	float scale, left, top;
	self->Mapping((float)cx, (float)cy, scale, left, top);

	gs_viewport_push();
	gs_projection_push();
	gs_ortho(left, left + (float)cx / scale, top, top + (float)cy / scale, -100.0f, 100.0f);
	gs_set_viewport(0, 0, (int)cx, (int)cy);
	if (self->mode_ != Mode::Preview)
		obs_render_main_texture();
	else
		self->engine_.RenderPreview(10.0f / scale); // 控制點約 10 個實際像素

	// 吸附參考線（拖曳時吸到的線，粉紅色，只畫在監看視窗）
	if (self->mode_ == Mode::Preview) {
		std::vector<float> gx, gy;
		{
			std::lock_guard<std::mutex> lock(self->viewMutex_);
			gx = self->guideX_;
			gy = self->guideY_;
		}
		if (!gx.empty() || !gy.empty()) {
			const float lw = 1.5f / scale;
			const float vx0 = left, vx1 = left + (float)cx / scale, vy0 = top, vy1 = top + (float)cy / scale;
			gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
			gs_eparam_t *color = gs_effect_get_param_by_name(solid, "color");
			struct vec4 c;
			vec4_set(&c, 1.0f, 0.31f, 0.85f, 1.0f); // #FF4FD8
			gs_effect_set_vec4(color, &c);
			auto quad = [](float x0, float y0, float x1, float y1) {
				gs_render_start(true);
				gs_vertex2f(x0, y0);
				gs_vertex2f(x1, y0);
				gs_vertex2f(x0, y1);
				gs_vertex2f(x1, y1);
				gs_render_stop(GS_TRISTRIP);
			};
			while (gs_effect_loop(solid, "Solid")) {
				for (float g : gx)
					quad(g - lw * 0.5f, vy0, g + lw * 0.5f, vy1);
				for (float g : gy)
					quad(vx0, g - lw * 0.5f, vx1, g + lw * 0.5f);
			}
		}
	}

	// 蒂芬尼藍邊框：標出 1920×1080 畫面邊界，只畫在監看視窗上，不會進到輸出（全螢幕輸出不畫）
	if (self->mode_ != Mode::Projector) {
		const float t = 2.0f / scale; // 約 2 個實際像素
		const float W = (float)ovi.base_width, H = (float)ovi.base_height;
		gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
		gs_eparam_t *color = gs_effect_get_param_by_name(solid, "color");
		struct vec4 c;
		vec4_set(&c, 129.0f / 255.0f, 216.0f / 255.0f, 208.0f / 255.0f, 1.0f); // #81D8D0
		gs_effect_set_vec4(color, &c);
		while (gs_effect_loop(solid, "Solid")) {
			const float rects[4][4] = {{0, 0, W, t}, {0, H - t, W, H}, {0, 0, t, H}, {W - t, 0, W, H}};
			for (const auto &r : rects) {
				gs_render_start(true);
				gs_vertex2f(r[0], r[1]);
				gs_vertex2f(r[2], r[1]);
				gs_vertex2f(r[0], r[3]);
				gs_vertex2f(r[2], r[3]);
				gs_render_stop(GS_TRISTRIP);
			}
		}
	}
	gs_projection_pop();
	gs_viewport_pop();
}

} // namespace meikou
