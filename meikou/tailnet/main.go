// meikou-tailnet：Meikou Live Studio 內建的 Tailscale 連線元件。
//
// 用 Tailscale 官方的 tsnet（BSD-3-Clause）在程式裡直接加入 tailnet：
// 網路堆疊在使用者空間執行，不用另外安裝 Tailscale、不建虛擬網卡、不需要管理員權限。
// 只有導播機自己的連線會走 tailnet，不影響這台電腦的其他程式。
//
// 主程式用 QProcess 啟動這個元件，用標準輸入／輸出交換一行一個 JSON：
//
//	主程式 → 元件：{"cmd":"forward","tcp":[47801],"udp":[9000]}   把 tailnet 上這些埠轉到 127.0.0.1
//	              {"cmd":"logout"}                                  登出並清除這台的登入資料
//	元件 → 主程式：{"state":"NeedsLogin","authURL":"https://…"}     需要在瀏覽器登入
//	              {"state":"Running","ip":"100.x.y.z","dns":"…"}    已連上
//	              {"state":"…","error":"…"}
//
// 標準輸入關閉（主程式結束或當機）時，元件也跟著結束，不會留在背景。
// 登入金鑰（auth key）只從環境變數 MEIKOU_TS_AUTHKEY 讀，不會出現在命令列或記錄檔。
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/netip"
	"os"
	"sort"
	"strconv"
	"sync"
	"time"

	"tailscale.com/ipn"
	"tailscale.com/net/netns"
	"tailscale.com/tsnet"
)

var version = "dev"

type event struct {
	State   string `json:"state,omitempty"`
	AuthURL string `json:"authURL,omitempty"`
	IP      string `json:"ip,omitempty"`
	DNS     string `json:"dns,omitempty"`
	Error   string `json:"error,omitempty"`
	Version string `json:"version,omitempty"`
}

type command struct {
	Cmd string `json:"cmd"`
	TCP []int  `json:"tcp"`
	UDP []int  `json:"udp"`
}

var (
	outMu sync.Mutex
	enc   = json.NewEncoder(os.Stdout)
)

func emit(e event) {
	outMu.Lock()
	defer outMu.Unlock()
	_ = enc.Encode(e)
}

func main() {
	dir := flag.String("dir", "", "登入資料存放的資料夾")
	hostname := flag.String("hostname", "meikou-live-studio", "在 tailnet 上顯示的名稱")
	controlURL := flag.String("control-url", "", "自架 Headscale 的網址（空白＝Tailscale 官方）")
	showVersion := flag.Bool("version", false, "顯示版本")
	flag.Parse()

	if *showVersion {
		fmt.Println("meikou-tailnet", version)
		return
	}
	if *dir == "" {
		fmt.Fprintln(os.Stderr, "需要 -dir")
		os.Exit(2)
	}
	if os.Getenv("MEIKOU_TAILNET_TEST") == "1" {
		netns.SetEnabled(false) // 只給自動測試用：測試用的控制伺服器在 127.0.0.1
	}
	// 不把除錯記錄上傳到 Tailscale 的記錄伺服器：tsnet 不看 TS_NO_LOGS_NO_SUPPORT，
	// 所以 CI 一律用 -tags ts_omit_logtail 編譯（拿掉記錄上傳功能）；這行留著給其他元件
	os.Setenv("TS_NO_LOGS_NO_SUPPORT", "true")
	log.SetOutput(os.Stderr)
	log.SetFlags(log.LstdFlags)

	srv := &tsnet.Server{
		Dir:        *dir,
		Hostname:   *hostname,
		ControlURL: *controlURL,
		AuthKey:    os.Getenv("MEIKOU_TS_AUTHKEY"),
		Logf:       func(string, ...any) {}, // 底層細節不印
		UserLogf:   log.Printf,
	}
	os.Unsetenv("MEIKOU_TS_AUTHKEY")

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	emit(event{State: "Starting", Version: version})
	if err := srv.Start(); err != nil {
		emit(event{State: "Error", Error: err.Error()})
		os.Exit(1)
	}

	srtLog = openSRTLog(*dir)
	fw := newForwarder(srv)
	go watch(ctx, srv, fw)

	// 讀主程式的指令；標準輸入關閉就結束
	sc := bufio.NewScanner(os.Stdin)
	for sc.Scan() {
		var c command
		if err := json.Unmarshal(sc.Bytes(), &c); err != nil {
			continue
		}
		switch c.Cmd {
		case "forward":
			fw.SetPorts(c.TCP, c.UDP)
		case "logout":
			if lc, err := srv.LocalClient(); err == nil {
				lctx, lcancel := context.WithTimeout(ctx, 10*time.Second)
				err = lc.Logout(lctx)
				lcancel()
				if err != nil {
					emit(event{State: "Error", Error: err.Error()})
				}
			}
		case "quit":
			goto done
		}
	}
done:
	fw.Close()
	srtLog.Close()
	cancel()
	_ = srv.Close()
}

// watch 追蹤登入狀態，連上之後開始轉送
func watch(ctx context.Context, srv *tsnet.Server, fw *forwarder) {
	lc, err := srv.LocalClient()
	if err != nil {
		emit(event{State: "Error", Error: err.Error()})
		return
	}
	for ctx.Err() == nil {
		w, err := lc.WatchIPNBus(ctx, ipn.NotifyInitialState)
		if err != nil {
			time.Sleep(time.Second)
			continue
		}
		var lastState, lastURL string
		for {
			n, err := w.Next()
			if err != nil {
				break
			}
			if n.ErrMessage != nil {
				emit(event{State: "Error", Error: *n.ErrMessage})
			}
			if n.BrowseToURL != nil && *n.BrowseToURL != lastURL {
				lastURL = *n.BrowseToURL
				emit(event{State: "NeedsLogin", AuthURL: lastURL})
			}
			if n.State == nil {
				continue
			}
			st := n.State.String()
			if st == lastState {
				continue
			}
			lastState = st
			switch *n.State {
			case ipn.Running:
				ip4, _ := srv.TailscaleIPs()
				dns := ""
				if stc, err := lc.StatusWithoutPeers(ctx); err == nil && stc.Self != nil {
					dns = trimDot(stc.Self.DNSName)
				}
				fw.SetIP(ip4)
				emit(event{State: "Running", IP: ip4.String(), DNS: dns})
			case ipn.NeedsLogin:
				fw.SetIP(netip.Addr{})
				if lastURL == "" {
					// 還沒拿到登入網址：請控制伺服器產生一個
					go func() { _ = lc.StartLoginInteractive(ctx) }()
				}
				emit(event{State: "NeedsLogin", AuthURL: lastURL})
			default:
				fw.SetIP(netip.Addr{})
				emit(event{State: st})
			}
		}
		w.Close()
	}
}

func trimDot(s string) string {
	if len(s) > 0 && s[len(s)-1] == '.' {
		return s[:len(s)-1]
	}
	return s
}

// ---------------------------------------------------------------------------
// 轉送：tailnet 上的 TCP／UDP 埠 → 本機 127.0.0.1 同一個埠
// ---------------------------------------------------------------------------

type forwarder struct {
	srv *tsnet.Server

	mu   sync.Mutex
	ip   netip.Addr
	tcp  []int
	udp  []int
	open map[string]io.Closer // "tcp:47801" → listener
}

func newForwarder(srv *tsnet.Server) *forwarder {
	return &forwarder{srv: srv, open: map[string]io.Closer{}}
}

func (f *forwarder) SetPorts(tcp, udp []int) {
	f.mu.Lock()
	f.tcp = clean(tcp)
	f.udp = clean(udp)
	f.mu.Unlock()
	f.apply()
}

func (f *forwarder) SetIP(ip netip.Addr) {
	f.mu.Lock()
	changed := f.ip != ip
	f.ip = ip
	f.mu.Unlock()
	if changed {
		f.closeAll()
	}
	f.apply()
}

func (f *forwarder) Close() { f.closeAll() }

func (f *forwarder) closeAll() {
	f.mu.Lock()
	defer f.mu.Unlock()
	for k, c := range f.open {
		_ = c.Close()
		delete(f.open, k)
	}
}

func clean(ports []int) []int {
	seen := map[int]bool{}
	var out []int
	for _, p := range ports {
		if p > 0 && p < 65536 && !seen[p] {
			seen[p] = true
			out = append(out, p)
		}
	}
	sort.Ints(out)
	return out
}

func (f *forwarder) apply() {
	f.mu.Lock()
	defer f.mu.Unlock()
	if !f.ip.IsValid() {
		return
	}
	want := map[string]bool{}
	for _, p := range f.tcp {
		want["tcp:"+strconv.Itoa(p)] = true
	}
	for _, p := range f.udp {
		want["udp:"+strconv.Itoa(p)] = true
	}
	for k, c := range f.open {
		if !want[k] {
			_ = c.Close()
			delete(f.open, k)
		}
	}
	for _, p := range f.tcp {
		k := "tcp:" + strconv.Itoa(p)
		if _, ok := f.open[k]; ok {
			continue
		}
		ln, err := f.srv.Listen("tcp", ":"+strconv.Itoa(p))
		if err != nil {
			emit(event{State: "Error", Error: fmt.Sprintf("TCP %d：%v", p, err)})
			continue
		}
		f.open[k] = ln
		go serveTCP(ln, p)
	}
	for _, p := range f.udp {
		k := "udp:" + strconv.Itoa(p)
		if _, ok := f.open[k]; ok {
			continue
		}
		pc, err := f.srv.ListenPacket("udp", netip.AddrPortFrom(f.ip, uint16(p)).String())
		if err != nil {
			emit(event{State: "Error", Error: fmt.Sprintf("UDP %d：%v", p, err)})
			continue
		}
		f.open[k] = pc
		go serveUDP(pc, p, f.peerPath)
	}
}

// peerPath：手機（tailnet 位址 ip）目前是直連還是經 DERP 中繼
func (f *forwarder) peerPath(ip string) string {
	lc, err := f.srv.LocalClient()
	if err != nil {
		return ""
	}
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	st, err := lc.Status(ctx)
	if err != nil {
		return ""
	}
	for _, p := range st.Peer {
		for _, a := range p.TailscaleIPs {
			if a.String() != ip {
				continue
			}
			if p.CurAddr != "" {
				return "直連"
			}
			if p.Relay != "" {
				return "經中繼 " + p.Relay
			}
			return ""
		}
	}
	return ""
}

func local(p int) string { return net.JoinHostPort("127.0.0.1", strconv.Itoa(p)) }

func serveTCP(ln net.Listener, port int) {
	for {
		c, err := ln.Accept()
		if err != nil {
			return
		}
		go func() {
			defer c.Close()
			d, err := net.DialTimeout("tcp", local(port), 5*time.Second)
			if err != nil {
				return
			}
			defer d.Close()
			done := make(chan struct{}, 2)
			go func() { _, _ = io.Copy(d, c); closeWrite(d); done <- struct{}{} }()
			go func() { _, _ = io.Copy(c, d); closeWrite(c); done <- struct{}{} }()
			<-done
			<-done
		}()
	}
}

func closeWrite(c net.Conn) {
	if cw, ok := c.(interface{ CloseWrite() error }); ok {
		_ = cw.CloseWrite()
	}
}

const udpIdle = 60 * time.Second

// bigBuffers：UDP 讀寫緩衝盡量加大。macOS 超過系統上限（約 6 MB）會整個設定失敗、
// 停在預設的小緩衝，所以從大到小試到成功為止。
func bigBuffers(c *net.UDPConn) {
	for _, n := range []int{8 << 20, 4 << 20, 2 << 20, 1 << 20} {
		if c.SetReadBuffer(n) == nil {
			break
		}
	}
	for _, n := range []int{8 << 20, 4 << 20, 2 << 20, 1 << 20} {
		if c.SetWriteBuffer(n) == nil {
			break
		}
	}
}

// serveUDP：每個遠端位址（手機）各開一個本機 UDP 連線，回程封包原路送回。
// SRT 是 UDP，手機攝影機的影音走這裡。
func serveUDP(pc net.PacketConn, port int, path func(ip string) string) {
	var mu sync.Mutex
	sessions := map[string]*net.UDPConn{}
	trackers := map[string]*srtTracker{}
	defer func() {
		mu.Lock()
		for _, s := range sessions {
			_ = s.Close()
		}
		mu.Unlock()
	}()
	buf := make([]byte, 64*1024)
	for {
		n, from, err := pc.ReadFrom(buf)
		if err != nil {
			return // 埠已關閉
		}
		key := from.String()
		mu.Lock()
		s := sessions[key]
		if s == nil {
			raddr, _ := net.ResolveUDPAddr("udp", local(port))
			s, err = net.DialUDP("udp", nil, raddr)
			if err != nil {
				mu.Unlock()
				continue
			}
			// 手機送關鍵畫格時一次上百個封包：緩衝加大，回程（SRT 確認封包）也不會被丟
			bigBuffers(s)
			sessions[key] = s
			ip := key
			if ap, err := netip.ParseAddrPort(key); err == nil {
				ip = ap.Addr().String()
			}
			tr := newSRTTracker(fmt.Sprintf("[埠 %d %s]", port, ip), srtLog.Printf, func() string {
				if path == nil {
					return ""
				}
				return path(ip)
			})
			trackers[key] = tr
			go func(s *net.UDPConn, from net.Addr, key string, tr *srtTracker) {
				rb := make([]byte, 64*1024)
				for {
					_ = s.SetReadDeadline(time.Now().Add(udpIdle))
					m, err := s.Read(rb)
					if err != nil {
						break // 60 秒沒有回程封包，或連線已關閉
					}
					tr.Out(rb[:m])
					if _, err := pc.WriteTo(rb[:m], from); err != nil {
						break
					}
				}
				mu.Lock()
				if sessions[key] == s {
					delete(sessions, key)
					delete(trackers, key)
				}
				mu.Unlock()
				tr.Close()
				_ = s.Close()
			}(s, from, key, tr)
		}
		tr := trackers[key]
		mu.Unlock()
		tr.In(buf[:n])
		_, _ = s.Write(buf[:n])
	}
}
