#pragma once

#include <QHash>
#include <QObject>
#include <QTimer>

#include <obs.h>

namespace meikou {

// 使用者最後按的是播放、暫停還是停止。
// OBS 的影片播放器停止時是由背景執行緒稍後處理；停止後馬上按播放，晚到的「停止」會把
// 播放或緊接著的暫停吃掉，所以 0.4 秒後要照使用者最後的操作再確認一次。只在介面執行緒使用。
enum class MediaWant { Play, Pause, Stop };

struct MediaPending {
	quint64 id = 0;
	MediaWant want = MediaWant::Play;
};

// 還在等確認的播放（確認完就移除）
inline QHash<obs_source_t *, MediaPending> &MediaPendings()
{
	static QHash<obs_source_t *, MediaPending> map;
	return map;
}

inline void MediaSetWant(obs_source_t *src, MediaWant want)
{
	auto it = MediaPendings().find(src);
	if (it != MediaPendings().end())
		it->want = want;
}

inline void MediaConfirm(QObject *ctx, obs_source_t *src, quint64 id, int retries)
{
	obs_weak_source_t *weak = obs_source_get_weak_source(src);
	QTimer::singleShot(400, ctx, [ctx, weak, src, id, retries] {
		obs_source_t *s = obs_weak_source_get_source(weak);
		obs_weak_source_release(weak);
		const MediaPending p = MediaPendings().value(src);
		if (p.id != id) { // 之後又重新播放過，由新的那次確認
			obs_source_release(s);
			return;
		}
		bool again = false;
		if (s && p.want == MediaWant::Pause) {
			obs_source_media_play_pause(s, true); // 暫停可能被晚到的「停止」清掉，再送一次
		} else if (s && p.want == MediaWant::Play) {
			const obs_media_state st = obs_source_media_get_state(s);
			again = retries > 0 && (st == OBS_MEDIA_STATE_STOPPED || st == OBS_MEDIA_STATE_ENDED ||
						st == OBS_MEDIA_STATE_NONE);
		}
		if (again) {
			obs_source_media_restart(s);
			MediaConfirm(ctx, s, id, retries - 1);
		} else {
			MediaPendings().remove(src);
		}
		obs_source_release(s);
	});
}

// 從頭播放，並在 0.4 秒後確認真的在播；發現又停了就再送一次（最多再送 2 次）
inline void MediaPlayFromStart(QObject *ctx, obs_source_t *src)
{
	if (!src)
		return;
	obs_source_media_restart(src);
	if (!ctx)
		return;
	static quint64 lastId = 0;
	const quint64 id = ++lastId;
	MediaPendings().insert(src, MediaPending{id, MediaWant::Play});
	MediaConfirm(ctx, src, id, 2);
}

// 播放鍵：播放中→暫停；暫停中→繼續；停止或播完→從頭播放
inline void MediaTogglePlay(QObject *ctx, obs_source_t *src)
{
	if (!src)
		return;
	switch (obs_source_media_get_state(src)) {
	case OBS_MEDIA_STATE_PLAYING:
		MediaSetWant(src, MediaWant::Pause);
		obs_source_media_play_pause(src, true);
		break;
	case OBS_MEDIA_STATE_PAUSED:
		MediaSetWant(src, MediaWant::Play);
		obs_source_media_play_pause(src, false);
		break;
	default:
		MediaPlayFromStart(ctx, src);
		break;
	}
}

// 停止鍵
inline void MediaStop(obs_source_t *src)
{
	if (!src)
		return;
	MediaSetWant(src, MediaWant::Stop);
	obs_source_media_stop(src);
}

} // namespace meikou
