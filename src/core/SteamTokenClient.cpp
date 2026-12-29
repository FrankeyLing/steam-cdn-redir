#include "core/SteamTokenClient.h"

#include "core/AppPaths.h"
#include "core/Logger.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QtZlib/zlib.h>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#endif

namespace
{
constexpr quint32 kEmsgMulti = 1;
constexpr quint32 kEmsgServiceMethod = 146;
constexpr quint32 kEmsgServiceMethodResponse = 147;
constexpr quint32 kEmsgServiceMethodCallFromClient = 151;
constexpr quint32 kEmsgClientLogon = 5514;
constexpr quint32 kEmsgClientLogonResponse = 751;
constexpr quint32 kEmsgClientHeartbeat = 703;
constexpr quint32 kAppId = 553850;
const char *kMethodGetCdnAuthToken = "ContentServerDirectory.GetCDNAuthToken#1";

void appendU32(QByteArray &out, quint32 value)
{
    out.append(static_cast<char>(value & 0xFF));
    out.append(static_cast<char>((value >> 8) & 0xFF));
    out.append(static_cast<char>((value >> 16) & 0xFF));
    out.append(static_cast<char>((value >> 24) & 0xFF));
}

void appendU64(QByteArray &out, quint64 value)
{
    for (int i = 0; i < 8; ++i) {
        out.append(static_cast<char>((value >> (i * 8)) & 0xFF));
    }
}

quint32 readU32(const QByteArray &data, int offset)
{
    if (offset + 4 > data.size()) {
        return 0;
    }
    const auto *p = reinterpret_cast<const uchar *>(data.constData() + offset);
    return quint32(p[0]) | (quint32(p[1]) << 8) | (quint32(p[2]) << 16) | (quint32(p[3]) << 24);
}

void appendVarint(QByteArray &out, quint64 value)
{
    while (true) {
        char byte = static_cast<char>(value & 0x7F);
        value >>= 7;
        if (value) {
            out.append(static_cast<char>(static_cast<quint8>(byte) | 0x80));
        } else {
            out.append(byte);
            return;
        }
    }
}

void appendFieldVarint(QByteArray &out, int field, quint64 value)
{
    appendVarint(out, (quint64(field) << 3) | 0);
    appendVarint(out, value);
}

void appendFieldFixed64(QByteArray &out, int field, quint64 value)
{
    appendVarint(out, (quint64(field) << 3) | 1);
    appendU64(out, value);
}

void appendFieldBytes(QByteArray &out, int field, const QByteArray &value)
{
    appendVarint(out, (quint64(field) << 3) | 2);
    appendVarint(out, quint64(value.size()));
    out.append(value);
}

bool readVarint(const QByteArray &data, int &pos, quint64 &value)
{
    value = 0;
    int shift = 0;
    while (pos < data.size() && shift < 70) {
        const quint8 byte = static_cast<quint8>(data.at(pos++));
        value |= quint64(byte & 0x7F) << shift;
        if (!(byte & 0x80)) {
            return true;
        }
        shift += 7;
    }
    return false;
}

struct ProtoField
{
    bool isVarint = false;
    bool isFixed64 = false;
    quint64 varint = 0;
    quint64 fixed64 = 0;
    QByteArray bytes;
};

bool parseFields(const QByteArray &data, QHash<int, QVector<ProtoField>> &out)
{
    int pos = 0;
    while (pos < data.size()) {
        quint64 tag = 0;
        if (!readVarint(data, pos, tag)) {
            return false;
        }
        const int field = int(tag >> 3);
        const int wire = int(tag & 7);
        ProtoField value;
        if (wire == 0) {
            if (!readVarint(data, pos, value.varint)) {
                return false;
            }
            value.isVarint = true;
        } else if (wire == 1) {
            if (pos + 8 > data.size()) {
                return false;
            }
            quint64 fixed = 0;
            for (int i = 0; i < 8; ++i) {
                fixed |= quint64(static_cast<quint8>(data.at(pos + i))) << (i * 8);
            }
            pos += 8;
            value.fixed64 = fixed;
            value.isFixed64 = true;
        } else if (wire == 2) {
            quint64 length = 0;
            if (!readVarint(data, pos, length) || length > quint64(data.size() - pos)) {
                return false;
            }
            value.bytes = data.mid(pos, int(length));
            pos += int(length);
        } else if (wire == 5) {
            if (pos + 4 > data.size()) {
                return false;
            }
            pos += 4;
        } else {
            return false;
        }
        out[field].append(value);
    }
    return true;
}

quint64 firstVarint(const QHash<int, QVector<ProtoField>> &fields, int number, quint64 fallback = 0)
{
    const auto it = fields.constFind(number);
    if (it == fields.constEnd()) {
        return fallback;
    }
    for (const ProtoField &field : *it) {
        if (field.isVarint) {
            return field.varint;
        }
    }
    return fallback;
}

quint64 firstFixed64(const QHash<int, QVector<ProtoField>> &fields, int number, quint64 fallback = 0)
{
    const auto it = fields.constFind(number);
    if (it == fields.constEnd()) {
        return fallback;
    }
    for (const ProtoField &field : *it) {
        if (field.isFixed64) {
            return field.fixed64;
        }
    }
    return fallback;
}

QByteArray firstBytes(const QHash<int, QVector<ProtoField>> &fields, int number)
{
    const auto it = fields.constFind(number);
    if (it == fields.constEnd()) {
        return {};
    }
    for (const ProtoField &field : *it) {
        if (!field.isVarint && !field.isFixed64) {
            return field.bytes;
        }
    }
    return {};
}

QByteArray base64UrlDecode(const QByteArray &input)
{
    QByteArray value = input;
    value.replace('-', '+');
    value.replace('_', '/');
    while (value.size() % 4 != 0) {
        value.append('=');
    }
    return QByteArray::fromBase64(value);
}

struct JwtClaims
{
    bool valid = false;
    QString issuer;
    QString subject;
    QStringList audience;
    qint64 expiresAt = 0;
};

JwtClaims parseJwt(const QString &token)
{
    const QStringList parts = token.split(QLatin1Char('.'));
    if (parts.size() != 3) {
        return {};
    }
    const QJsonDocument document = QJsonDocument::fromJson(base64UrlDecode(parts.at(1).toLatin1()));
    if (!document.isObject()) {
        return {};
    }
    const QJsonObject object = document.object();
    JwtClaims claims;
    claims.issuer = object.value(QStringLiteral("iss")).toString();
    claims.subject = object.value(QStringLiteral("sub")).toString();
    claims.expiresAt = qint64(object.value(QStringLiteral("exp")).toDouble());
    const QJsonValue audience = object.value(QStringLiteral("aud"));
    if (audience.isArray()) {
        for (const QJsonValue &entry : audience.toArray()) {
            claims.audience.append(entry.toString());
        }
    } else if (audience.isString()) {
        claims.audience.append(audience.toString());
    }
    claims.valid = !claims.subject.isEmpty() && !claims.issuer.isEmpty();
    return claims;
}

quint32 crc32Of(const QByteArray &data)
{
    quint32 crc = 0xFFFFFFFFu;
    for (const char byte : data) {
        crc ^= static_cast<quint8>(byte);
        for (int i = 0; i < 8; ++i) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

#ifdef Q_OS_WIN
QByteArray dpapiDecrypt(const QByteArray &blob, const QByteArray &entropy)
{
    DATA_BLOB input = {};
    input.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(blob.constData()));
    input.cbData = static_cast<DWORD>(blob.size());
    DATA_BLOB entropyBlob = {};
    entropyBlob.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(entropy.constData()));
    entropyBlob.cbData = static_cast<DWORD>(entropy.size());
    DATA_BLOB output = {};
    if (!CryptUnprotectData(&input, nullptr, &entropyBlob, nullptr, nullptr, 0, &output)) {
        return {};
    }
    QByteArray result(reinterpret_cast<const char *>(output.pbData), int(output.cbData));
    LocalFree(output.pbData);
    return result;
}
#endif

QByteArray gunzip(const QByteArray &input)
{
    z_stream stream = {};
    if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
        return {};
    }
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    stream.avail_in = static_cast<uInt>(input.size());
    QByteArray output;
    char buffer[16384];
    while (true) {
        stream.next_out = reinterpret_cast<Bytef *>(buffer);
        stream.avail_out = sizeof(buffer);
        const int result = inflate(&stream, Z_NO_FLUSH);
        const int produced = int(sizeof(buffer) - stream.avail_out);
        if (produced > 0) {
            output.append(buffer, produced);
        }
        if (result == Z_STREAM_END) {
            break;
        }
        if (result != Z_OK) {
            inflateEnd(&stream);
            return {};
        }
    }
    inflateEnd(&stream);
    return output;
}

QByteArray buildHeader(quint64 steamId, quint64 sessionId, bool hasJob, quint64 job,
                       const QString &targetJobName = QString())
{
    QByteArray header;
    if (steamId != 0) {
        appendFieldFixed64(header, 1, steamId);
    }
    if (sessionId != 0) {
        appendFieldVarint(header, 2, sessionId);
    }
    if (hasJob) {
        appendFieldFixed64(header, 10, job);
    }
    if (!targetJobName.isEmpty()) {
        appendFieldBytes(header, 12, targetJobName.toUtf8());
    }
    return header;
}

QByteArray buildFrame(quint32 emsg, const QByteArray &header, const QByteArray &body)
{
    QByteArray frame;
    appendU32(frame, emsg | 0x80000000u);
    appendU32(frame, quint32(header.size()));
    frame.append(header);
    frame.append(body);
    return frame;
}

QString cacheKey(quint32 depotId, const QString &host)
{
    return QStringLiteral("%1|%2").arg(depotId).arg(host.toLower());
}
} // namespace

SteamTokenClient::SteamTokenClient(QObject *parent)
    : QObject(parent)
{
    m_endpoints = {
        QStringLiteral("wss://cmp1-fra1.steamserver.net:443/cmsocket/"),
        QStringLiteral("wss://cmp2-fra1.steamserver.net:27019/cmsocket/"),
        QStringLiteral("wss://cmp2-fra2.steamserver.net:27018/cmsocket/"),
        QStringLiteral("wss://cmp1-fra2.steamserver.net:27024/cmsocket/"),
        QStringLiteral("wss://cmp1-tyo3.steamserver.net:27018/cmsocket/"),
    };
    m_socket.setMaxAllowedIncomingMessageSize(2 * 1024 * 1024);

    m_heartbeatTimer.setSingleShot(false);
    m_connectTimeout.setSingleShot(true);
    m_logonTimeout.setSingleShot(true);
    connect(&m_heartbeatTimer, &QTimer::timeout, this, &SteamTokenClient::onHeartbeat);
    connect(&m_connectTimeout, &QTimer::timeout, this, &SteamTokenClient::onConnectTimeout);
    connect(&m_logonTimeout, &QTimer::timeout, this, &SteamTokenClient::onLogonTimeout);

    connect(&m_socket, &QWebSocket::connected, this, &SteamTokenClient::onConnected);
    connect(&m_socket, &QWebSocket::disconnected, this, &SteamTokenClient::onDisconnected);
    connect(&m_socket, &QWebSocket::binaryMessageReceived, this, &SteamTokenClient::onBinaryMessage);
    connect(&m_socket, &QWebSocket::errorOccurred, this, &SteamTokenClient::onSocketError);
}

SteamTokenClient::~SteamTokenClient()
{
    close();
}

TokenClientStatus SteamTokenClient::status() const
{
    TokenClientStatus status;
    status.hasCredentials = m_credentials.valid;
    status.accountName = m_credentials.accountName;
    status.connected = m_loggedOn;
    status.cachedTokens = m_cache.size();
    status.lastError = m_lastError;
    return status;
}

QVector<SteamAccount> SteamTokenClient::discoverAccounts()
{
    loadDiscoveredCredentials();
    QVector<SteamAccount> result;
    for (const Credentials &entry : m_discovered) {
        result.append({entry.accountName, entry.steamId, entry.lastLogin});
    }
    return result;
}

bool SteamTokenClient::useAccount(const QString &accountName)
{
    if (accountName.isEmpty()) {
        clearAccount();
        return true;
    }
    loadDiscoveredCredentials();
    for (const Credentials &entry : m_discovered) {
        if (entry.accountName != accountName) {
            continue;
        }
        if (m_credentials.valid && m_credentials.accountName != entry.accountName) {
            close();
            m_cache.clear();
            m_cooldowns.clear();
        }
        m_credentials = entry;
        m_steamId = entry.steamId;
        Logger::instance().info(QStringLiteral("已选择 Steam 凭据（账号 %1）").arg(entry.accountName));
        emit statusChanged();
        return true;
    }
    return false;
}

void SteamTokenClient::clearAccount()
{
    const bool wasActive = m_credentials.valid;
    close();
    m_credentials = Credentials{};
    m_cache.clear();
    m_cooldowns.clear();
    if (wasActive) {
        Logger::instance().info(QStringLiteral("已取消 Steam 凭据授权（仅使用免 token CDN 目标）"));
        emit statusChanged();
    }
}

bool SteamTokenClient::loadDiscoveredCredentials()
{
    if (m_discoveredLoaded) {
        return !m_discovered.isEmpty();
    }
    m_discoveredLoaded = true;

    const QString loginPath = AppPaths::steamLoginUsersPath();
    const QString localPath = AppPaths::steamLocalVdfPath();
    QFile loginFile(loginPath);
    QFile localFile(localPath);
    if (!loginFile.open(QIODevice::ReadOnly) || !localFile.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QString loginText = QString::fromUtf8(loginFile.readAll());
    const QString localText = QString::fromUtf8(localFile.readAll());

    struct Account
    {
        quint64 steamId = 0;
        QString name;
        qint64 timestamp = 0;
    };
    QVector<Account> accounts;
    const QRegularExpression accountRe(QStringLiteral("\"(\\d{17})\"\\s*\\{([^{}]*)\\}"),
                                       QRegularExpression::DotMatchesEverythingOption);
    auto matches = accountRe.globalMatch(loginText);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        const QString block = match.captured(2);
        const QRegularExpression nameRe(QStringLiteral("\"AccountName\"\\s+\"([^\"]+)\""));
        const QRegularExpression timeRe(QStringLiteral("\"timestamp\"\\s+\"(\\d+)\""));
        const QRegularExpressionMatch nameMatch = nameRe.match(block);
        if (!nameMatch.hasMatch()) {
            continue;
        }
        Account account;
        account.steamId = match.captured(1).toULongLong();
        account.name = nameMatch.captured(1);
        const QRegularExpressionMatch timeMatch = timeRe.match(block);
        account.timestamp = timeMatch.hasMatch() ? timeMatch.captured(1).toLongLong() : 0;
        accounts.append(account);
    }
    std::sort(accounts.begin(), accounts.end(), [](const Account &a, const Account &b) {
        return a.timestamp > b.timestamp;
    });

    const QRegularExpression cacheRe(QStringLiteral("\"ConnectCache\"\\s*\\{([^{}]*)\\}"),
                                     QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch cacheMatch = cacheRe.match(localText);
    if (!cacheMatch.hasMatch()) {
        return false;
    }
    const QRegularExpression entryRe(QStringLiteral("\"([0-9a-fA-F]+)\"\\s+\"([0-9a-fA-F]{50,})\""));
    QHash<QString, QString> entries;
    auto entryMatches = entryRe.globalMatch(cacheMatch.captured(1));
    while (entryMatches.hasNext()) {
        const QRegularExpressionMatch entry = entryMatches.next();
        entries.insert(entry.captured(1).toLower(), entry.captured(2));
    }

    for (const Account &account : accounts) {
        const quint32 crc = crc32Of(account.name.toUtf8());
        const QStringList candidates = {
            QString::number(crc, 16) + QStringLiteral("1"),
            QStringLiteral("%1").arg(crc, 8, 16, QLatin1Char('0')) + QStringLiteral("1"),
        };
        QString key;
        for (const QString &candidate : candidates) {
            if (entries.contains(candidate.toLower())) {
                key = candidate.toLower();
                break;
            }
        }
        if (key.isEmpty()) {
            continue;
        }
#ifdef Q_OS_WIN
        const QByteArray encrypted = QByteArray::fromHex(entries.value(key).toLatin1());
        const QByteArray plain = dpapiDecrypt(encrypted, account.name.toUtf8());
        if (plain.isEmpty()) {
            continue;
        }
        const QString refreshToken = QString::fromUtf8(plain);
#else
        continue;
#endif
        const JwtClaims claims = parseJwt(refreshToken);
        if (!claims.valid || claims.issuer != QStringLiteral("steam")) {
            continue;
        }
        if (!claims.audience.contains(QStringLiteral("client"))) {
            continue;
        }
        if (claims.subject != QString::number(account.steamId)) {
            continue;
        }
        if (claims.expiresAt <= QDateTime::currentSecsSinceEpoch()) {
            continue;
        }
        Credentials entry;
        entry.accountName = account.name;
        entry.steamId = account.steamId;
        entry.refreshToken = refreshToken;
        entry.lastLogin = account.timestamp;
        entry.valid = true;
        m_discovered.append(entry);
    }
    Logger::instance().info(QStringLiteral("经用户授权，已列出 %1 个可用的本机 Steam 凭据").arg(m_discovered.size()));
    return !m_discovered.isEmpty();
}

void SteamTokenClient::getToken(quint32 depotId, const QString &host,
                                std::function<void(const QString &)> callback)
{
    if (!m_credentials.valid) {
        QTimer::singleShot(0, this, [callback = std::move(callback)]() {
            if (callback) {
                callback(QString());
            }
        });
        return;
    }

    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString key = cacheKey(depotId, host);
    const auto cached = m_cache.constFind(key);
    if (cached != m_cache.constEnd() && cached->expiresAt - 60 > now) {
        const QString token = cached->token;
        QTimer::singleShot(0, this, [callback = std::move(callback), token]() {
            if (callback) {
                callback(token);
            }
        });
        return;
    }
    if (m_cooldowns.value(host, 0) > now) {
        QTimer::singleShot(0, this, [callback = std::move(callback)]() {
            if (callback) {
                callback(QString());
            }
        });
        return;
    }

    PendingRequest pending;
    pending.job = m_nextJob++;
    pending.depotId = depotId;
    pending.host = host;
    pending.callback = std::move(callback);
    m_pending.insert(pending.job, pending);
    if (m_loggedOn) {
        sendTokenRequest(pending);
    } else {
        ensureConnected();
    }
}

void SteamTokenClient::ensureConnected()
{
    if (m_loggedOn || m_connecting) {
        return;
    }
    m_closing = false;
    if (!m_credentials.valid) {
        failAllPending(QStringLiteral("没有可用的 Steam 登录凭据"));
        return;
    }
    m_connecting = true;
    if (m_endpointIndex < 0 || m_endpointIndex >= m_endpoints.size()) {
        m_endpointIndex = 0;
    }
    openCurrentEndpoint();
}

void SteamTokenClient::openCurrentEndpoint()
{
    if (m_endpointIndex < 0 || m_endpointIndex >= m_endpoints.size()) {
        m_connecting = false;
        failAllPending(QStringLiteral("无法连接 Steam CM"));
        return;
    }
    m_connectTimeout.start(12000);
    m_socket.open(QUrl(m_endpoints.at(m_endpointIndex)));
}

void SteamTokenClient::tryNextEndpoint()
{
    m_socket.abort();
    ++m_endpointIndex;
    if (m_endpointIndex >= m_endpoints.size()) {
        m_connecting = false;
        m_endpointIndex = -1;
        failAllPending(QStringLiteral("连接 Steam CM 失败"));
        setLastError(QStringLiteral("连接 Steam CM 失败"));
        Logger::instance().warning(QStringLiteral("无法连接 Steam CM，稍后会重试"));
        return;
    }
    openCurrentEndpoint();
}

void SteamTokenClient::onConnected()
{
    m_connecting = false;
    m_connectTimeout.stop();
    m_logonTimeout.start(15000);
    sendLogon();
}

void SteamTokenClient::onDisconnected()
{
    m_heartbeatTimer.stop();
    m_connectTimeout.stop();
    m_logonTimeout.stop();
    const bool wasLoggedOn = m_loggedOn;
    m_heartbeatTimer.stop();
    m_connectTimeout.stop();
    m_logonTimeout.stop();
    setLoggedOn(false);
    if (wasLoggedOn) {
        failAllPending(QStringLiteral("Steam CM 连接已断开"));
        if (!m_closing) {
            Logger::instance().warning(QStringLiteral("Steam CM 连接已断开"));
        }
    }
}

void SteamTokenClient::onSocketError(QAbstractSocket::SocketError)
{
    if (m_closing) {
        return;
    }
    if (!m_loggedOn) {
        if (m_connecting) {
            tryNextEndpoint();
        }
        return;
    }
    setLastError(m_socket.errorString());
    failAllPending(QStringLiteral("Steam CM 连接错误: %1").arg(m_socket.errorString()));
    Logger::instance().warning(QStringLiteral("Steam CM 连接错误: %1").arg(m_socket.errorString()));
}

void SteamTokenClient::onConnectTimeout()
{
    if (!m_loggedOn && m_connecting) {
        tryNextEndpoint();
    }
}

void SteamTokenClient::onLogonTimeout()
{
    if (m_loggedOn) {
        return;
    }
    setLastError(QStringLiteral("Steam 登录超时"));
    m_socket.abort();
    m_connecting = false;
    failAllPending(QStringLiteral("Steam 登录超时"));
    Logger::instance().warning(QStringLiteral("使用本机 Steam 凭据登录 CM 超时"));
}

void SteamTokenClient::onHeartbeat()
{
    if (!m_loggedOn) {
        return;
    }
    const QByteArray header = buildHeader(m_steamId, m_sessionId, false, 0);
    sendPlainProto(kEmsgClientHeartbeat, header, {});
}

void SteamTokenClient::sendLogon()
{
    QByteArray body;
    appendFieldVarint(body, 1, 65580);             // protocol_version
    appendFieldVarint(body, 5, 1561159470);        // client_package_version
    appendFieldBytes(body, 6, QByteArrayLiteral("english"));
    appendFieldVarint(body, 7, 16);                // Windows 10
    appendFieldVarint(body, 8, 1);                 // should_remember_password
    appendFieldVarint(body, 33, 2);                // chat_mode
    appendFieldBytes(body, 96, QByteArrayLiteral("steam-cdn-redirector"));
    appendFieldBytes(body, 97, QByteArrayLiteral("steam-cdn-redirector"));
    appendFieldVarint(body, 102, 1);               // supports_rate_limit_response
    appendFieldBytes(body, 108, m_credentials.refreshToken.toUtf8());
    const QByteArray header = buildHeader(m_credentials.steamId, 0, false, 0);
    sendPlainProto(kEmsgClientLogon, header, body);
}

void SteamTokenClient::sendTokenRequest(PendingRequest pending)
{
    if (!m_loggedOn) {
        return;
    }
    QByteArray body;
    appendFieldVarint(body, 1, pending.depotId);
    appendFieldBytes(body, 2, pending.host.toUtf8());
    appendFieldVarint(body, 3, kAppId);
    const QByteArray header = buildHeader(m_steamId, m_sessionId, true, pending.job,
                                          QString::fromLatin1(kMethodGetCdnAuthToken));
    sendPlainProto(kEmsgServiceMethodCallFromClient, header, body);

    const quint64 job = pending.job;
    QTimer::singleShot(10000, this, [this, job]() {
        const auto it = m_pending.constFind(job);
        if (it != m_pending.constEnd()) {
            const QString host = it->host;
            m_cooldowns.insert(host, QDateTime::currentSecsSinceEpoch() + 30);
            failJob(job, QStringLiteral("token 请求超时"));
        }
    });
}

void SteamTokenClient::sendPlainProto(quint32 emsg, const QByteArray &header, const QByteArray &body)
{
    if (m_socket.state() != QAbstractSocket::ConnectedState) {
        return;
    }
    m_socket.sendBinaryMessage(buildFrame(emsg, header, body));
}

void SteamTokenClient::onBinaryMessage(const QByteArray &message)
{
    handleRawMessage(message);
}

void SteamTokenClient::handleRawMessage(const QByteArray &data)
{
    if (data.size() < 8) {
        return;
    }
    const quint32 rawEmsg = readU32(data, 0);
    const quint32 emsg = rawEmsg & 0x7FFFFFFFu;
    const quint32 headerLength = readU32(data, 4);
    if (8 + qint64(headerLength) > data.size()) {
        return;
    }
    const QByteArray header = data.mid(8, int(headerLength));
    const QByteArray body = data.mid(8 + int(headerLength));
    handleProto(emsg, header, body);
}

void SteamTokenClient::handleProto(quint32 emsg, const QByteArray &headerBytes, const QByteArray &body)
{
    switch (emsg) {
    case kEmsgMulti:
        handleMulti(headerBytes, body);
        break;
    case kEmsgClientLogonResponse:
        handleLogonResponse(headerBytes, body);
        break;
    case kEmsgServiceMethodResponse:
        handleUnifiedResponse(headerBytes, body);
        break;
    default:
        break;
    }
}

void SteamTokenClient::handleMulti(const QByteArray &, const QByteArray &body)
{
    QHash<int, QVector<ProtoField>> fields;
    if (!parseFields(body, fields)) {
        return;
    }
    const quint64 sizeUnzipped = firstVarint(fields, 1, 0);
    QByteArray payload = firstBytes(fields, 2);
    if (sizeUnzipped > 0) {
        payload = gunzip(payload);
    }
    int pos = 0;
    while (pos + 4 <= payload.size()) {
        const quint32 size = readU32(payload, pos);
        pos += 4;
        if (qint64(pos) + size > payload.size()) {
            break;
        }
        handleRawMessage(payload.mid(pos, int(size)));
        pos += int(size);
    }
}

void SteamTokenClient::handleLogonResponse(const QByteArray &headerBytes, const QByteArray &body)
{
    QHash<int, QVector<ProtoField>> header;
    QHash<int, QVector<ProtoField>> fields;
    if (!parseFields(headerBytes, header) || !parseFields(body, fields)) {
        return;
    }
    const quint64 steamId = firstFixed64(header, 1, 0);
    const quint64 sessionId = firstVarint(header, 2, 0);
    const quint64 result = firstVarint(fields, 1, 0);
    const quint64 heartbeat = firstVarint(fields, 3, 10);
    if (steamId != 0) {
        m_steamId = steamId;
    }
    m_sessionId = sessionId;
    m_logonTimeout.stop();
    if (result != 1) {
        setLastError(QStringLiteral("Steam 登录被拒绝 (EResult %1)").arg(result));
        Logger::instance().warning(QStringLiteral("Steam 登录被拒绝 (EResult %1)").arg(result));
        m_socket.abort();
        m_connecting = false;
        failAllPending(QStringLiteral("Steam 登录被拒绝"));
        return;
    }

    setLoggedOn(true);
    m_heartbeatTimer.start(int(qMax<quint64>(5, heartbeat)) * 1000);
    Logger::instance().info(QStringLiteral("已使用本机 Steam 登录凭据连接 CM"));
    emit statusChanged();

    const auto pending = m_pending;
    for (const PendingRequest &request : pending) {
        sendTokenRequest(request);
    }
}

void SteamTokenClient::handleUnifiedResponse(const QByteArray &headerBytes, const QByteArray &body)
{
    QHash<int, QVector<ProtoField>> header;
    QHash<int, QVector<ProtoField>> fields;
    if (!parseFields(headerBytes, header) || !parseFields(body, fields)) {
        return;
    }
    const quint64 job = firstFixed64(header, 11, 0);
    const QString token = QString::fromUtf8(firstBytes(fields, 1));
    const qint64 expiresAt = qint64(firstVarint(fields, 2, 0));
    completePending(QString::number(job), token, expiresAt, token.isEmpty());
}

void SteamTokenClient::completePending(const QString &jobKey, const QString &token,
                                       qint64 expiresAt, bool failed)
{
    const quint64 job = jobKey.toULongLong();
    const auto it = m_pending.find(job);
    if (it == m_pending.end()) {
        return;
    }
    PendingRequest request = it.value();
    m_pending.erase(it);

    if (!failed && !token.isEmpty()) {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        if (expiresAt > now + 60) {
            m_cache.insert(cacheKey(request.depotId, request.host), {token, expiresAt});
        }
    } else {
        m_cooldowns.insert(request.host, QDateTime::currentSecsSinceEpoch() + 30);
        Logger::instance().warning(QStringLiteral("未能获取 %1 的 CDN token，稍后重试").arg(request.host));
    }

    const QString resultToken = failed ? QString() : token;
    QTimer::singleShot(0, this, [callback = std::move(request.callback), resultToken]() {
        if (callback) {
            callback(resultToken);
        }
    });
    emit statusChanged();
}

void SteamTokenClient::failJob(quint64 job, const QString &reason)
{
    const auto it = m_pending.find(job);
    if (it == m_pending.end()) {
        return;
    }
    const QString host = it->host;
    PendingRequest request = it.value();
    m_pending.erase(it);
    Logger::instance().warning(QStringLiteral("获取 %1 的 CDN token 失败: %2").arg(host, reason));
    QTimer::singleShot(0, this, [callback = std::move(request.callback)]() {
        if (callback) {
            callback(QString());
        }
    });
    emit statusChanged();
}

void SteamTokenClient::failAllPending(const QString &reason)
{
    Q_UNUSED(reason);
    const auto pending = m_pending;
    m_pending.clear();
    for (const PendingRequest &request : pending) {
        QTimer::singleShot(0, this, [callback = request.callback]() {
            if (callback) {
                callback(QString());
            }
        });
    }
    if (!pending.isEmpty()) {
        emit statusChanged();
    }
}

void SteamTokenClient::setLoggedOn(bool value)
{
    if (m_loggedOn == value) {
        return;
    }
    m_loggedOn = value;
    if (!value) {
        m_heartbeatTimer.stop();
    }
    emit statusChanged();
}

void SteamTokenClient::setLastError(const QString &error)
{
    m_lastError = error;
}

void SteamTokenClient::close()
{
    m_closing = true;
    m_heartbeatTimer.stop();
    m_connectTimeout.stop();
    m_logonTimeout.stop();
    failAllPending(QStringLiteral("停止服务"));
    if (m_socket.state() != QAbstractSocket::UnconnectedState) {
        m_socket.close();
    }
    m_connecting = false;
    m_endpointIndex = -1;
    if (m_loggedOn) {
        m_loggedOn = false;
        emit statusChanged();
    }
}

QString SteamTokenClient::cacheKey(quint32 depotId, const QString &host)
{
    return ::cacheKey(depotId, host);
}
