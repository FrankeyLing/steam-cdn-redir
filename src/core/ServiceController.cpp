#include "core/ServiceController.h"

#include "core/AppPaths.h"
#include "core/Logger.h"
#include "core/TargetCatalog.h"

#include <QSslConfiguration>

ServiceController::ServiceController(QObject *parent)
    : QObject(parent)
    , m_hosts(AppPaths::systemHostsPath(), AppPaths::hostsBackupPath())
    , m_certs(AppPaths::certsDir())
    , m_tokens(this)
    , m_selector(TargetCatalog::defaultKeys())
    , m_redirect(&m_selector, this)
    , m_health(&m_selector, &m_tokens, this)
{
    m_redirect.setTokenRequestFunction([this](quint32 depotId, const QString &host,
                                              std::function<void(const QString &)> callback) {
        m_tokens.getToken(depotId, host, std::move(callback));
    });
    connect(&m_redirect, &RedirectServer::depotObserved, this, &ServiceController::onDepotObserved);
    connect(&m_health, &HealthMonitor::healthChanged, this, &ServiceController::healthChanged);
    connect(&m_tokens, &SteamTokenClient::statusChanged, this, &ServiceController::stateChanged);
    m_health.setEnabledTargets(m_selector.targets());
    m_caInstalled = m_certs.caInstalled();
    m_tokens.hasCredentials();
}

ServiceController::~ServiceController()
{
    if (m_running) {
        stop();
    } else {
        m_redirect.stop();
        m_tokens.close();
        m_health.clear();
    }
}

void ServiceController::setMode(const QString &mode)
{
    if (m_running) {
        return;
    }
    if (mode == QStringLiteral("smart") || mode == QStringLiteral("force")) {
        m_mode = mode;
    }
}

bool ServiceController::setEnabledTargets(const QStringList &keys)
{
    if (m_running || keys.isEmpty()) {
        return false;
    }
    QStringList valid;
    for (const QString &key : keys) {
        if (TargetCatalog::find(key) && !valid.contains(key)) {
            valid.append(key);
        }
    }
    if (valid.isEmpty()) {
        return false;
    }
    m_selector.setEnabledKeys(valid);
    m_health.setEnabledTargets(m_selector.targets());
    emit stateChanged();
    return true;
}

bool ServiceController::start(QString *error)
{
    if (m_running) {
        return true;
    }
    m_lastError.clear();
    QString localError;
    if (!AppPaths::ensureDirectories(&localError)) {
        m_lastError = localError;
        if (error) {
            *error = localError;
        }
        return false;
    }

    QString certError;
    const bool certsOk = m_certs.ensure(&certError);
    if (!certsOk) {
        Logger::instance().warning(QStringLiteral("生成 TLS 证书失败，将仅启用 HTTP：%1").arg(certError));
    }
    m_caInstalled = m_certs.caInstalled();
    const bool includeCache = m_caInstalled;

    bool enableHttps = certsOk;
    QSslConfiguration sslConfig;
    if (enableHttps) {
        sslConfig = m_certs.sslConfiguration(&certError);
        if (sslConfig.isNull()) {
            enableHttps = false;
            Logger::instance().warning(QStringLiteral("加载 TLS 配置失败，将仅启用 HTTP：%1").arg(certError));
        }
    }

    m_redirect.resetStats();
    quint16 httpPort = 0;
    quint16 httpsPort = 0;
    QString listenError;
    if (!m_redirect.start(80, 443, sslConfig, enableHttps, &httpPort, &httpsPort, &listenError)) {
        m_lastError = listenError;
        Logger::instance().error(listenError);
        if (error) {
            *error = listenError;
        }
        return false;
    }

    if (!m_hosts.apply(m_selector.enabledKeys(), includeCache, m_mode, &localError)) {
        m_redirect.stop();
        m_lastError = localError;
        Logger::instance().error(localError);
        if (error) {
            *error = localError;
        }
        return false;
    }

    m_running = true;
    m_cacheHostsIncluded = includeCache;
    m_health.setEnabledTargets(m_selector.targets());
    Logger::instance().info(
        QStringLiteral("重定向已启动（%1模式）：HTTP %2 / HTTPS %3，SteamCache 拦截%4，目标 %5")
            .arg(m_mode == QStringLiteral("smart") ? QStringLiteral("智能") : QStringLiteral("强制"))
            .arg(httpPort)
            .arg(httpsPort ? QString::number(httpsPort) : QStringLiteral("未启用"))
            .arg(includeCache ? QStringLiteral("开启") : QStringLiteral("关闭"))
            .arg(m_selector.enabledKeys().join(QStringLiteral("、"))));
    emit stateChanged();
    return true;
}

void ServiceController::stop()
{
    if (!m_running) {
        return;
    }
    QString error;
    if (!m_hosts.restore(&error)) {
        m_lastError = error;
        Logger::instance().error(error);
    } else {
        Logger::instance().info(QStringLiteral("hosts 已恢复"));
    }
    m_redirect.stop();
    m_health.clear();
    m_tokens.close();
    m_running = false;
    m_cacheHostsIncluded = false;
    Logger::instance().info(QStringLiteral("重定向已停止"));
    emit stateChanged();
}

bool ServiceController::installCa(QString *error)
{
    QString certError;
    if (!m_certs.ensure(&certError) || !m_certs.installCa(&certError)) {
        m_lastError = certError;
        if (error) {
            *error = certError;
        }
        Logger::instance().error(certError);
        return false;
    }
    m_caInstalled = true;
    emit stateChanged();
    return true;
}

bool ServiceController::restoreHosts(QString *error)
{
    if (m_running) {
        if (error) {
            *error = QStringLiteral("请先停止服务，再恢复 hosts。");
        }
        return false;
    }
    QString localError;
    if (!m_hosts.restore(&localError)) {
        m_lastError = localError;
        if (error) {
            *error = localError;
        }
        Logger::instance().error(localError);
        return false;
    }
    Logger::instance().info(QStringLiteral("hosts 托管块已移除"));
    return true;
}

void ServiceController::onDepotObserved(quint32 depotId, const QString &path)
{
    Logger::instance().info(QStringLiteral("检测到 depot %1，开始探测 CDN 健康状态").arg(depotId));
    m_health.observeRequest(depotId, path);
}

ServiceSnapshot ServiceController::snapshot() const
{
    ServiceSnapshot snapshot;
    snapshot.running = m_running;
    snapshot.mode = m_mode;
    snapshot.httpPort = m_redirect.httpPort();
    snapshot.httpsPort = m_redirect.httpsPort();
    snapshot.caInstalled = m_caInstalled;
    snapshot.cacheHostsIncluded = m_cacheHostsIncluded;
    snapshot.requestCount = m_redirect.requestCount();
    snapshot.byTarget = m_redirect.byTarget();
    snapshot.health = m_selector.health();
    snapshot.tokenStatus = m_tokens.status();
    snapshot.lastError = m_lastError;
    return snapshot;
}
