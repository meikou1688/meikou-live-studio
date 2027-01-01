#!/usr/bin/env python3
"""編譯前對 OBS 原始碼做的小修改（Windows 與 macOS 的 CI 都會執行，從儲存庫根目錄執行）。

obs-studio 是官方原始碼的子模組，不直接改它；要改的地方集中在這裡。
找不到要改的那一行就讓編譯失敗：OBS 改版時要回來確認，不能默默用沒改過的版本。
"""
import pathlib
import sys

MEDIA = "obs-studio/shared/media-playback/media-playback/"

PATCHES = [
    # 推流斷線後重試的間隔每次乘 1.5 倍，OBS 的上限是 15 分鐘：網路斷幾分鐘再恢復，可能又要空等好幾分鐘。
    # 改成最多等 10 秒（次數在 Engine.cpp 的 kReconnectTries）
    (
        "obs-studio/libobs/obs-output.c",
        "#define RECONNECT_RETRY_MAX_MSEC (15 * 60 * 1000)",
        "#define RECONNECT_RETRY_MAX_MSEC (10 * 1000)",
    ),
    # 斷線後要先收掉編碼器才能重連。電腦很忙、收尾超過 2 秒時，OBS 的重連會因為「還在使用中」直接失敗，
    # 而且沒有人會再試一次：畫面一直顯示重連中，其實永遠接不回來。改成等收尾完成再重連（按停止會馬上結束等待）
    (
        "obs-studio/libobs/obs-output.c",
        """\tif (os_event_timedwait(output->reconnect_stop_event, output->reconnect_retry_cur_msec) == ETIMEDOUT)
\t\tobs_output_actual_start(output);
""",
        """\tint wait = os_event_timedwait(output->reconnect_stop_event, output->reconnect_retry_cur_msec);
\t/* Meikou: starting fails while the last connection is still shutting down, and nothing would retry */
\twhile (wait == ETIMEDOUT && !delay_active(output) && active(output) && data_capture_ending(output))
\t\twait = os_event_timedwait(output->reconnect_stop_event, 20);
\tif (wait == ETIMEDOUT && !obs_output_actual_start(output))
\t\tblog(LOG_WARNING, "Output '%s': reconnect could not start", output->context.name);
""",
    ),

    # macOS：監看畫面改大小時，libobs 把更新排到主執行緒稍後再做。如果這時視窗已經關閉，
    # 它會去碰已經釋放的視窗而當機。監看畫面釋放時做記號，排隊中的更新看到記號就不做
    (
        "obs-studio/libobs-opengl/gl-cocoa.m",
        "#import <AppKit/AppKit.h>\n",
        """#import <AppKit/AppKit.h>
#import <objc/runtime.h>

/* Meikou: set on a swap chain's context once the swap chain is gone */
static const char meikou_swap_gone;
""",
    ),
    (
        "obs-studio/libobs-opengl/gl-cocoa.m",
        """    if (platformContext && swapContext) {
        CGLContextObj platformContextObj = platformContext.CGLContextObj;
        CGLLockContext(platformContextObj);
        CGLContextObj swapContextObj = swapContext.CGLContextObj;
""",
        """    if (platformContext && swapContext) {
        objc_setAssociatedObject(swapContext, &meikou_swap_gone, @YES, OBJC_ASSOCIATION_RETAIN);

        CGLContextObj platformContextObj = platformContext.CGLContextObj;
        CGLLockContext(platformContextObj);
        CGLContextObj swapContextObj = swapContext.CGLContextObj;
""",
    ),
    (
        "obs-studio/libobs-opengl/gl-cocoa.m",
        "            updateSwapchainFramebuffer(device, updateData);\n",
        """            if (!objc_getAssociatedObject(swapContext, &meikou_swap_gone))
                updateSwapchainFramebuffer(device, updateData);
""",
    ),

    # ---- 手機攝影機（SRT 監聽）的延遲 ----
    # OBS 的媒體來源連上後要先讀 0.7 秒左右的資料來判斷格式，然後從「第一格」開始用正常速度播，
    # 這段時間就變成永遠追不回來的延遲（手機剛連上時沒有馬上送關鍵畫面的話更久）。
    # 改成：判斷完格式先讀到最新的資料，舊的只解碼不顯示，再保留 LIVE_MARGIN 的緩衝開始播；
    # 緩衝不夠（畫面常常晚到）就自動加長一點，寧可多一點延遲也不要卡。只影響 srt://…mode=listener。
    (
        MEDIA + "media.h",
        "\tint64_t seek_pos;\n};",
        """\tint64_t seek_pos;

\t/* Meikou: live SRT listener input (phone camera) */
\tbool live;
\tbool live_synced;
\tint64_t live_begin;
\tint live_late_count;
\tint64_t live_late_max;
\tint64_t live_late_since;
\tint64_t live_late_last;
\tint64_t live_extra;
};""",
    ),
    (
        MEDIA + "media.c",
        "bool mp_media_prepare_frames(mp_media_t *m)\n{",
        """/* Meikou: a stream that still needs a frame has no packet waiting, so one has to be read.
 * (Always reading first, as for files, waits for the network and never catches up.) */
static inline bool mp_live_needs_packet(mp_media_t *m)
{
\tif (m->has_video && !m->v.frame_ready && !m->v.packets.size)
\t\treturn true;
\treturn m->has_audio && !m->a.frame_ready && !m->a.packets.size;
}

bool mp_media_prepare_frames(mp_media_t *m)
{""",
    ),
    (
        MEDIA + "media.c",
        "\t\tif (!m->eof) {\n\t\t\tint ret = mp_media_next_packet(m);",
        "\t\tif (!m->eof && (!m->live || mp_live_needs_packet(m))) {\n\t\t\tint ret = mp_media_next_packet(m);",
    ),
    (
        MEDIA + "media.c",
        "bool mp_media_reset(mp_media_t *m)\n{",
        """/* Meikou: live SRT listener input (phone camera), see tools/patch-obs.py */
#define LIVE_MARGIN 250000000LL       /* kept between arrival and playback */
#define LIVE_EXTRA_MAX 750000000LL    /* most that may be added when frames keep arriving late */
#define LIVE_CATCH_UP 1500000000LL    /* longest time without a picture while catching up */
#define LIVE_LATE_WINDOW 20000000000LL
#define LIVE_LATE_MIN 15000000LL
#define LIVE_LATE_OUTAGE 800000000LL  /* later than this is an outage, not jitter */

static inline int64_t mp_live_due(mp_media_t *m, int64_t pts)
{
\treturn m->play_sys_ts + pts - m->start_ts;
}

/* Read up to the newest data, then set the clock so that it plays LIVE_MARGIN after it arrives.
 * What is older is decoded but not shown (live_synced). */
static void mp_live_start(mp_media_t *m)
{
\tint64_t best[2] = {INT64_MIN, INT64_MIN};
\tconst int64_t begin = (int64_t)os_gettime_ns();
\tint64_t edge = 0;
\tint64_t now = begin;

\twhile (now - begin < 1500000000LL && (!edge || now - edge < 250000000LL)) {
\t\tconst size_t v_num = m->v.packets.size;
\t\tconst size_t a_num = m->a.packets.size;
\t\tconst int64_t before = now;

\t\tif (mp_media_next_packet(m) < 0)
\t\t\tbreak;
\t\tnow = (int64_t)os_gettime_ns();
\t\t/* the first read that has to wait for the network: everything older has been read */
\t\tif (!edge && now - before > 4000000LL)
\t\t\tedge = now;
\t\tif (!edge)
\t\t\tcontinue;

\t\tstruct mp_decode *d = m->v.packets.size > v_num ? &m->v : m->a.packets.size > a_num ? &m->a : NULL;
\t\tif (!d)
\t\t\tcontinue;
\t\tAVPacket *pkt = *(AVPacket **)deque_data(&d->packets, d->packets.size - sizeof(AVPacket *));
\t\tif (pkt->pts == AV_NOPTS_VALUE)
\t\t\tcontinue;
\t\tconst int64_t ahead = av_rescale_q(pkt->pts, d->stream->time_base, (AVRational){1, 1000000000}) - now;
\t\tint64_t *b = &best[d == &m->v ? 0 : 1];
\t\tif (ahead > *b)
\t\t\t*b = ahead;
\t}

\t/* the stream that arrives later decides */
\tint64_t ahead = best[0];
\tif (ahead == INT64_MIN || (best[1] != INT64_MIN && best[1] < ahead))
\t\tahead = best[1];

\tm->live_late_count = 0;
\tm->live_late_max = 0;
\tm->live_extra = 0;
\tif (ahead == INT64_MIN) {
\t\tm->live_synced = true;
\t\treturn;
\t}

\tm->base_ts = 0;
\tm->play_sys_ts = m->start_ts - ahead + LIVE_MARGIN;
\tm->next_ns = (uint64_t)m->play_sys_ts;
\tm->live_begin = now;
\tm->live_synced = false;
\tblog(LOG_INFO, "MP: live input: %d ms of old data skipped",
\t     (int)((now - m->play_sys_ts) / 1000000));
}

/* The next frame is ready. If frames keep arriving after their time, play a bit later from now on. */
static void mp_live_check(mp_media_t *m)
{
\tconst int64_t now = (int64_t)os_gettime_ns();
\tconst int64_t late = now - mp_live_due(m, mp_media_get_next_min_pts(m));

\tif (!m->live_synced) {
\t\tif (late > 0 && now - m->live_begin > LIVE_CATCH_UP) {
\t\t\t/* a slow computer, or a sender slower than real time: show what there is, never stay black */
\t\t\tm->play_sys_ts += late;
\t\t\tm->next_ns = (uint64_t)now;
\t\t\tm->live_synced = true;
\t\t\tblog(LOG_INFO, "MP: live input: could not catch up, playing %d ms late", (int)(late / 1000000));
\t\t\treturn;
\t\t}
\t\tm->live_synced = late <= 0;
\t\treturn;
\t}
\tif (late < LIVE_LATE_MIN || late > LIVE_LATE_OUTAGE)
\t\treturn;

\tif (!m->live_late_count || now - m->live_late_since > LIVE_LATE_WINDOW) {
\t\tm->live_late_since = now;
\t\tm->live_late_count = 0;
\t\tm->live_late_max = 0;
\t}
\tif (late > m->live_late_max)
\t\tm->live_late_max = late;
\t/* late frames within one second are one event */
\tif (m->live_late_count && now - m->live_late_last < 1000000000LL)
\t\treturn;
\tm->live_late_last = now;
\tif (++m->live_late_count < 3)
\t\treturn;

\tint64_t add = m->live_late_max + 30000000LL;
\tif (add > LIVE_EXTRA_MAX - m->live_extra)
\t\tadd = LIVE_EXTRA_MAX - m->live_extra;
\tm->live_late_count = 0;
\tif (add <= 0)
\t\treturn;
\tm->live_extra += add;
\tm->play_sys_ts += add;
\tm->next_ns += (uint64_t)add;
\tblog(LOG_INFO, "MP: live input: frames keep arriving late, playing %d ms later (%d ms in total)",
\t     (int)(add / 1000000), (int)(m->live_extra / 1000000));
}

bool mp_media_reset(mp_media_t *m)
{""",
    ),
    (
        MEDIA + "media.c",
        "\tm->pause = false;\n\n\tif (!active && m->is_local_file && m->v_preload_cb)",
        """\tif (m->live && active)
\t\tmp_live_start(m);

\tm->pause = false;

\tif (!active && m->is_local_file && m->v_preload_cb)""",
    ),
    (
        MEDIA + "media.c",
        "\tif (audio.format == AUDIO_FORMAT_UNKNOWN)\n\t\treturn;\n",
        """\tif (audio.format == AUDIO_FORMAT_UNKNOWN)
\t\treturn;
\tif (m->live && !m->live_synced)
\t\treturn;
""",
    ),
    (
        MEDIA + "media.c",
        "\t\td->got_first_keyframe = true;\n\t}\n",
        """\t\td->got_first_keyframe = true;
\t}
\tif (m->live && !m->live_synced)
\t\treturn;
""",
    ),
    (
        MEDIA + "media.c",
        "\t\t\tmp_media_calc_next_ns(m);\n",
        """\t\t\tmp_media_calc_next_ns(m);
\t\t\tif (m->live)
\t\t\t\tmp_live_check(m);
""",
    ),
    (
        MEDIA + "media.c",
        "\tm->hw = info->hardware_decoding;\n",
        """\tm->hw = info->hardware_decoding;
\tm->live = !info->is_local_file && m->path && strncmp(m->path, "srt://", 6) == 0 &&
\t\t  strstr(m->path, "mode=listener") != NULL;
""",
    ),
    # 多執行緒「一次解好幾格」會多等「執行緒數 − 1」格（16 執行緒、30 fps 就是半秒），硬體解碼也一樣；直播改成一格一格解
    (
        MEDIA + "decode.c",
        "\t\tc->thread_count = 0;\n",
        """\t\tc->thread_count = 0;
\tif (d->m->live) {
\t\tc->thread_type = FF_THREAD_SLICE;
\t\tc->flags |= AV_CODEC_FLAG_LOW_DELAY;
\t}
""",
    ),
]

for name, old, new in PATCHES:
    path = pathlib.Path(name)
    raw = path.read_bytes()
    crlf = b"\r\n" in raw  # Windows 的 git 可能把換行轉成 CRLF
    data = raw.decode("utf-8").replace("\r\n", "\n")
    if new in data:
        print(f"{name}: already patched")
        continue
    if data.count(old) != 1:
        sys.exit(f"{name}: expected exactly one {old!r}; check whether OBS changed it")
    data = data.replace(old, new)
    path.write_bytes((data.replace("\n", "\r\n") if crlf else data).encode("utf-8"))
    print(f"{name}: {new.strip().splitlines()[0]}")
