#include "core/HealthMonitor.h"

#include "core/SteamTokenClient.h"

#include <QDateTime>
#include <QHostAddress>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

namespace
{
constexpr int kProbeBytes = 128 * 1024;
constexpr int kProbeIntervalMs = 30000;
constexpr int kProbeTimeoutMs = 8000;
constexpr int kMaxRedirects = 3;

/// One asynchronous probe: connect, send a Range GET, follow up to three CDN
/// redirects, then measure bytes / elapsed. Deletes itself when finished.
class ProbeJob : public QObject
{
public:
    using Done = std::function<void(bool ok, double mbps, int status, const QString &error)>;

    ProbeJob(QString host, QString path, QString token, Done done)
        : m_host(std::move(host))
        , m_path(std::move(path))
        , m_token(std::move(token))
        , m_done(std::move(done))
    {
    }

    void start()
    {
        m_elapsed.start();
        open();
    }

    void cancel()
    {
        m_done = {};
        cleanup();
        deleteLater();
    }

private:
    void open()
    {
        cleanup();
        m_status = 0;
        m_headerEnd = -1;
        m_headers.clear();
        m_buffer.clear();
        m_socket = new QTcpSocket(this);
        m_timer = new QTimer(this);
        m_timer->setSingleShot(true);
        m_timer->start(kProbeTimeoutMs);

        const QPointer<ProbeJob> self(this);
        connect(m_socket, &QTcpSocket::connected, this, [self]() {
            if (self) {
                self->sendRequest();
            }
        });
        connect(m_socket, &QTcpSocket::readyRead, this, [self]() {
            if (self) {
                self->onReadyRead();
            }
        });
        connect(m_socket, &QTcpSocket::disconnected, this, [self]() {
            if (self) {
                self->onDisconnected();
            }
        });
        connect(m_timer, &QTimer::timeout, this, [self]() {
            if (self) {
                self->finish(false, 0, QStringLiteral("探测超时"));
            }
        });
        connect(m_socket, &QTcpSocket::errorOccurred, this, [self](QAbstractSocket::SocketError) {
            if (self) {
                self->finish(false, 0, QStringLiteral("连接失败"));
            }
        });
        m_socket->connectToHost(m_host, 80);
    }

    void sendRequest()
    {
        QByteArray request;
        request += "GET " + m_path.toUtf8() + m_token.toUtf8() + " HTTP/1.1\r\n";
        request += "Host: " + m_host.toUtf8() + "\r\n";
        request += "Range: bytes=0-" + QByteArray::number(kProbeBytes - 1) + "\r\n";
        request += "Connection: close\r\n\r\n";
        m_socket->write(request);
    }

    void onReadyRead()
    {
        m_buffer.append(m_socket->readAll());
        if (m_headerEnd < 0) {
            m_headerEnd = m_buffer.indexOf("\r\n\r\n");
            if (m_headerEnd < 0) {
                return;
            }
            parseHeaders();
            if (m_status == 301 || m_status == 302 || m_status == 303 || m_status == 307 || m_status == 308) {
                const QString location = m_headers.value(QStringLiteral("location"));
                if (location.isEmpty() || m_redirectsLeft <= 0) {
                    finish(false, m_status, QStringLiteral("重定向无效"));
                    return;
                }
                const QUrl base(QStringLiteral("http://") + m_host + m_path + m_token);
                const QUrl resolved = base.resolved(QUrl(location));
                if (!resolved.isValid() || resolved.scheme() != QStringLiteral("http")
                    || resolved.host().isEmpty()) {
                    finish(false, m_status, QStringLiteral("重定向目标无效"));
                    return;
                }
                --m_redirectsLeft;
                m_host = resolved.host();
                m_path = resolved.path();
                m_token = resolved.hasQuery() ? QStringLiteral("?") + resolved.query(QUrl::FullyEncoded) : QString();
                open();
                return;
            }
            if (m_status != 200 && m_status != 206) {
                finish(false, m_status, QStringLiteral("HTTP %1").arg(m_status));
            }
        }
        if (m_status == 200 || m_status == 206) {
            const int bodyStart = m_headerEnd + 4;
            const int available = m_buffer.size() - bodyStart;
            int wanted = kProbeBytes;
            bool hasLength = false;
            const int contentLength = m_headers.value(QStringLiteral("content-length")).toInt(&hasLength);
            if (hasLength && contentLength > 0) {
                wanted = qMin(contentLength, kProbeBytes);
            }
            if (available >= wanted) {
                finish(true, m_status, QString());
            }
        }
    }

    void parseHeaders()
    {
        const QList<QByteArray> lines = m_buffer.left(m_headerEnd).split('\n');
        if (lines.isEmpty()) {
            finish(false, 0, QStringLiteral("无效响应"));
            return;
        }
        const QList<QByteArray> status = lines.first().trimmed().split(' ');
        if (status.size() < 2) {
            finish(false, 0, QStringLiteral("无效状态行"));
            return;
        }
        m_status = status.at(1).toInt();
        for (int i = 1; i < lines.size(); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            const int colon = line.indexOf(':');
            if (colon > 0) {
                m_headers.insert(QString::fromLatin1(line.left(colon)).trimmed().toLower(),
                                 QString::fromUtf8(line.mid(colon + 1)).trimmed());
            }
        }
    }

    void onDisconnected()
    {
        if (m_status == 200 || m_status == 206) {
            const int available = m_buffer.size() - (m_headerEnd + 4);
            if (available > 0) {
                finish(true, m_status, QString());
                return;
            }
        }
        finish(false, m_status, QStringLiteral("连接提前关闭"));
    }

    void finish(bool ok, int status, const QString &error)
    {
        if (m_doneCalled) {
            return;
        }
        m_doneCalled = true;
        const qint64 elapsed = qMax<qint64>(1, m_elapsed.elapsed());
        double mbps = 0.0;
        if (ok) {
            const int bytes = m_buffer.size() - (m_headerEnd + 4);
            mbps = double(bytes) * 8.0 / (double(elapsed) / 1000.0) / 1000000.0;
        }
        auto done = std::move(m_done);
        cleanup();
        if (done) {
            done(ok, mbps, status, error);
        }
        deleteLater();
    }

    void cleanup()
    {
        if (m_timer) {
            m_timer->stop();
        }
        if (m_socket) {
            m_socket->disconnect(this);
            m_socket->abort();
            m_socket->deleteLater();
            m_socket = nullptr;
        }
    }

    QString m_host;
    QString m_path;
    QString m_token;
    Done m_done;
    QTcpSocket *m_socket = nullptr;
    QTimer *m_timer = nullptr;
    QElapsedTimer m_elapsed;
    QByteArray m_buffer;
    QHash<QString, QString> m_headers;
    int m_headerEnd = -1;
    int m_status = 0;
    int m_redirectsLeft = kMaxRedirects;
    bool m_doneCalled = false;
};
} // namespace

HealthMonitor::HealthMonitor(TargetSelector *selector, SteamTokenClient *tokenClient, QObject *parent)
    : QObject(parent)
    , m_selector(selector)
    , m_tokenClient(tokenClient)
{
    m_timer.setInterval(kProbeIntervalMs);
    m_timer.setSingleShot(false);
    connect(&m_timer, &QTimer::timeout, this, &HealthMonitor::onTimer);
}

void HealthMonitor::setEnabledTargets(const QVector<CdnTarget> &targets)
{
    m_targets = targets;
}

void HealthMonitor::observeRequest(quint32 depotId, const QString &path)
{
    m_depotId = depotId;
    m_path = path;
    m_hasObservation = true;
    if (!m_timer.isActive()) {
        m_timer.start();
        probeNow();
    }
}

void HealthMonitor::clear()
{
    m_timer.stop();
    m_targets.clear();
    m_hasObservation = false;
    m_probing = false;
}

void HealthMonitor::onTimer()
{
    probeNow();
}

void HealthMonitor::probeNow()
{
    if (!m_hasObservation || m_probing || m_targets.isEmpty()) {
        return;
    }
    m_probing = true;
    for (const CdnTarget &target : m_targets) {
        probeTarget(target);
    }
    QTimer::singleShot(250, this, [this]() {
        m_probing = false;
    });
}

void HealthMonitor::probeTarget(const CdnTarget &target)
{
    const QPointer<HealthMonitor> self(this);
    const auto launch = [self](const CdnTarget &copy, const QString &host, const QString &path,
                               const QString &token) {
        if (!self) {
            return;
        }
        auto *job = new ProbeJob(host, path, token,
                                 [self, copy](bool ok, double mbps, int status, const QString &error) {
                                     if (self) {
                                         self->report(copy, ok, mbps, status, error);
                                     }
                                 });
        job->start();
    };

    if (!target.requiresToken) {
        launch(target, target.host, m_path, QString());
        return;
    }
    if (!m_tokenClient) {
        report(target, false, 0.0, 0, QStringLiteral("token 不可用"));
        return;
    }
    const CdnTarget targetCopy = target;
    const QString path = m_path;
    m_tokenClient->getToken(m_depotId, target.host, [self, targetCopy, path, launch](const QString &token) {
        if (!self) {
            return;
        }
        if (token.isEmpty()) {
            self->report(targetCopy, false, 0.0, 0, QStringLiteral("token 不可用"));
            return;
        }
        launch(targetCopy, targetCopy.host, path, token);
    });
}

void HealthMonitor::report(const CdnTarget &target, bool ok, double mbps, int status, const QString &error)
{
    TargetHealth health;
    health.ok = ok;
    health.mbps = mbps;
    health.status = status;
    health.error = error;
    health.timestamp = QDateTime::currentSecsSinceEpoch();
    if (m_selector) {
        m_selector->setHealth(target.key, health);
    }
    emit healthChanged(target.key, health);
}
