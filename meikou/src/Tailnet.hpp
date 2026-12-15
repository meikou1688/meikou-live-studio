#pragma once

#include <QObject>
#include <QString>

#include <vector>

class QProcess;
class QTimer;

namespace meikou {

// ---------------------------------------------------------------------------
// 內建 Tailscale：不用另外安裝 Tailscale，導播機自己加入 tailnet
//
// 實際連線由隨程式附上的 meikou-tailnet 元件負責（Tailscale 官方 tsnet，BSD-3-Clause，
// 使用者空間網路、不建虛擬網卡、不需要管理員權限）。只有導播機自己的連線走 tailnet，
// 不影響這台電腦的其他程式。元件把 tailnet 上的 Tally（TCP）與 SRT（UDP）埠
// 轉到本機 127.0.0.1，導播機原本的服務不用改。
//
// 登入方式：
//   1. 瀏覽器登入（預設）：按「登入」開啟 Tailscale 登入網頁；
//   2. 登入金鑰（auth key）：只在這次啟動時交給元件，不會存進設定或記錄檔；
//   3. 自架 Headscale：填伺服器網址，完全不經過 Tailscale 官方。
// 登入一次之後，登入資料存在「應用程式資料/tailnet」，下次開啟會自動連上。
// ---------------------------------------------------------------------------

class Tailnet : public QObject {
	Q_OBJECT

public:
	enum class State { Off, Missing, Starting, NeedsLogin, Running, Error };

	explicit Tailnet(QObject *parent = nullptr);
	~Tailnet() override;

	// 開關（設定會記住）
	void SetEnabled(bool on);
	bool Enabled() const { return enabled_; }

	// 用登入金鑰登入（空字串＝改用瀏覽器登入）
	void LoginWithKey(const QString &authKey);
	// 登出並清掉這台電腦的 tailnet 登入資料
	void Logout();

	// 自架 Headscale 的網址（空白＝Tailscale 官方）；改了會重新連線
	QString ControlUrl() const;
	void SetControlUrl(const QString &url);

	// 要轉送到本機的埠
	void SetPorts(const std::vector<int> &tcp, const std::vector<int> &udp);

	State GetState() const { return state_; }
	QString Ip() const { return state_ == State::Running ? ip_ : QString(); }
	QString DnsName() const { return dns_; }
	QString AuthUrl() const { return authUrl_; }
	QString StatusText() const;

	// 元件執行檔的位置（主程式旁邊）
	static QString HelperPath();
	static QString StateDir();

signals:
	void Changed();

private:
	void Launch(const QString &authKey = QString());
	void Shutdown();
	void OnOutput();
	void OnFinished();
	void SendPorts();
	void Send(const QByteArray &json);
	void SetState(State s);

	QProcess *proc_ = nullptr;
	QTimer *restart_ = nullptr;
	bool enabled_ = false;
	bool stopping_ = false;
	int failures_ = 0;
	State state_ = State::Off;
	QString ip_;
	QString dns_;
	QString authUrl_;
	QString error_;
	QByteArray buf_;
	std::vector<int> tcp_;
	std::vector<int> udp_;
};

} // namespace meikou
