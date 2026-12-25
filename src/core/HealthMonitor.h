#pragma once

#include "core/TargetSelector.h"

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

class SteamTokenClient;

/// Periodically measures each enabled target with a 128 KiB Range request and
/// publishes the result to TargetSelector. Probes follow CDN 302 redirects and
/// fetch a token first when the target requires one.
class HealthMonitor : public QObject
{
    Q_OBJECT

public:
    explicit HealthMonitor(TargetSelector *selector, SteamTokenClient *tokenClient,
                           QObject *parent = nullptr);

    void setEnabledTargets(const QVector<CdnTarget> &targets);
    void observeRequest(quint32 depotId, const QString &path);
    void clear();
    void probeNow();

signals:
    void healthChanged(const QString &targetKey, const TargetHealth &health);

private slots:
    void onTimer();

private:
    void probeTarget(const CdnTarget &target);
    void report(const CdnTarget &target, bool ok, double mbps, int status, const QString &error);

    TargetSelector *m_selector = nullptr;
    SteamTokenClient *m_tokenClient = nullptr;
    QVector<CdnTarget> m_targets;
    QTimer m_timer;
    quint32 m_depotId = 0;
    QString m_path;
    bool m_hasObservation = false;
    bool m_probing = false;
};
