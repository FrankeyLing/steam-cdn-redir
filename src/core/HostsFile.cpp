#include "core/HostsFile.h"

#include "core/AppPaths.h"
#include "core/TargetCatalog.h"

#include <QDir>
#include <QProcess>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace
{
const QByteArray kBeginMarker = QByteArrayLiteral("# >>> steam-cdn-redir managed block >>>");
const QByteArray kEndMarker = QByteArrayLiteral("# <<< steam-cdn-redir managed block <<<");

/// Hostnames from the legacy project that have been observed serving Steam
/// content. Entries are sorted for deterministic hosts files.
const QStringList &interceptedHosts()
{
    static const QStringList hosts = {
        QStringLiteral("google.cdn.steampipe.steamcontent.com"),
        QStringLiteral("google2.cdn.steampipe.steamcontent.com"),
        QStringLiteral("edge.steam-dns.top.comcast.net"),
        QStringLiteral("steam.eca.qtlglb.com"),
        QStringLiteral("steam.naeu.qtlglb.com"),
        QStringLiteral("steam.ru.qtlglb.com"),
        QStringLiteral("steampipe-kr.akamaized.net"),
        QStringLiteral("steampipe-partner.akamaized.net"),
        QStringLiteral("steampipe.akamaized.net"),
        QStringLiteral("f3b7q2p3.ssl.hwcdn.net"),
        QStringLiteral("telus.cdn.steampipe.steamcontent.com"),
        QStringLiteral("steam.cdn.on.net"),
        QStringLiteral("steam.cdn.orcon.net.nz"),
        QStringLiteral("steam.cdn.slingshot.co.nz"),
        QStringLiteral("steam.cdn.webra.ru"),
        QStringLiteral("alibaba.cdn.steampipe.steamcontent.com"),
        QStringLiteral("cdn-ws.content.steamchina.com"),
        QStringLiteral("cdn.mileweb.cs.steampowered.com.8686c.com"),
        QStringLiteral("dl.steam.clngaa.com"),
        QStringLiteral("steampipe.steamcontent.tnkjmec.com"),
        QStringLiteral("cdn-qc.content.steamchina.com"),
        QStringLiteral("cdn-ali.content.steamchina.com"),
        QStringLiteral("xz.pphimalayanrt.com"),
        QStringLiteral("st.dl.eccdnx.com"),
        QStringLiteral("st.dl.bscstorage.net"),
    };
    return hosts;
}

const QStringList &domesticAllowlist()
{
    static const QStringList hosts = {
        QStringLiteral("dl.steam.clngaa.com"),
        QStringLiteral("xz.pphimalayanrt.com"),
        QStringLiteral("st.dl.eccdnx.com"),
        QStringLiteral("st.dl.bscstorage.net"),
        QStringLiteral("alibaba.cdn.steampipe.steamcontent.com"),
        QStringLiteral("cdn-ws.content.steamchina.com"),
        QStringLiteral("cdn-qc.content.steamchina.com"),
        QStringLiteral("cdn-ali.content.steamchina.com"),
        QStringLiteral("cdn.mileweb.cs.steampowered.com.8686c.com"),
        QStringLiteral("steampipe.steamcontent.tnkjmec.com"),
    };
    return hosts;
}

QByteArray platformNewline()
{
#ifdef Q_OS_WIN
    return QByteArrayLiteral("\r\n");
#else
    return QByteArrayLiteral("\n");
#endif
}
} // namespace

HostsFile::HostsFile(QString hostsPath, QString backupPath)
    : m_hostsPath(std::move(hostsPath))
    , m_backupPath(std::move(backupPath))
{
}

QStringList HostsFile::buildEntries(const QStringList &enabledTargetKeys,
                                    bool includeSteamCacheHosts,
                                    const QString &mode)
{
    const QSet<QString> targets = TargetCatalog::targetHosts(enabledTargetKeys);
    QSet<QString> bypass = targets;
    if (mode != QStringLiteral("force")) {
        for (const QString &host : domesticAllowlist()) {
            bypass.insert(host.toLower());
        }
    }

    QStringList hosts;
    for (const QString &host : interceptedHosts()) {
        if (!bypass.contains(host.toLower())) {
            hosts.append(host);
        }
    }

    if (includeSteamCacheHosts) {
        static const QStringList locales = {
            QStringLiteral("lax"), QStringLiteral("iad"), QStringLiteral("fra"), QStringLiteral("atl"),
            QStringLiteral("sto"), QStringLiteral("hkg"), QStringLiteral("gru"), QStringLiteral("ord"),
            QStringLiteral("man"), QStringLiteral("sea"), QStringLiteral("lhr"), QStringLiteral("tyo"),
            QStringLiteral("mad"), QStringLiteral("par"), QStringLiteral("syd"), QStringLiteral("scl"),
            QStringLiteral("ams"), QStringLiteral("waw"), QStringLiteral("sgp"), QStringLiteral("vie"),
            QStringLiteral("jnb"), QStringLiteral("seo"),
        };
        hosts.reserve(hosts.size() + 31 * locales.size() * 41);
        for (int shard = 0; shard < 31; ++shard) {
            for (const QString &locale : locales) {
                for (int node = 0; node < 41; ++node) {
                    const QString host = QStringLiteral("cache%1-%2%3.steamcontent.com")
                                             .arg(shard).arg(locale).arg(node);
                    if (!bypass.contains(host)) {
                        hosts.append(host);
                    }
                }
            }
        }
    }
    return hosts;
}

QByteArray HostsFile::stripManagedBlock(const QByteArray &data)
{
    QByteArray result;
    result.reserve(data.size());
    bool inside = false;
    int position = 0;
    while (position < data.size()) {
        int lineEnd = data.indexOf('\n', position);
        int next = lineEnd < 0 ? data.size() : lineEnd + 1;
        const QByteArray line = data.mid(position, next - position);
        const QByteArray stripped = line.trimmed();
        if (stripped == kBeginMarker) {
            inside = true;
            position = next;
            continue;
        }
        if (inside) {
            if (stripped == kEndMarker) {
                inside = false;
            }
            position = next;
            continue;
        }
        result.append(line);
        position = next;
    }
    return result;
}

QByteArray HostsFile::renderBlock(const QStringList &entries)
{
    const QByteArray newline = platformNewline();
    QByteArray block = kBeginMarker + newline;
    for (const QString &host : entries) {
        block += "127.0.0.1 " + host.toUtf8() + newline;
    }
    block += kEndMarker + newline;
    return block;
}

bool HostsFile::writeFile(const QByteArray &data, QString *error)
{
    QSaveFile file(m_hostsPath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = QStringLiteral("无法写入 hosts（需要管理员权限）: %1").arg(file.errorString());
        }
        return false;
    }
    if (file.write(data) != data.size() || !file.commit()) {
        if (error) {
            *error = QStringLiteral("保存 hosts 失败: %1").arg(file.errorString());
        }
        return false;
    }
    return true;
}

bool HostsFile::apply(const QStringList &enabledTargetKeys, bool includeSteamCacheHosts,
                      const QString &mode, QString *error)
{
    QFile file(m_hostsPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("无法读取 hosts: %1").arg(file.errorString());
        }
        return false;
    }
    const QByteArray original = file.readAll();
    file.close();

    const QByteArray clean = stripManagedBlock(original);
    const QStringList entries = buildEntries(enabledTargetKeys, includeSteamCacheHosts, mode);

    // Keep a clean recovery copy outside the hosts file.
    QDir().mkpath(QFileInfo(m_backupPath).absolutePath());
    QSaveFile backup(m_backupPath);
    if (backup.open(QIODevice::WriteOnly)) {
        backup.write(clean);
        backup.commit();
    }

    const QByteArray newline = platformNewline();
    QByteArray prefix = clean;
    while (prefix.endsWith('\n') || prefix.endsWith('\r')) {
        prefix.chop(1);
    }
    QByteArray updated = prefix;
    if (!updated.isEmpty()) {
        updated += newline;
    }
    updated += renderBlock(entries);

    if (updated == original) {
        return true;
    }
    if (!writeFile(updated, error)) {
        return false;
    }
    flushDns();
    return true;
}

bool HostsFile::restore(QString *error)
{
    QFile file(m_hostsPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("无法读取 hosts: %1").arg(file.errorString());
        }
        return false;
    }
    const QByteArray original = file.readAll();
    file.close();

    const QByteArray clean = stripManagedBlock(original);
    if (clean == original) {
        return true;
    }
    if (!writeFile(clean, error)) {
        return false;
    }
    flushDns();
    return true;
}

bool HostsFile::isApplied() const
{
    QFile file(m_hostsPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    return file.readAll().contains(kBeginMarker);
}

void HostsFile::emergencyRestore()
{
    HostsFile hosts(AppPaths::systemHostsPath(), AppPaths::hostsBackupPath());
    hosts.restore();
}

void HostsFile::flushDns()
{
#ifdef Q_OS_WIN
    QProcess process;
    process.setProgram(QStringLiteral("ipconfig"));
    process.setArguments({QStringLiteral("/flushdns")});
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    process.start();
    process.waitForFinished(3000);
#endif
}
