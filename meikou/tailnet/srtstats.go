package main

// 手機攝影機（SRT）連線紀錄：轉送時順便看 SRT 封包的標頭（標頭沒有加密，畫面內容有加密，看不到也不需要），
// 每秒寫一行到 <dir>/phone-srt.log，「匯出問題報告」會附上。
// 這樣手機畫面花掉時，看紀錄就知道封包有沒有到、缺了多少、有沒有補回來、是不是大封包都沒到（MTU 問題）、
// 走直連還是中繼，不用再猜。
//
// SRT 封包格式（RFC 草案 draft-sharabayko-srt）：
//   資料封包：第 0 位元 = 0，序號 31 位元；第二個 32 位元的第 5 位元（由高位數第 6 個）是 R（重送）旗標
//   控制封包：第 0 位元 = 1，接著 15 位元的類型：2 = ACK（第 5 個 32 位元是 RTT 微秒）、3 = NAK（遺失清單）

import (
	"encoding/binary"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sync"
	"time"
)

const (
	srtLogName = "phone-srt.log"
	srtLogMax  = 4 << 20 // 超過就換一份，舊的改名 .1（只留一份舊的）
	// Tailscale 的 MTU 是 1280：UDP 內容超過 1252 位元組（加上 28 位元組標頭）就要分片
	tailscaleMTUPayload = 1280 - 28
	// 缺了這麼久還沒補到，就算真的掉了（畫面會花）
	srtGiveUp  = 3 * time.Second
	maxMissing = 20000
)

// srtLogger：所有手機共用一個紀錄檔
type srtLogger struct {
	mu   sync.Mutex
	path string
	w    io.WriteCloser
	size int64
}

var srtLog *srtLogger

func openSRTLog(dir string) *srtLogger {
	l := &srtLogger{path: filepath.Join(dir, srtLogName)}
	if f, err := os.OpenFile(l.path, os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o600); err == nil {
		l.w = f
		if st, err := f.Stat(); err == nil {
			l.size = st.Size()
		}
	}
	return l
}

func (l *srtLogger) Printf(format string, a ...any) {
	if l == nil {
		return
	}
	line := time.Now().Format("2006-01-02 15:04:05 ") + fmt.Sprintf(format, a...) + "\n"
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.w == nil {
		return
	}
	if l.size+int64(len(line)) > srtLogMax {
		_ = l.w.Close()
		_ = os.Rename(l.path, l.path+".1")
		f, err := os.OpenFile(l.path, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o600)
		if err != nil {
			l.w = nil
			return
		}
		l.w, l.size = f, 0
	}
	n, _ := io.WriteString(l.w, line)
	l.size += int64(n)
}

// Close：關掉紀錄檔（Windows 開著的檔案不能刪）
func (l *srtLogger) Close() {
	if l == nil {
		return
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.w != nil {
		_ = l.w.Close()
		l.w = nil
	}
}

// srtTracker：一支手機（一個 UDP 來源）一個
type srtTracker struct {
	mu      sync.Mutex
	log     func(format string, a ...any)
	name    string
	path    func() string // 直連／中繼（可以是 nil）
	started time.Time
	last    time.Time

	haveSeq bool
	next    uint32               // 下一個預期的序號
	missing map[uint32]time.Time // 還沒到的序號 → 發現缺的時間

	// 這一秒
	pk, bytes, small, mid, big int
	retrans, gaps, recovered   int
	dup, lostForGood           int
	naks, nakLost, ctrlIn      int
	rttUS                      uint32
	// 全部
	totPk, totGaps, totRecovered, totLost, totBig int
	pathText                                      string
	lastPath                                      time.Time
}

func newSRTTracker(name string, log func(string, ...any), path func() string) *srtTracker {
	now := time.Now()
	t := &srtTracker{log: log, name: name, path: path, started: now, last: now, missing: map[uint32]time.Time{}}
	t.log("%s 開始收到手機的 SRT", name)
	return t
}

// seqAfter：a 是否在 b 之後（31 位元序號會繞回）
func seqAfter(a, b uint32) bool {
	d := (a - b) & 0x7fffffff
	return d != 0 && d < 0x40000000
}

// In：手機 → 導播機
func (t *srtTracker) In(b []byte) {
	if len(b) < 16 {
		return
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	now := time.Now()
	if b[0]&0x80 != 0 {
		t.ctrlIn++
	} else {
		seq := binary.BigEndian.Uint32(b[0:4]) & 0x7fffffff
		retx := binary.BigEndian.Uint32(b[4:8])&(1<<26) != 0
		t.pk++
		t.totPk++
		t.bytes += len(b)
		switch {
		case len(b) <= 400:
			t.small++
		case len(b) <= tailscaleMTUPayload:
			t.mid++
		default:
			t.big++
			t.totBig++
		}
		if retx {
			t.retrans++
		}
		switch {
		case !t.haveSeq:
			t.haveSeq = true
			t.next = seq + 1
		case seq == t.next:
			t.next = (seq + 1) & 0x7fffffff
		case seqAfter(seq, t.next):
			gap := int((seq - t.next) & 0x7fffffff)
			t.gaps += gap
			t.totGaps += gap
			for s, i := t.next, 0; i < gap && len(t.missing) < maxMissing; s, i = (s+1)&0x7fffffff, i+1 {
				t.missing[s] = now
			}
			t.next = (seq + 1) & 0x7fffffff
		default: // 比預期早的序號：補回來的，或重複收到
			if _, ok := t.missing[seq]; ok {
				delete(t.missing, seq)
				t.recovered++
				t.totRecovered++
			} else {
				t.dup++
			}
		}
	}
	t.flushLocked(now, false)
}

// Out：導播機 → 手機（ACK 有 RTT、NAK 有遺失清單）
func (t *srtTracker) Out(b []byte) {
	if len(b) < 16 || b[0]&0x80 == 0 {
		return
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	switch binary.BigEndian.Uint16(b[0:2]) & 0x7fff {
	case 2: // ACK：CIF 第 2 個欄位是 RTT（微秒）
		if len(b) >= 24 {
			t.rttUS = binary.BigEndian.Uint32(b[20:24])
		}
	case 3: // NAK：單一序號，或「開頭（最高位元 1）＋結尾」的範圍
		t.naks++
		cif := b[16:]
		for i := 0; i+4 <= len(cif); i += 4 {
			v := binary.BigEndian.Uint32(cif[i:])
			if v&0x80000000 != 0 && i+8 <= len(cif) {
				end := binary.BigEndian.Uint32(cif[i+4:]) & 0x7fffffff
				t.nakLost += int((end-(v&0x7fffffff))&0x7fffffff) + 1
				i += 4
			} else {
				t.nakLost++
			}
		}
	}
	t.flushLocked(time.Now(), false)
}

// Close：連線結束時寫最後一行與總結
func (t *srtTracker) Close() {
	t.mu.Lock()
	defer t.mu.Unlock()
	t.flushLocked(time.Now(), true)
	lostPct := 0.0
	if t.totPk > 0 {
		lostPct = float64(t.totLost) * 100 / float64(t.totPk+t.totLost)
	}
	t.log("%s 結束：共 %s，收到 %d 包（其中超過 Tailscale MTU 的大封包 %d 包），缺 %d 補回 %d，真的掉了 %d（%.2f%%）",
		t.name, time.Since(t.started).Round(time.Second), t.totPk, t.totBig, t.totGaps, t.totRecovered, t.totLost, lostPct)
}

func (t *srtTracker) flushLocked(now time.Time, force bool) {
	if !force && now.Sub(t.last) < time.Second {
		return
	}
	for s, at := range t.missing {
		if now.Sub(at) > srtGiveUp {
			delete(t.missing, s)
			t.lostForGood++
			t.totLost++
		}
	}
	if t.path != nil && now.Sub(t.lastPath) > 5*time.Second {
		t.lastPath = now
		go func() {
			p := t.path()
			t.mu.Lock()
			t.pathText = p
			t.mu.Unlock()
		}()
	}
	secs := now.Sub(t.last).Seconds()
	t.last = now
	if t.pk == 0 && t.ctrlIn == 0 && t.naks == 0 && !force {
		return
	}
	kbps := 0
	if secs > 0 {
		kbps = int(float64(t.bytes) * 8 / 1000 / secs)
	}
	t.log("%s %s 收 %d 包 %d kbps（小 %d／中 %d／大 %d）重送 %d｜缺 %d 補回 %d 重複 %d 真的掉了 %d 還在等 %d｜NAK %d 次 %d 包｜RTT %d ms",
		t.name, t.pathText, t.pk, kbps, t.small, t.mid, t.big, t.retrans,
		t.gaps, t.recovered, t.dup, t.lostForGood, len(t.missing), t.naks, t.nakLost, t.rttUS/1000)
	t.pk, t.bytes, t.small, t.mid, t.big = 0, 0, 0, 0, 0
	t.retrans, t.gaps, t.recovered, t.dup, t.lostForGood = 0, 0, 0, 0, 0
	t.naks, t.nakLost, t.ctrlIn = 0, 0, 0
}
