#pragma once

#include "core/TargetCatalog.h"

#include <QHash>
#include <QSet>
#include <QVector>

struct TargetHealth
{
    bool ok = false;
    double mbps = 0.0;
    int status = 0;
    qint64 timestamp = 0;
    QString error;
};

/// Weighted smooth round-robin selection. Unhealthy targets (below 5% of the
/// best measured target, or with a failed probe) receive zero effective weight
/// until the next probe. Healthy measurements replace static weights.
class TargetSelector
{
public:
    explicit TargetSelector(const QStringList &enabledKeys);

    void setEnabledKeys(const QStringList &keys);
    QStringList enabledKeys() const;
    QVector<CdnTarget> targets() const;

    void setHealth(const QString &key, const TargetHealth &health);
    QHash<QString, TargetHealth> health() const;

    /// Returns the next target excluding `excluded` and any host equal to
    /// `originalHost`. Returns nullptr when nothing can be selected.
    const CdnTarget *select(const QString &originalHost, const QSet<QString> &excluded = {});

    QHash<QString, double> effectiveWeights(const QVector<CdnTarget> &candidates) const;

private:
    QVector<CdnTarget> m_targets;
    QHash<QString, double> m_staticWeights;
    QHash<QString, double> m_currentWeights;
    QHash<QString, TargetHealth> m_health;
};
