#pragma once

#include <QString>
#include <QVector>

/// One selectable CDN target. All entries are compile-time data so the UI can
/// stay a plain Designer form rather than a runtime-generated control tree.
struct CdnTarget
{
    QString key;
    QString name;
    QString host;
    QString note;
    double weight = 1.0;
    bool requiresToken = false;
    bool domestic = false;
};

class TargetCatalog
{
public:
    static const QVector<CdnTarget> &all();
    static const CdnTarget *find(const QString &key);
    static QVector<CdnTarget> resolve(const QStringList &keys);
    static QStringList defaultKeys();
    static QStringList domesticKeys();

    /// Hostnames that must never be redirected to our own listener because
    /// they are the actual redirect targets.
    static QSet<QString> targetHosts(const QStringList &keys);
};
