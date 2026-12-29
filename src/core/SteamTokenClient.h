#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QTimer>
#include <QWebSocket>

#include <functional>

struct SteamAccount
{
    QString name;
    quint64 steamId = 0;
    qint64 lastLogin = 0;
};

struct TokenClientStatus
{
    bool hasCredentials = false;
    QString accountName;
    bool connected = false;
    int cachedTokens = 0;
    QString lastError;
};

/// Minimal Steam CM WebSocket client. It reads the local Steam client's
/// remembered refresh token from `local.vdf`, logs on, and requests CDN auth
/// tokens through `ContentServerDirectory.GetCDNAuthToken#1`.
///
/// Tokens are held in memory only and are never written to logs or disk.
class SteamTokenClient : public QObject
{
    Q_OBJECT

public:
    explicit SteamTokenClient(QObject *parent = nullptr);
    ~SteamTokenClient() override;

    TokenClientStatus status() const;
    /// Returns true only when the user explicitly selected an account.
    bool hasCredentials() const { return m_credentials.valid; }

    /// Reads and decrypts local Steam credentials ONLY after user consent.
    QVector<SteamAccount> discoverAccounts();
    /// Activates one account returned by discoverAccounts(); empty name clears consent.
    bool useAccount(const QString &accountName);
    void clearAccount();

    /// Asynchronously returns a URL suffix such as `?t=...&k=...`, or an empty
    /// string when no token can be provided. The callback is always invoked.
    void getToken(quint32 depotId, const QString &host,
                  std::function<void(const QString &token)> callback);

    void close();

signals:
    void statusChanged();

private slots:
    void onConnected();
    void onDisconnected();
    void onBinaryMessage(const QByteArray &message);
    void onSocketError(QAbstractSocket::SocketError error);
    void onHeartbeat();
    void onConnectTimeout();
    void onLogonTimeout();

private:
    struct Credentials
    {
        QString accountName;
        quint64 steamId = 0;
        QString refreshToken;
        qint64 lastLogin = 0;
        bool valid = false;
    };

    struct PendingRequest
    {
        quint64 job = 0;
        quint32 depotId = 0;
        QString host;
        std::function<void(const QString &)> callback;
    };

    struct CachedToken
    {
        QString token;
        qint64 expiresAt = 0;
    };

    bool loadDiscoveredCredentials();
    void ensureConnected();
    void tryNextEndpoint();
    void openCurrentEndpoint();
    void sendPlainProto(quint32 emsg, const QByteArray &header, const QByteArray &body);
    void sendLogon();
    void sendTokenRequest(PendingRequest pending);
    void completePending(const QString &jobKey, const QString &token, qint64 expiresAt, bool failed);
    void failAllPending(const QString &reason);
    void failJob(quint64 job, const QString &reason);
    void handleRawMessage(const QByteArray &data);
    void handleProto(quint32 emsg, const QByteArray &headerBytes, const QByteArray &body);
    void handleMulti(const QByteArray &headerBytes, const QByteArray &body);
    void handleLogonResponse(const QByteArray &headerBytes, const QByteArray &body);
    void handleUnifiedResponse(const QByteArray &headerBytes, const QByteArray &body);
    void setLoggedOn(bool value);
    void setLastError(const QString &error);
    static QString cacheKey(quint32 depotId, const QString &host);

    QWebSocket m_socket;
    QTimer m_heartbeatTimer;
    QTimer m_connectTimeout;
    QTimer m_logonTimeout;

    QStringList m_endpoints;
    int m_endpointIndex = -1;
    bool m_connecting = false;
    bool m_loggedOn = false;
    bool m_closing = false;

    Credentials m_credentials;
    QVector<Credentials> m_discovered;
    bool m_discoveredLoaded = false;

    quint64 m_steamId = 0;
    quint64 m_sessionId = 0;
    quint64 m_nextJob = 100;

    QHash<quint64, PendingRequest> m_pending;
    QHash<QString, CachedToken> m_cache;
    QHash<QString, qint64> m_cooldowns;
    QString m_lastError;
};
