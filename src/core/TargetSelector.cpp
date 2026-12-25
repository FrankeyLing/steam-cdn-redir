#include "core/TargetSelector.h"

TargetSelector::TargetSelector(const QStringList &enabledKeys)
{
    setEnabledKeys(enabledKeys);
}

void TargetSelector::setEnabledKeys(const QStringList &keys)
{
    m_targets = TargetCatalog::resolve(keys);
    m_staticWeights.clear();
    m_currentWeights.clear();
    for (const CdnTarget &target : m_targets) {
        m_staticWeights.insert(target.key, qMax(0.001, target.weight));
        m_currentWeights.insert(target.key, 0.0);
    }
}

QStringList TargetSelector::enabledKeys() const
{
    QStringList keys;
    keys.reserve(m_targets.size());
    for (const CdnTarget &target : m_targets) {
        keys.append(target.key);
    }
    return keys;
}

QVector<CdnTarget> TargetSelector::targets() const
{
    return m_targets;
}

void TargetSelector::setHealth(const QString &key, const TargetHealth &health)
{
    if (m_staticWeights.contains(key)) {
        m_health.insert(key, health);
    }
}

QHash<QString, TargetHealth> TargetSelector::health() const
{
    return m_health;
}

QHash<QString, double> TargetSelector::effectiveWeights(const QVector<CdnTarget> &candidates) const
{
    QHash<QString, double> base;
    QHash<QString, double> measured;
    for (const CdnTarget &target : candidates) {
        base.insert(target.key, m_staticWeights.value(target.key, target.weight));
        const auto it = m_health.constFind(target.key);
        if (it != m_health.constEnd() && it->ok) {
            measured.insert(target.key, it->mbps);
        }
    }
    if (measured.isEmpty()) {
        return base;
    }

    double best = 0.0;
    for (double value : measured) {
        best = qMax(best, value);
    }

    QHash<QString, double> result;
    double total = 0.0;
    for (const CdnTarget &target : candidates) {
        const auto it = m_health.constFind(target.key);
        double weight = base.value(target.key);
        if (it != m_health.constEnd()) {
            if (!it->ok) {
                weight = 0.0;
            } else {
                weight = (best > 0.0 && it->mbps < qMax(1.0, best * 0.05))
                             ? 0.0
                             : qMax(0.001, it->mbps);
            }
        }
        result.insert(target.key, weight);
        total += weight;
    }
    if (total <= 0.0) {
        return base;
    }
    return result;
}

const CdnTarget *TargetSelector::select(const QString &originalHost, const QSet<QString> &excluded)
{
    QVector<CdnTarget> candidates;
    candidates.reserve(m_targets.size());
    for (const CdnTarget &target : m_targets) {
        if (excluded.contains(target.key)) {
            continue;
        }
        if (!originalHost.isEmpty() && target.host.compare(originalHost, Qt::CaseInsensitive) == 0) {
            continue;
        }
        candidates.append(target);
    }
    if (candidates.isEmpty()) {
        return nullptr;
    }

    const QHash<QString, double> weights = effectiveWeights(candidates);
    double total = 0.0;
    for (const CdnTarget &target : candidates) {
        const double weight = weights.value(target.key, 0.0);
        m_currentWeights[target.key] = m_currentWeights.value(target.key, 0.0) + weight;
        total += weight;
    }

    const CdnTarget *best = nullptr;
    double bestWeight = -1.0;
    for (const CdnTarget &target : candidates) {
        const double weight = m_currentWeights.value(target.key, 0.0);
        if (weight > bestWeight) {
            best = &target;
            bestWeight = weight;
        }
    }
    if (best) {
        m_currentWeights[best->key] -= total;
    }
    return best;
}
