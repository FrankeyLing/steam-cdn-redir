#include "core/RedirectServer.h"

#include "core/TargetSelector.h"

#include <QHostAddress>
#include <QPointer>
#include <QRegularExpression>
#include <QSslSocket>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

namespace
{
constexpr int kMaxHeaderBytes = 64 * 1024;
constexpr int kMaxRequestsPerRead = 64;
} // namespace

/// One TCP/TLS connection. Widgets/UI never touch this class; it is a compact
/// state machine for HTTP/1.1 requests on redirected CDN connections.
class HttpConnection : public QObject
{
public:
    HttpConnection(QAbstractSocket *socket, RedirectServer *server, QObject *parent)
        : QObject(parent)
        , m_socket(socket)
        , m_server(server)
    {
        m_socket->setParent(this);
        if (auto *tcp = qobject_cast<QTcpSocket *>(m_socket)) {
            tcp->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        }
        server->registerConnection(this);
        connect(m_socket, &QAbstractSocket::disconnected, this, &HttpConnection::onDisconnected);
        connect(m_socket, &QAbstractSocket::readyRead, this, &HttpConnection::onReadyRead);
        connect(m_socket, &QAbstractSocket::errorOccurred, this, &HttpConnection::onSocketError);

        if (auto *ssl = qobject_cast<QSslSocket *>(m_socket)) {
            if (!ssl->isEncrypted()) {
                connect(ssl, &QSslSocket::encrypted, this, &HttpConnection::onEncrypted);
                return;
            }
        }
        m_canRead = true;
        if (m_socket->bytesAvailable() > 0) {
            QTimer::singleShot(0, this, [this]() {
                if (m_canRead && !m_closing) {
                    onReadyRead();
                }
            });
        }
    }

    ~HttpConnection() override
    {
        if (m_server) {
            m_server->unregisterConnection(this);
        }
    }

    void shutdown()
    {
        m_closing = true;
        if (m_socket) {
            m_socket->disconnectFromHost();
        }
        deleteLater();
    }

private:
    struct ParsedRequest
    {
        HttpRequest request;
        int consumed = 0;
    };

    void onEncrypted()
    {
        m_canRead = true;
        if (m_socket->bytesAvailable() > 0) {
            onReadyRead();
        }
    }

    void onReadyRead()
    {
        if (!m_canRead || m_waiting || m_closing) {
            return;
        }
        m_buffer.append(m_socket->readAll());
        if (m_buffer.size() > kMaxHeaderBytes) {
            sendSimple(431, "Request Header Fields Too Large", true);
            return;
        }
        processBuffer();
    }

    void processBuffer()
    {
        int handled = 0;
        while (!m_waiting && !m_closing && handled < kMaxRequestsPerRead) {
            ParsedRequest parsed;
            const int status = tryParse(parsed);
            if (status == 0) {
                return; // need more data
            }
            if (status < 0) {
                sendSimple(400, "Bad Request", true);
                return;
            }
            m_buffer.remove(0, parsed.consumed);
            ++handled;
            if (parsed.request.method != QStringLiteral("GET")
                && parsed.request.method != QStringLiteral("HEAD")) {
                sendSimple(405, "Method Not Allowed", true);
                return;
            }
            m_currentRequest = parsed.request;
            m_waiting = true;
            const QPointer<HttpConnection> self(this);
            m_server->resolveRequest(m_currentRequest, [self](const RedirectDecision &decision) {
                if (!self) {
                    return;
                }
                self->finishDecision(decision);
            });
            return;
        }
    }

    int tryParse(ParsedRequest &parsed) const
    {
        const int headerEnd = m_buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            return m_buffer.size() > kMaxHeaderBytes ? -1 : 0;
        }
        const QByteArray headerBlock = m_buffer.left(headerEnd);
        const QList<QByteArray> lines = headerBlock.split('\n');
        if (lines.isEmpty()) {
            return -1;
        }
        const QList<QByteArray> requestLine = lines.first().trimmed().split(' ');
        if (requestLine.size() != 3) {
            return -1;
        }
        const QString method = QString::fromLatin1(requestLine.at(0));
        const QString target = QString::fromUtf8(requestLine.at(1));
        const QString version = QString::fromLatin1(requestLine.at(2));

        QHash<QString, QString> headers;
        for (int i = 1; i < lines.size(); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            const int colon = line.indexOf(':');
            if (colon <= 0) {
                continue;
            }
            headers.insert(QString::fromLatin1(line.left(colon)).trimmed().toLower(),
                           QString::fromUtf8(line.mid(colon + 1)).trimmed());
        }

        int contentLength = 0;
        bool ok = false;
        const int parsedLength = headers.value(QStringLiteral("content-length")).toInt(&ok);
        if (ok) {
            contentLength = parsedLength;
        }
        const int total = headerEnd + 4 + contentLength;
        if (m_buffer.size() < total) {
            return 0;
        }
        if (contentLength > 1024 * 1024) {
            return -1;
        }

        HttpRequest request;
        request.method = method;
        request.path = target;
        if (request.path.startsWith(QStringLiteral("http://")) || request.path.startsWith(QStringLiteral("https://"))) {
            const QUrl url(request.path);
            request.path = url.path() + (url.hasQuery() ? QStringLiteral("?") + url.query() : QString());
            request.host = url.host();
        } else if (headers.contains(QStringLiteral("host"))) {
            request.host = headers.value(QStringLiteral("host")).section(QLatin1Char(':'), 0, 0).toLower();
        }
        const QString connection = headers.value(QStringLiteral("connection")).toLower();
        if (version == QStringLiteral("HTTP/1.1")) {
            request.keepAlive = connection != QStringLiteral("close");
        } else if (version == QStringLiteral("HTTP/1.0")) {
            request.keepAlive = connection == QStringLiteral("keep-alive");
        } else {
            return -1;
        }
        parsed.request = request;
        parsed.consumed = total;
        return 1;
    }

    void finishDecision(const RedirectDecision &decision)
    {
        if (!m_socket || m_closing) {
            return;
        }
        if (!decision.ok) {
            sendSimple(502, "Bad Gateway", true);
            return;
        }
        QByteArray response;
        response += "HTTP/1.1 302 Found\r\n";
        response += "Location: " + decision.location.toUtf8() + "\r\n";
        response += "Content-Length: 0\r\n";
        response += "Cache-Control: no-store\r\n";
        response += m_currentRequest.keepAlive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
        response += "\r\n";
        m_socket->write(response);
        m_waiting = false;
        if (m_socket->bytesAvailable() > 0) {
            m_buffer.append(m_socket->readAll());
        }
        if (!m_currentRequest.keepAlive) {
            m_closing = true;
            m_socket->disconnectFromHost();
            return;
        }
        if (m_buffer.size() > 0) {
            QTimer::singleShot(0, this, [this]() {
                if (!m_closing) {
                    processBuffer();
                }
            });
        }
    }

    void sendSimple(int status, const QByteArray &reason, bool close)
    {
        if (!m_socket) {
            return;
        }
        QByteArray body = reason;
        QByteArray response;
        response += "HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\n";
        response += "Content-Type: text/plain; charset=utf-8\r\n";
        response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        response += close ? "Connection: close\r\n" : "Connection: keep-alive\r\n";
        response += "\r\n";
        if (m_currentRequest.method != QStringLiteral("HEAD")) {
            response += body;
        }
        m_socket->write(response);
        m_waiting = false;
        if (close) {
            m_closing = true;
            m_socket->disconnectFromHost();
        }
    }

    void onDisconnected()
    {
        m_closing = true;
        deleteLater();
    }

    void onSocketError(QAbstractSocket::SocketError)
    {
        m_closing = true;
        deleteLater();
    }

    QAbstractSocket *m_socket = nullptr;
    RedirectServer *m_server = nullptr;
    QByteArray m_buffer;
    HttpRequest m_currentRequest;
    bool m_canRead = false;
    bool m_waiting = false;
    bool m_closing = false;
};

/// Own TLS acceptor. A socket becomes a pending connection only after the
/// handshake succeeds; a failed or timed-out handshake is destroyed quietly.
class TlsTcpServer : public QTcpServer
{
public:
    using QTcpServer::QTcpServer;

    void setSslConfiguration(const QSslConfiguration &configuration)
    {
        m_sslConfiguration = configuration;
    }

protected:
    void incomingConnection(qintptr descriptor) override
    {
        auto *socket = new QSslSocket(this);
        socket->setSslConfiguration(m_sslConfiguration);
        if (!socket->setSocketDescriptor(descriptor)) {
            delete socket;
            return;
        }
        socket->setPeerVerifyMode(QSslSocket::VerifyNone);
        connect(socket, &QSslSocket::sslErrors, socket, [](const QList<QSslError> &) {});
        connect(socket, &QSslSocket::encrypted, this, [this, socket]() {
            addPendingConnection(socket);
            emit newConnection();
        });
        connect(socket, &QSslSocket::disconnected, socket, [socket]() {
            if (!socket->isEncrypted()) {
                socket->deleteLater();
            }
        });
        QTimer::singleShot(8000, socket, [socket]() {
            if (!socket->isEncrypted()) {
                socket->abort();
                socket->deleteLater();
            }
        });
        socket->startServerEncryption();
    }

private:
    QSslConfiguration m_sslConfiguration;
};

RedirectServer::RedirectServer(TargetSelector *selector, QObject *parent)
    : QObject(parent)
    , m_selector(selector)
{
}

RedirectServer::~RedirectServer()
{
    stop();
}

void RedirectServer::setTokenRequestFunction(TokenRequestFunction function)
{
    m_tokenRequest = std::move(function);
}

quint32 RedirectServer::depotFromPath(const QString &path)
{
    static const QRegularExpression expression(QStringLiteral("^/depot/(\\d+)(?:/|$)"));
    const QRegularExpressionMatch match = expression.match(path);
    if (!match.hasMatch()) {
        return 0;
    }
    bool ok = false;
    const quint32 depot = match.captured(1).toUInt(&ok);
    return ok ? depot : 0;
}

bool RedirectServer::start(quint16 httpPort, quint16 httpsPort, const QSslConfiguration &sslConfig,
                           bool enableHttps, quint16 *boundHttpPort, quint16 *boundHttpsPort,
                           QString *error)
{
    stop();
    m_httpServer = new QTcpServer(this);
    connect(m_httpServer, &QTcpServer::newConnection, this, &RedirectServer::onHttpConnection);
    if (!m_httpServer->listen(QHostAddress::LocalHost, httpPort)) {
        if (error) {
            *error = QStringLiteral("监听 HTTP 端口 %1 失败: %2").arg(httpPort).arg(m_httpServer->errorString());
        }
        stop();
        return false;
    }
    m_httpPort = m_httpServer->serverPort();

    if (enableHttps) {
        auto *tlsServer = new TlsTcpServer(this);
        tlsServer->setSslConfiguration(sslConfig);
        m_httpsServer = tlsServer;
        connect(m_httpsServer, &QTcpServer::newConnection, this, &RedirectServer::onHttpsConnection);
        if (!m_httpsServer->listen(QHostAddress::LocalHost, httpsPort)) {
            if (error) {
                *error = QStringLiteral("监听 HTTPS 端口 %1 失败: %2").arg(httpsPort).arg(m_httpsServer->errorString());
            }
            stop();
            return false;
        }
        m_httpsPort = m_httpsServer->serverPort();
    } else {
        m_httpsPort = 0;
    }
    m_running = true;
    if (boundHttpPort) {
        *boundHttpPort = m_httpPort;
    }
    if (boundHttpsPort) {
        *boundHttpsPort = m_httpsPort;
    }
    return true;
}

void RedirectServer::stop()
{
    m_running = false;
    if (m_httpServer) {
        m_httpServer->close();
        m_httpServer->deleteLater();
        m_httpServer = nullptr;
    }
    if (m_httpsServer) {
        m_httpsServer->close();
        m_httpsServer->deleteLater();
        m_httpsServer = nullptr;
    }
    const auto connections = m_connections;
    for (HttpConnection *connection : connections) {
        connection->shutdown();
    }
    m_connections.clear();
    m_httpPort = 0;
    m_httpsPort = 0;
}

void RedirectServer::onHttpConnection()
{
    while (m_httpServer && m_httpServer->hasPendingConnections()) {
        auto *socket = m_httpServer->nextPendingConnection();
        if (socket) {
            new HttpConnection(socket, this, this);
        }
    }
}

void RedirectServer::onHttpsConnection()
{
    while (m_httpsServer && m_httpsServer->hasPendingConnections()) {
        auto *socket = m_httpsServer->nextPendingConnection();
        if (socket) {
            new HttpConnection(socket, this, this);
        }
    }
}

void RedirectServer::registerConnection(HttpConnection *connection)
{
    m_connections.append(connection);
}

void RedirectServer::unregisterConnection(HttpConnection *connection)
{
    m_connections.removeAll(connection);
}

void RedirectServer::resetStats()
{
    m_requestCount = 0;
    m_byTarget.clear();
}

void RedirectServer::resolveRequest(const HttpRequest &request, RedirectCallback callback)
{
    const quint32 depot = depotFromPath(request.path);
    if (depot != 0 && (depot != m_lastDepot || request.path != m_lastProbePath)) {
        m_lastDepot = depot;
        m_lastProbePath = request.path;
        emit depotObserved(depot, request.path);
    }
    resolveWithExclusions(request, {}, std::move(callback));
}

void RedirectServer::resolveWithExclusions(const HttpRequest &request, QSet<QString> excluded,
                                           RedirectCallback callback)
{
    const CdnTarget *target = m_selector ? m_selector->select(request.host, excluded) : nullptr;
    if (!target) {
        callback({false, {}, {}});
        return;
    }
    const QString targetKey = target->key;
    const QString targetHost = target->host;
    const bool requiresToken = target->requiresToken;
    const quint32 depot = depotFromPath(request.path);
    if (!requiresToken) {
        ++m_requestCount;
        ++m_byTarget[targetKey];
        emit requestRouted(targetKey);
        callback({true, QStringLiteral("http://%1%2").arg(targetHost).arg(request.path), targetKey});
        return;
    }
    if (!m_tokenRequest || depot == 0) {
        excluded.insert(targetKey);
        resolveWithExclusions(request, excluded, std::move(callback));
        return;
    }

    const QPointer<RedirectServer> self(this);
    m_tokenRequest(depot, targetHost, [self, request, targetHost, targetKey, excluded, callback](const QString &token) mutable {
        if (!self) {
            return;
        }
        if (token.isEmpty()) {
            excluded.insert(targetKey);
            self->resolveWithExclusions(request, excluded, std::move(callback));
            return;
        }
        ++self->m_requestCount;
        ++self->m_byTarget[targetKey];
        emit self->requestRouted(targetKey);
        callback({true, QStringLiteral("http://%1%2%3").arg(targetHost).arg(request.path).arg(token), targetKey});
    });
}
