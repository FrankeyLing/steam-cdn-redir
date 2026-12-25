#pragma once

#include <QHash>
#include <QSslConfiguration>
#include <QTcpServer>
#include <QString>
#include <QSet>

#include <functional>

class HttpConnection;
class TargetSelector;

struct HttpRequest
{
    QString method;
    QString host;
    QString path;
    bool keepAlive = true;
};

struct RedirectDecision
{
    bool ok = false;
    QString location;
    QString targetKey;
};

using RedirectCallback = std::function<void(const RedirectDecision &)>;
using TokenRequestFunction = std::function<void(quint32 depotId, const QString &host,
                                                 std::function<void(const QString &token)>)>;

/// Event-driven redirect listener for HTTP (:80) and HTTPS (:443). Request
/// handling is O(header size) and supports HTTP/1.1 keep-alive and pipelining.
class RedirectServer : public QObject
{
    Q_OBJECT

public:
    explicit RedirectServer(TargetSelector *selector, QObject *parent = nullptr);
    ~RedirectServer() override;

    void setTokenRequestFunction(TokenRequestFunction function);

    bool start(quint16 httpPort, quint16 httpsPort, const QSslConfiguration &sslConfig,
               bool enableHttps, quint16 *boundHttpPort, quint16 *boundHttpsPort,
               QString *error);
    void stop();
    bool isRunning() const { return m_running; }
    quint16 httpPort() const { return m_httpPort; }
    quint16 httpsPort() const { return m_httpsPort; }

    quint64 requestCount() const { return m_requestCount; }
    QHash<QString, quint64> byTarget() const { return m_byTarget; }
    void resetStats();

    void resolveRequest(const HttpRequest &request, RedirectCallback callback);

signals:
    void depotObserved(quint32 depotId, const QString &path);
    void requestRouted(const QString &targetKey);

private slots:
    void onHttpConnection();
    void onHttpsConnection();

private:
    static quint32 depotFromPath(const QString &path);
    void resolveWithExclusions(const HttpRequest &request, QSet<QString> excluded, RedirectCallback callback);
    void registerConnection(HttpConnection *connection);
    void unregisterConnection(HttpConnection *connection);

    TargetSelector *m_selector = nullptr;
    TokenRequestFunction m_tokenRequest;
    QTcpServer *m_httpServer = nullptr;
    QTcpServer *m_httpsServer = nullptr;
    bool m_running = false;
    quint16 m_httpPort = 0;
    quint16 m_httpsPort = 0;
    quint64 m_requestCount = 0;
    QHash<QString, quint64> m_byTarget;
    QList<HttpConnection *> m_connections;
    quint32 m_lastDepot = 0;
    QString m_lastProbePath;

    friend class HttpConnection;
};
