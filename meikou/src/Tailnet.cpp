#include "Tailnet.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTimer>

#include <util/base.h>

#include <algorithm>

namespace meikou {

namespace {

QString HostName()
{
	// tailnet 上顯示的名稱：meikou-<電腦名稱>，只留英數與連字號
	QString h = QSysInfo::machineHostName().toLower();
	h.replace(QRegularExpression(QStringLiteral("[^a-z0-9-]+")), QStringLiteral("-"));
	h.remove(QRegularExpression(QStringLiteral("^-+|-+$")));
	if (h.isEmpty())
		h = QStringLiteral("studio");
	return QStringLiteral("meikou-") + h.left(40);
}

} // namespace

Tailnet::Tailnet(QObject *parent) : QObject(parent)
{
	restart_ = new QTimer(this);
	restart_->setSingleShot(true);
	connect(restart_, &QTimer::timeout, this, [this] {
		if (enabled_ && !proc_)
			Launch();
	});
	if (QSettings().value("tailnet/enabled", false).toBool())
		SetEnabled(true);
}

Tailnet::~Tailnet()
{
	Shutdown();
}

QString Tailnet::HelperPath()
{
#ifdef _WIN32
	return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("meikou-tailnet.exe"));
#else
	return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("meikou-tailnet"));
#endif
}

QString Tailnet::StateDir()
{
	return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("tailnet"));
}

QString Tailnet::ControlUrl() const
{
	return QSettings().value("tailnet/controlUrl").toString().trimmed();
}

void Tailnet::SetControlUrl(const QString &url)
{
	const QString u = url.trimmed();
	if (u == ControlUrl())
		return;
	QSettings().setValue("tailnet/controlUrl", u);
	if (enabled_) {
		Shutdown();
		Launch();
	}
}

void Tailnet::SetEnabled(bool on)
{
	QSettings().setValue("tailnet/enabled", on);
	if (on == enabled_)
		return;
	enabled_ = on;
	failures_ = 0;
	if (on) {
		Launch();
	} else {
		Shutdown();
		SetState(State::Off);
	}
}

void Tailnet::LoginWithKey(const QString &authKey)
{
	if (!enabled_) {
		enabled_ = true;
		QSettings().setValue("tailnet/enabled", true);
	}
	Shutdown();
	failures_ = 0;
	Launch(authKey.trimmed());
}

void Tailnet::Logout()
{
	if (proc_)
		Send(R"({"cmd":"logout"})");
	authUrl_.clear();
}

void Tailnet::SetPorts(const std::vector<int> &tcp, const std::vector<int> &udp)
{
	if (tcp == tcp_ && udp == udp_)
		return;
	tcp_ = tcp;
	udp_ = udp;
	SendPorts();
}

void Tailnet::Launch(const QString &authKey)
{
	if (proc_)
		return;
	const QString helper = HelperPath();
	if (!QFileInfo::exists(helper)) {
		error_ = helper;
		SetState(State::Missing);
		return;
	}
	QDir().mkpath(StateDir());

	QStringList args{QStringLiteral("-dir"), StateDir(), QStringLiteral("-hostname"), HostName()};
	if (!ControlUrl().isEmpty())
		args << QStringLiteral("-control-url") << ControlUrl();

	proc_ = new QProcess(this);
	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	env.remove(QStringLiteral("MEIKOU_TS_AUTHKEY"));
	if (!authKey.isEmpty())
		env.insert(QStringLiteral("MEIKOU_TS_AUTHKEY"), authKey); // 只給這次啟動，不存檔、不寫記錄
	proc_->setProcessEnvironment(env);
	proc_->setProcessChannelMode(QProcess::SeparateChannels);
	connect(proc_, &QProcess::readyReadStandardOutput, this, &Tailnet::OnOutput);
	connect(proc_, &QProcess::readyReadStandardError, this, [this] {
		if (!proc_)
			return;
		for (const QByteArray &line : proc_->readAllStandardError().split('\n'))
			if (!line.trimmed().isEmpty())
				blog(LOG_DEBUG, "[tailnet] %s", line.constData());
	});
	connect(proc_, &QProcess::finished, this, &Tailnet::OnFinished);
	connect(proc_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
		if (e == QProcess::FailedToStart)
			OnFinished();
	});

	ip_.clear();
	dns_.clear();
	authUrl_.clear();
	error_.clear();
	buf_.clear();
	stopping_ = false;
	SetState(State::Starting);
	blog(LOG_INFO, "[tailnet] start (%s)", ControlUrl().isEmpty() ? "Tailscale" : "Headscale");
	proc_->start(helper, args);
	SendPorts();
}

void Tailnet::Shutdown()
{
	restart_->stop();
	if (!proc_)
		return;
	stopping_ = true;
	QProcess *p = proc_;
	proc_ = nullptr;
	p->disconnect(this);
	p->write("{\"cmd\":\"quit\"}\n");
	p->closeWriteChannel();
	if (!p->waitForFinished(3000)) {
		p->kill();
		p->waitForFinished(1000);
	}
	p->deleteLater();
	ip_.clear();
}

void Tailnet::Send(const QByteArray &json)
{
	if (proc_ && proc_->state() != QProcess::NotRunning) {
		proc_->write(json);
		proc_->write("\n");
	}
}

void Tailnet::SendPorts()
{
	if (!proc_)
		return;
	QJsonArray tcp, udp;
	for (int p : tcp_)
		tcp.append(p);
	for (int p : udp_)
		udp.append(p);
	Send(QJsonDocument(QJsonObject{{"cmd", "forward"}, {"tcp", tcp}, {"udp", udp}}).toJson(QJsonDocument::Compact));
}

void Tailnet::OnOutput()
{
	if (!proc_)
		return;
	buf_ += proc_->readAllStandardOutput();
	int nl;
	while ((nl = buf_.indexOf('\n')) >= 0) {
		const QByteArray line = buf_.left(nl).trimmed();
		buf_.remove(0, nl + 1);
		const QJsonObject o = QJsonDocument::fromJson(line).object();
		if (o.isEmpty())
			continue;
		const QString st = o.value("state").toString();
		const QString err = o.value("error").toString();
		if (!err.isEmpty()) {
			error_ = err;
			blog(LOG_WARNING, "[tailnet] %s", err.toUtf8().constData());
		}
		if (st == QLatin1String("Running")) {
			ip_ = o.value("ip").toString();
			dns_ = o.value("dns").toString();
			authUrl_.clear();
			error_.clear();
			failures_ = 0;
			blog(LOG_INFO, "[tailnet] connected");
			SetState(State::Running);
		} else if (st == QLatin1String("NeedsLogin")) {
			const QString url = o.value("authURL").toString();
			if (!url.isEmpty())
				authUrl_ = url;
			ip_.clear();
			SetState(State::NeedsLogin);
		} else if (st == QLatin1String("Error")) {
			SetState(State::Error);
		} else if (!st.isEmpty()) {
			ip_.clear();
			SetState(State::Starting);
		}
	}
}

void Tailnet::OnFinished()
{
	if (!proc_ || stopping_)
		return;
	proc_->deleteLater();
	proc_ = nullptr;
	ip_.clear();
	if (!enabled_)
		return;
	// 元件意外結束：等一下再重開（5 秒、10 秒…最多 60 秒）
	failures_++;
	if (error_.isEmpty())
		error_ = QStringLiteral("連線元件結束了，稍後自動重新連線。");
	SetState(State::Error);
	restart_->start(std::min(60, 5 * failures_) * 1000);
}

void Tailnet::SetState(State s)
{
	state_ = s;
	emit Changed();
}

QString Tailnet::StatusText() const
{
	const QString server = ControlUrl().isEmpty() ? QStringLiteral("Tailscale") : QStringLiteral("自架伺服器");
	switch (state_) {
	case State::Off:
		return QStringLiteral("內建 Tailscale：關閉");
	case State::Missing:
		return QStringLiteral("內建 Tailscale：找不到連線元件（%1），請重新安裝 Meikou Live Studio。").arg(error_);
	case State::Starting:
		return QStringLiteral("內建 Tailscale：連線中…");
	case State::NeedsLogin:
		return authUrl_.isEmpty() ? QStringLiteral("內建 Tailscale：需要登入，正在取得登入網址…")
					  : QStringLiteral("內建 Tailscale：請按「登入」，在瀏覽器登入你的 %1 帳號。").arg(server);
	case State::Running:
		return QStringLiteral("內建 Tailscale：已連線（%1%2），手機登入同一個帳號就能從任何網路連回來。")
			.arg(ip_, dns_.isEmpty() ? QString() : QStringLiteral("，") + dns_);
	case State::Error:
		return QStringLiteral("內建 Tailscale：%1").arg(error_.isEmpty() ? QStringLiteral("發生錯誤") : error_);
	}
	return QString();
}

} // namespace meikou
