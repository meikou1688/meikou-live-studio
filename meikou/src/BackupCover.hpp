#pragma once

#include <QDialog>
#include <QObject>
#include <QString>

#include <obs.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class QCheckBox;
class QLabel;
class QLineEdit;
class QSpinBox;
class QTimer;

namespace meikou {

class Engine;
struct Input;

// ---------------------------------------------------------------------------
// 斷線備用影片
//
// 播出中的手機攝影機斷線超過設定的秒數，就自動把播出畫面換成預先選好的影片或音樂；
// 手機連回來、畫面穩定後自動切回直播。導播的預覽／播出狀態與 Tally 都不變，
// 導播在備用影片播出時自己切換畫面，會以導播的操作為準。
// ---------------------------------------------------------------------------

struct BackupSettings {
	bool enabled = false;
	QString file;     // 影片或音樂
	int seconds = 15; // 斷線幾秒後開始播
	int volume = 100; // 0–100 %

	static BackupSettings Load();
	void Save() const;
};

// 一台手機攝影機的訊號狀態。時間都是毫秒，由外面傳入，方便測試
class SignalWatch {
public:
	static constexpr int64_t kStableMs = 2000; // 連回來要穩定這麼久才算恢復，避免一直跳來跳去

	// hasPicture：目前有沒有畫面；lastDataMs：最後一次收到聲音資料的時間（沒有就傳 -1）。
	// SRT 要大約 5 秒收不到資料才會判定斷線，所以用最後收到資料的時間當作斷線的起點
	void Update(int64_t nowMs, bool hasPicture, int64_t lastDataMs);
	bool EverSeen() const { return seen_; } // 從來沒連上過的手機不算斷線
	bool HasPicture() const { return good_; }
	bool Stable(int64_t nowMs) const { return good_ && nowMs - goodSince_ >= kStableMs; }
	int64_t LostFor(int64_t nowMs) const { return seen_ && lostAt_ >= 0 ? nowMs - lostAt_ : 0; }

private:
	bool seen_ = false;
	bool good_ = false;
	int64_t goodSince_ = 0;
	int64_t lostAt_ = -1;
};

class BackupCover : public QObject {
	Q_OBJECT

public:
	// cardDir：放「訊號中斷」圖卡的資料夾（只有音樂，或影片打不開時顯示）
	BackupCover(Engine &engine, const QString &cardDir, QObject *parent = nullptr);
	~BackupCover() override;

	const BackupSettings &Settings() const { return settings_; }
	void SetSettings(const BackupSettings &s); // 立即生效；不會存檔
	bool Showing() const;

signals:
	void Changed(); // 開始或結束播出備用影片

private:
	struct Cam {
		std::string uid;
		obs_source_t *source = nullptr;
		SignalWatch watch;
		std::atomic<int64_t> lastAudioMs{-1};
	};
	static void OnAudio(void *param, obs_source_t *, const struct audio_data *, bool);
	void SyncCams();
	void DropCam(Cam &cam);
	Cam *FindCam(const std::string &uid);
	void Tick();

	Engine &engine_;
	QString cardDir_;
	QString card_;
	BackupSettings settings_;
	std::vector<std::unique_ptr<Cam>> cams_;
	QTimer *timer_ = nullptr;
	bool wasShowing_ = false;
	int64_t hiddenAtMs_ = 0;
};

// 設定視窗
class BackupDialog : public QDialog {
	Q_OBJECT

public:
	explicit BackupDialog(const BackupSettings &current, QWidget *parent = nullptr);
	BackupSettings Result() const;

private:
	void Refresh();

	QCheckBox *enabled_ = nullptr;
	QLineEdit *file_ = nullptr;
	QSpinBox *seconds_ = nullptr;
	QSpinBox *volume_ = nullptr;
	QLabel *note_ = nullptr;
};

} // namespace meikou
