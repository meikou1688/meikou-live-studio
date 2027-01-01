#pragma once

#include "Engine.hpp"
#include "Updater.hpp"

#include <QMainWindow>

#include <functional>
#include <QPointer>

#include <vector>

class QAction;
class QCheckBox;
class QGroupBox;
class QSplitter;
class QComboBox;
class QGridLayout;
class QMenu;
class QHBoxLayout;
class QLabel;
class QLayout;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QScreen;
class QTableWidget;
class QVBoxLayout;
class QTimer;

namespace meikou {

class RowDrag;

class ProjectorWindow;

class AudioMixer;
class Display;
class PhoneLink;
class BackupCover;

class MainWindow : public QMainWindow {
	Q_OBJECT
	// 介面檢查（UiAudit）要打開每個視窗、模擬最長的文字
	friend void RunUiAudit(Engine &, MainWindow *, const QString &,
			       const std::function<void(const QString &, bool, const QString &)> &);

public:
	MainWindow(Engine &engine, const QString &projectPath, QWidget *parent = nullptr);
	~MainWindow() override;

public:
	// 上次沒有正常關閉時，提醒匯出問題報告
	void ShowUncleanShutdownNotice();
	// 啟動後在背景檢查更新（設定裡可以關掉）
	void StartAutoUpdateCheck();

protected:
	void closeEvent(QCloseEvent *event) override;
	void resizeEvent(QResizeEvent *event) override;

private:
	QWidget *BuildTopBar();
	QWidget *BuildSwitcher();
	QWidget *BuildSourcesTab();
	QWidget *BuildOverlayTab();
	QWidget *BuildOutputTab();
	void SetupShortcuts();

	void RebuildBus();
	void RebuildScenes();
	void RefreshBusState();
	void RebuildOverlayButtons();
	void RefreshOverlayButtons();
	void RebuildSourceList();
	void RebuildOverlayList();
	void RebuildTargets();
	void RefreshTargetStatus();

	void AddSourceOfType(const QString &kind);
	void EditSource(const std::string &uid);
	void RenameSource(const std::string &uid);
	void ComposeSource(const std::string &uid);
	void NewScene();
	void AddOverlayToCurrentScene(const std::string &overlayUid);
	Input *CurrentScene();
	Input *EnsureScene();
	void SelectScene(const std::string &uid);
	void ToggleLayer(int64_t layerId);
	void ShowLayerMenu(QWidget *anchor, const QPoint &pos, const LayerInfo &layer);
	void ShowSceneMenu(QWidget *anchor, const QPoint &pos, const std::string &uid);
	void RebuildRows();
	// 拖曳放開後：第 section 段（0＝訊號源、1＝疊加）的第 index 個位置
	void DropLayer(QPushButton *dragged, int section, int index);
	void DropScene(QPushButton *dragged, int index);
	void LayersReordered();
	void ScenesReordered();
	QWidget *BuildViewSwitch(bool scenes); // 清單／表格切換鈕
	void SetGridView(bool scenes, bool grid);
	void AddColorMenu(QMenu &menu, const std::string &uid); // 右鍵「按鍵顏色」
	void SetButtonColor(const std::string &uid, const std::string &color);
	std::string ButtonColor(const std::string &uid);
	static bool IsMediaInput(const Input *in);
	void RefreshMediaLabels();
	void RemoveSource(const std::string &uid);
	void AddOverlayOfKind(const QString &kind);
	void EditOverlay(const std::string &uid);
	void SourcesChanged();
	// 手機攝影機（Meikou Live Mobile）
	std::string AddPhoneCamera();
	std::string FreePhoneCamera(); // 沒有手機連著、號碼最小的手機攝影機；沒有就是空字串
	void ShowPhoneDialog(const std::string &focusUid = std::string());
	void UpdatePhoneButton();

	void DoCut();
	void DoAuto();
	void ToggleStream();
	void ToggleRecord();
	void ApplyNdiOutput(bool showErrors);
	void ApplyReplay(bool showErrors);
	void SaveReplayNow();
	void OnReplaySaved(const std::string &path);
public:
	void OpenVideoEffects(const std::string &uid); // 巡檢也會用
	void OpenProjector(QScreen *screen);           // screen 為 nullptr＝獨立視窗
	void OpenMeetingDialog();                      // 會議模式
	int ProjectorCount() const;
	void CloseProjectors();
	QString LastReplayPath() const { return lastReplayPath_; }
private:
	void UpdateNdiStatus();
	bool EnsureNdiRuntime(); // 沒裝 NDI Runtime 時提示並可開啟官方下載頁
	QString PickNdiSource(const QString &current);
	EncodeConfig CurrentEncodeConfig() const;
	void OnOutputEvent(int index, const QString &kind, const QString &message);
	void UpdateStats();
	void FitTopBar(); // 視窗窄時頂列自動用短的文字，不會把視窗撐寬
	void ApplyFps();

	void ScheduleSave();
	void SaveProject();
	void LoadSettings();
	void SaveSettings();

	Engine &engine_;
	QString projectPath_;

	Display *pvwDisplay_ = nullptr;
	Display *pgmDisplay_ = nullptr;
	QGridLayout *sceneLayout_ = nullptr;
	RowDrag *sceneDrag_ = nullptr; // 滑鼠拖曳換順序
	RowDrag *layerDrag_ = nullptr;
	QGridLayout *busLayout_ = nullptr; // 來源清單：上段訊號源、下段疊加
	QGridLayout *ovlLayout_ = nullptr;
	bool sceneGrid_ = false, sourceGrid_ = false; // 表格排列（兩欄，左到右再往下）；否則一列一項
	QGroupBox *busGroup_ = nullptr;
	QWidget *rowsPanel_ = nullptr; // 下方左半：場景｜來源
	QSplitter *rowsSplit_ = nullptr;
	QSplitter *mainSplit_ = nullptr;
	QSplitter *bottomSplit_ = nullptr;
	QPushButton *layoutBtn_ = nullptr;
	QAction *lockAction_ = nullptr;
	QAction *resetLayoutAction_ = nullptr;
	bool layoutLocked_ = false;
	void SetLayoutLocked(bool locked, bool save);
	std::string currentScene_;
	QString rowSig_;
	QComboBox *transitionBox_ = nullptr;
	QSpinBox *durationBox_ = nullptr;
	QPushButton *cutButton_ = nullptr;
	QPushButton *autoButton_ = nullptr;

	QListWidget *sourceList_ = nullptr;
	QListWidget *overlayList_ = nullptr;
	AudioMixer *mixer_ = nullptr;

	QWidget *targetBox_ = nullptr; // 推流目標卡片的容器
	QVBoxLayout *targetLayout_ = nullptr;
	struct TargetRow {
		QLineEdit *server = nullptr;
		QLineEdit *key = nullptr;
		QLabel *status = nullptr;
		QPushButton *summary = nullptr;
		QWidget *detail = nullptr;
	};
	std::vector<TargetRow> targetRows_;
	void SetTargetExpanded(int row, bool expanded);
	void UpdateTargetSummary(int row);
	QComboBox *encoderBox_ = nullptr;
	QComboBox *codecBox_ = nullptr; // 推流格式：H.264／H.265／AV1
	QSpinBox *bitrateBox_ = nullptr;
	QComboBox *fpsBox_ = nullptr;
	QCheckBox *lowLatencyBox_ = nullptr;
	QCheckBox *dynBitrateBox_ = nullptr;
	QPushButton *streamButton_ = nullptr;
	QPushButton *recordButton_ = nullptr;
	QLabel *outputStatus_ = nullptr;
	QSpinBox *delayBox_ = nullptr;
	QCheckBox *replayBox_ = nullptr;
	QSpinBox *replaySeconds_ = nullptr;
	QPushButton *replaySaveBtn_ = nullptr;
	QCheckBox *replayToPreview_ = nullptr;
	QLabel *replayStatus_ = nullptr;
	QString lastReplayPath_;
	std::string replayInputUid_;
	std::vector<QPointer<ProjectorWindow>> projectors_;
	QCheckBox *ndiOutBox_ = nullptr;
	QLineEdit *ndiNameEdit_ = nullptr;
	QLabel *ndiStatus_ = nullptr;

	QLabel *liveLabel_ = nullptr;
	QLabel *recLabel_ = nullptr;
	QLabel *statsLabel_ = nullptr;
	QWidget *topBar_ = nullptr;
	// 頂列會變長的文字：{完整, 精簡}
	QString statsText_[2], recText_[2], phoneText_[2], updateText_[2];
	QString topBarSig_;
	QLabel *clockLabel_ = nullptr;
	QPushButton *updateBtn_ = nullptr; // 查到新版時出現在頂列
	QPushButton *phoneBtn_ = nullptr;  // 手機攝影機：QR Code 與連線狀態
	PhoneLink *phone_ = nullptr;
	BackupCover *backup_ = nullptr;    // 手機斷線時自動播備用影片
	ReleaseInfo newRelease_;
	void OpenUpdateDialog(bool useKnownRelease);
	void ExportReport();
	void RefreshPageStreams();

	QTimer *statsTimer_ = nullptr;
	int perfTicks_ = 0;
	QTimer *saveTimer_ = nullptr;
	bool stoppingStream_ = false;
	int appliedFpsIndex_ = 3;
};

} // namespace meikou
