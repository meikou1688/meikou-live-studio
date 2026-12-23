#pragma once

#include <QRectF>
#include <QWidget>

#include "Engine.hpp"

#include <obs.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <vector>

namespace meikou {

class Engine;

// 用 libobs 的 obs_display 直接在原生視窗上以 GPU 繪製畫面。
// Program：整個播出畫面（含疊加）；Preview：預覽訊號源＋預覽中的疊加，可拖曳疊加、滾輪縮放。
class Display : public QWidget {
	Q_OBJECT

public:
	// 給自我檢查用：目前顯示範圍（畫布座標）、是不是預覽視窗
	QRectF CurrentView() const { return ViewRect(); }
	bool IsPreview() const { return mode_ == Mode::Preview; }
	uint64_t DrawnFrames() const { return drawn_.load(); }

	// Projector：全螢幕／獨立視窗的播出畫面，沒有邊框、不能操作（給現場大螢幕、第二螢幕）
	enum class Mode { Program, Preview, Projector };

	Display(Engine &engine, Mode mode, QWidget *parent = nullptr);
	~Display() override;

	QPaintEngine *paintEngine() const override { return nullptr; }
	void DestroyDisplay();

	std::function<void()> onOverlayChanged; // 拖曳、縮放、圖層變更後通知介面存檔
	std::function<void()> onLayersChanged;    // 圖層增刪後通知介面重建列表
	std::function<void()> onSelectionChanged; // 在預覽點選了別的圖層

protected:
	void showEvent(QShowEvent *event) override;
	void hideEvent(QHideEvent *event) override;
	bool eventFilter(QObject *watched, QEvent *event) override;
	void resizeEvent(QResizeEvent *event) override;
	void paintEvent(QPaintEvent *event) override;
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void mouseReleaseEvent(QMouseEvent *event) override;
	void wheelEvent(QWheelEvent *event) override;

private:
	void CreateDisplay();
	// 視窗縮到最小或被隱藏時停止繪製這個監看畫面（省電）；推流、錄影、全螢幕輸出不受影響
	void UpdateDrawing();
	QSize PixelSize() const;
	bool ToCanvas(const QPointF &widgetPos, float &x, float &y) const;
	// 監看視窗顯示的範圍（畫布座標）。選到畫面外的圖層時自動放大範圍，把它一起顯示出來
	QRectF ViewRect() const;
	QRectF ComputeView() const;
	void Mapping(float pixelW, float pixelH, float &scale, float &left, float &top) const;
	float CanvasPerPixel() const;
	int HitHandle(float x, float y) const; // 目前選取物件的哪個控制點：0–3 角、4–7 邊（-1 表示沒有）
	void ShowContextMenu(const QPoint &globalPos, const EditTarget &t);
	static void Draw(void *param, uint32_t cx, uint32_t cy);

	Engine &engine_;
	Mode mode_;
	obs_display_t *display_ = nullptr;
	std::atomic<uint64_t> drawn_{0}; // 畫了幾格（給自我檢查用）

	EditTarget drag_;
	int dragCorner_ = -1; // >=0 表示正在拖控制點縮放
	bool dragged_ = false;
	float lastX_ = 0, lastY_ = 0;
	// 拖曳時固定顯示範圍，避免一邊拖、畫面一邊縮放
	mutable std::mutex viewMutex_;
	bool viewFrozen_ = false;
	QRectF frozenView_;
	// 在同一點再點一次（沒有拖曳）＝選下一層
	bool cycleOnRelease_ = false;
	float pressX_ = 0, pressY_ = 0;
	// 吸附：拖曳開始時記下圖層位置與可以吸的線；吸到的線畫成參考線
	CanvasRect dragStart_;
	std::vector<float> snapXs_, snapYs_;
	std::vector<float> guideX_, guideY_; // 由 viewMutex_ 保護（繪圖執行緒會讀）
	void SetGuides(std::vector<float> xs, std::vector<float> ys);
};

} // namespace meikou
