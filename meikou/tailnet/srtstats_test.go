package main

import (
	"encoding/binary"
	"fmt"
	"strings"
	"sync"
	"testing"
	"time"
)

func srtData(seq uint32, retx bool, size int) []byte {
	b := make([]byte, size)
	binary.BigEndian.PutUint32(b[0:], seq&0x7fffffff)
	w := uint32(0xC0000000) // 單一封包
	if retx {
		w |= 1 << 26
	}
	binary.BigEndian.PutUint32(b[4:], w)
	return b
}

func srtNak(ranges ...[2]uint32) []byte {
	b := make([]byte, 16)
	binary.BigEndian.PutUint16(b[0:], 0x8000|3)
	for _, r := range ranges {
		if r[0] == r[1] {
			b = binary.BigEndian.AppendUint32(b, r[0])
		} else {
			b = binary.BigEndian.AppendUint32(b, r[0]|0x80000000)
			b = binary.BigEndian.AppendUint32(b, r[1])
		}
	}
	return b
}

func srtAck(rttUS uint32) []byte {
	b := make([]byte, 44)
	binary.BigEndian.PutUint16(b[0:], 0x8000|2)
	binary.BigEndian.PutUint32(b[20:], rttUS)
	return b
}

type capLog struct {
	mu    sync.Mutex
	lines []string
}

func (c *capLog) Printf(f string, a ...any) {
	c.mu.Lock()
	c.lines = append(c.lines, fmt.Sprintf(f, a...))
	c.mu.Unlock()
}

func (c *capLog) all() string {
	c.mu.Lock()
	defer c.mu.Unlock()
	return strings.Join(c.lines, "\n")
}

// 缺的封包補回來不算掉；一直沒補到的（3 秒）才算真的掉了；大封包（超過 Tailscale MTU）另外計數
func TestSRTTrackerCountsLossAndRecovery(t *testing.T) {
	var lg capLog
	tr := newSRTTracker("[測試]", lg.Printf, func() string { return "直連" })
	base := uint32(0x7ffffff0) // 跨過序號繞回
	for i := uint32(0); i < 20; i++ {
		if i == 5 || i == 6 || i == 12 {
			continue // 掉了 3 個
		}
		tr.In(srtData(base+i, false, 1332))
	}
	tr.Out(srtNak([2]uint32{(base + 5) & 0x7fffffff, (base + 6) & 0x7fffffff}, [2]uint32{(base + 12) & 0x7fffffff, (base + 12) & 0x7fffffff}))
	tr.Out(srtAck(85000))
	tr.In(srtData(base+5, true, 1332))  // 補回
	tr.In(srtData(base+5, true, 1332))  // 重複
	tr.In(srtData(base+30, false, 200)) // 小封包；中間 20~29 缺
	tr.mu.Lock()
	if tr.totGaps != 3+10 || tr.totRecovered != 1 || tr.dup != 1 || tr.nakLost != 3 || tr.naks != 1 || tr.rttUS != 85000 {
		t.Fatalf("gaps=%d recovered=%d dup=%d nakLost=%d naks=%d rtt=%d", tr.totGaps, tr.totRecovered, tr.dup, tr.nakLost, tr.naks, tr.rttUS)
	}
	if tr.totBig != 19 || tr.small != 1 {
		t.Fatalf("big=%d small=%d", tr.totBig, tr.small)
	}
	// 讓缺的封包「過期」：還沒補到的 12 個算真的掉了
	for s := range tr.missing {
		tr.missing[s] = time.Now().Add(-4 * time.Second)
	}
	tr.mu.Unlock()
	tr.Close()
	if tr.totLost != 12 {
		t.Fatalf("真的掉了 %d，應該 12", tr.totLost)
	}
	out := lg.all()
	for _, want := range []string{"開始收到手機的 SRT", "真的掉了 12", "大封包 19 包", "RTT 85 ms", "NAK 1 次 3 包"} {
		if !strings.Contains(out, want) {
			t.Fatalf("紀錄少了「%s」：\n%s", want, out)
		}
	}
}

func TestSRTLogRotates(t *testing.T) {
	l := openSRTLog(t.TempDir())
	defer l.Close() // Windows：開著的檔案刪不掉
	big := strings.Repeat("x", 1<<20)
	for i := 0; i < 6; i++ {
		l.Printf("%s", big)
	}
	if l.size > srtLogMax {
		t.Fatalf("紀錄 %d 位元組，超過上限", l.size)
	}
}
