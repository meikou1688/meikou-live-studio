package main

// 端對端測試：用 Tailscale 自己的測試用控制伺服器與 DERP，
// 啟動真正的 meikou-tailnet 執行檔（導播機端）和另一個 tsnet 節點（手機端），
// 確認手機端連 tailnet 位址的 TCP（Tally）與 UDP（SRT）都會轉到導播機的 127.0.0.1。

import (
	"bufio"
	"context"
	"encoding/json"
	"io"
	"net"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"sync/atomic"
	"testing"
	"time"

	"tailscale.com/ipn/store/mem"
	"tailscale.com/net/netns"
	"tailscale.com/tailcfg"
	"tailscale.com/tsnet"
	"tailscale.com/tstest/integration"
	"tailscale.com/tstest/integration/testcontrol"
	"tailscale.com/types/logger"
)

// buildHelper 編出真正的 meikou-tailnet 執行檔
func buildHelper(t *testing.T) string {
	bin := filepath.Join(t.TempDir(), "meikou-tailnet")
	if runtime.GOOS == "windows" {
		bin += ".exe"
	}
	if out, err := exec.Command("go", "build", "-o", bin, ".").CombinedOutput(); err != nil {
		t.Fatalf("build: %v\n%s", err, out)
	}
	return bin
}

func helperCmd(ctx context.Context, bin string, args ...string) *exec.Cmd {
	cmd := exec.CommandContext(ctx, bin, args...)
	cmd.Env = append(os.Environ(), "MEIKOU_TAILNET_TEST=1")
	return cmd
}

func startControl(t *testing.T) string { return startControlAuth(t, false) }

func startControlAuth(t *testing.T, requireAuth bool) string {
	netns.SetEnabled(false)
	derpMap := integration.RunDERPAndSTUN(t, logger.Discard, "127.0.0.1")
	control := &testcontrol.Server{
		DERPMap:        derpMap,
		DNSConfig:      &tailcfg.DNSConfig{Proxied: true},
		MagicDNSDomain: "tail-scale.ts.net",
		Logf:           logger.Discard,
		RequireAuth:    requireAuth,
	}
	control.HTTPTestServer = httptest.NewUnstartedServer(control)
	control.HTTPTestServer.Start()
	t.Cleanup(control.HTTPTestServer.Close)
	return control.HTTPTestServer.URL
}

func TestForwardTCPAndUDP(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
	defer cancel()
	controlURL := startControl(t)

	// 導播機端的本機服務：TCP echo 與 UDP echo
	tl, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer tl.Close()
	go func() {
		for {
			c, err := tl.Accept()
			if err != nil {
				return
			}
			go func() { defer c.Close(); _, _ = io.Copy(c, c) }()
		}
	}()
	ul, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ul.Close()
	// 和 Studio 的 SRT（libsrt）一樣用大的接收緩衝
	bigBuffers(ul.(*net.UDPConn))
	var bigGot atomic.Int64
	go func() {
		b := make([]byte, 2048)
		for {
			n, a, err := ul.ReadFrom(b)
			if err != nil {
				return
			}
			if n == 1332 { // SRT 大小的封包只計數（測試一次送很多）
				bigGot.Add(1)
				continue
			}
			_, _ = ul.WriteTo(b[:n], a)
		}
	}()
	tcpPort := tl.Addr().(*net.TCPAddr).Port
	udpPort := ul.LocalAddr().(*net.UDPAddr).Port

	// 啟動真正的 meikou-tailnet 執行檔
	bin := buildHelper(t)
	cmd := helperCmd(ctx, bin, "-dir", t.TempDir(), "-hostname", "studio", "-control-url", controlURL)
	cmd.Stderr = os.Stderr
	stdin, _ := cmd.StdinPipe()
	stdout, _ := cmd.StdoutPipe()
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	defer func() { stdin.Close(); _ = cmd.Wait() }()

	cmdJSON, _ := json.Marshal(command{Cmd: "forward", TCP: []int{tcpPort}, UDP: []int{udpPort}})
	_, _ = stdin.Write(append(cmdJSON, '\n'))

	var studioIP string
	sc := bufio.NewScanner(stdout)
	for sc.Scan() {
		var e event
		_ = json.Unmarshal(sc.Bytes(), &e)
		t.Logf("studio: %s", sc.Text())
		if e.State == "Running" && e.IP != "" {
			studioIP = e.IP
			break
		}
	}
	if studioIP == "" {
		t.Fatal("元件沒有進入 Running")
	}
	go func() { _, _ = io.Copy(io.Discard, stdout) }()

	// 手機端節點
	phone := &tsnet.Server{Dir: t.TempDir(), ControlURL: controlURL, Hostname: "phone", Store: new(mem.Store), Ephemeral: true, Logf: logger.Discard}
	defer phone.Close()
	if _, err := phone.Up(ctx); err != nil {
		t.Fatal(err)
	}

	// TCP
	var c net.Conn
	for i := 0; i < 50; i++ {
		c, err = phone.Dial(ctx, "tcp", net.JoinHostPort(studioIP, strconv.Itoa(tcpPort)))
		if err == nil {
			break
		}
		time.Sleep(200 * time.Millisecond)
	}
	if err != nil {
		t.Fatalf("TCP dial: %v", err)
	}
	_ = c.SetDeadline(time.Now().Add(20 * time.Second))
	_, _ = c.Write([]byte("tally\n"))
	got := make([]byte, 6)
	if _, err := io.ReadFull(c, got); err != nil || string(got) != "tally\n" {
		t.Fatalf("TCP echo: %q %v", got, err)
	}
	c.Close()
	t.Log("TCP 轉送 OK")

	// UDP（SRT 走這裡）
	u, err := phone.Dial(ctx, "udp", net.JoinHostPort(studioIP, strconv.Itoa(udpPort)))
	if err != nil {
		t.Fatalf("UDP dial: %v", err)
	}
	defer u.Close()
	ok := false
	for i := 0; i < 20 && !ok; i++ {
		_, _ = u.Write([]byte("srt-packet"))
		_ = u.SetReadDeadline(time.Now().Add(time.Second))
		b := make([]byte, 64)
		n, err := u.Read(b)
		ok = err == nil && string(b[:n]) == "srt-packet"
	}
	if !ok {
		t.Fatal("UDP echo 失敗")
	}
	t.Log("UDP 轉送 OK")

	// SRT 送關鍵畫格時一次上百個封包：轉送不能掉（掉了電腦上的畫面會變雪花）。
	// 封包從網路進來時會被網路速度排開，所以每 1 毫秒送 5 個（約 50 Mbps，比 5G 上傳還快、
	// 比手機畫面的 4.5 Mbps 高十倍）。不排開的話，測試的兩個 Tailscale 節點在同一台
	// macOS 測試機用本機迴路互傳，Tailscale 自己的 socket 會先掉封包，量不到我們的轉送。
	pkt := make([]byte, 1332)
	const bursts, per = 10, 300
	for i := 0; i < bursts; i++ {
		for j := 0; j < per; j++ {
			_, _ = u.Write(pkt)
			if j%5 == 4 {
				time.Sleep(time.Millisecond)
			}
		}
		time.Sleep(200 * time.Millisecond)
	}
	deadline := time.Now().Add(5 * time.Second)
	for bigGot.Load() < bursts*per && time.Now().Before(deadline) {
		time.Sleep(100 * time.Millisecond)
	}
	t.Logf("大量 UDP：送出 %d，收到 %d", bursts*per, bigGot.Load())
	if bigGot.Load() < bursts*per*99/100 {
		t.Fatalf("UDP 轉送掉封包：送出 %d，只收到 %d", bursts*per, bigGot.Load())
	}
}

// 沒有登入金鑰時，要拿到瀏覽器登入網址給使用者按
func TestInteractiveLoginURL(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()
	controlURL := startControlAuth(t, true)
	bin := buildHelper(t)
	cmd := helperCmd(ctx, bin, "-dir", t.TempDir(), "-control-url", controlURL)
	stdin, _ := cmd.StdinPipe()
	stdout, _ := cmd.StdoutPipe()
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	defer func() { stdin.Close(); _ = cmd.Wait() }()
	sc := bufio.NewScanner(stdout)
	for sc.Scan() {
		var e event
		_ = json.Unmarshal(sc.Bytes(), &e)
		t.Logf("studio: %s", sc.Text())
		if e.State == "NeedsLogin" && e.AuthURL != "" {
			return
		}
	}
	t.Fatal("沒有拿到登入網址")
}
