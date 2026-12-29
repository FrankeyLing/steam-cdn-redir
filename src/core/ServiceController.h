#pragma once

#include "core/AppPaths.h"
#include "core/CertificateStore.h"
#include "core/HealthMonitor.h"
#include "core/HostsFile.h"
#include "core/RedirectServer.h"
#include "core/SteamTokenClient.h"
#include "core/TargetSelector.h"

#include <QHash>
#include <QObject>
#include <QStringList>

struct ServiceSnapshot
{
    bool running = false;
    QString mode;
    quint16 httpPort = 0;
    quint16 httpsPort = 0;
    bool caInstalled = false;
    bool cacheHostsIncluded = false;
    quint64 requestCount = 0;
    QHash<QString, quint64> byTarget;
    QHash<QString, TargetHealth> health;
    TokenClientStatus tokenStatus;
    QString lastError;
};

/// Application service facade: owns the hosts file, certificates, redirect
/// listener, CDN health monitor and the Steam token client. The GUI only talks
/// to this class; no networking or filesystem work lives in the window.
class ServiceController : public QObject
{
    Q_OBJECT

public:
    explicit ServiceController(QObject *parent = nullptr);
    ~ServiceController() override;

    QString mode() const { return m_mode; }
    void setMode(const QString &mode);
    QStringList enabledTargets() const { return m_selector.enabledKeys(); }
    bool setEnabledTargets(const QStringList &keys);

    bool start(QString *error = nullptr);
    void stop();
    bool isRunning() const { return m_running; }

    bool installCa(QString *error = nullptr);
    bool restoreHosts(QString *error = nullptr);
    bool caInstalled() const { return m_caInstalled; }

    QVector<SteamAccount> discoverSteamAccounts() { return m_tokens.discoverAccounts(); }
    bool selectSteamAccount(const QString &accountName) { return m_tokens.useAccount(accountName); }
    void clearSteamAccount() { m_tokens.clearAccount(); }

    ServiceSnapshot snapshot() const;
    QString dataDirectory() const { return AppPaths::dataDir(); }

signals:
    void stateChanged();
    void healthChanged(const QString &targetKey, const TargetHealth &health);

private slots:
    void onDepotObserved(quint32 depotId, const QString &path);

private:
    HostsFile m_hosts;
    CertificateStore m_certs;
    SteamTokenClient m_tokens;
    TargetSelector m_selector;
    RedirectServer m_redirect;
    HealthMonitor m_health;

    QString m_mode = QStringLiteral("smart");
    bool m_running = false;
    bool m_caInstalled = false;
    bool m_cacheHostsIncluded = false;
    QString m_lastError;
};
