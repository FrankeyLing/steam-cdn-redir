#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

/// Manages exactly one marked block in the system hosts file. Everything outside
/// the block is preserved byte-for-byte; the clean file is backed up before the
/// first modification.
class HostsFile
{
public:
    HostsFile(QString hostsPath, QString backupPath);

    /// Mode is "smart" or "force".
    static QStringList buildEntries(const QStringList &enabledTargetKeys,
                                    bool includeSteamCacheHosts,
                                    const QString &mode);

    bool apply(const QStringList &enabledTargetKeys, bool includeSteamCacheHosts,
               const QString &mode, QString *error);
    bool restore(QString *error = nullptr);
    bool isApplied() const;

    /// Restores the system hosts file. Called at process exit as a safety net.
    static void emergencyRestore();

    static void flushDns();

private:
    static QByteArray stripManagedBlock(const QByteArray &data);
    static QByteArray renderBlock(const QStringList &entries);
    bool writeFile(const QByteArray &data, QString *error);

    QString m_hostsPath;
    QString m_backupPath;
};
