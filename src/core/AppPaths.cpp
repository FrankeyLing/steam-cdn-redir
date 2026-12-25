#include "core/AppPaths.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace
{
QString envOverride()
{
    const QString value = qEnvironmentVariable("STEAM_CDN_REDIRECTOR_HOME").trimmed();
    return value.isEmpty() ? QString() : QDir::cleanPath(value);
}
} // namespace

QString AppPaths::dataDir()
{
    const QString override = envOverride();
    if (!override.isEmpty()) {
        return override;
    }
#ifdef Q_OS_WIN
    const QString local = qEnvironmentVariable("LOCALAPPDATA");
    if (!local.isEmpty()) {
        return QDir::cleanPath(local) + QStringLiteral("/SteamCdnRedirector");
    }
#endif
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base.isEmpty()) {
        base = QDir::homePath() + QStringLiteral("/.steam-cdn-redirector");
    }
    return QDir::cleanPath(base);
}

QString AppPaths::certsDir()
{
    return dataDir() + QStringLiteral("/certs");
}

QString AppPaths::logsDir()
{
    return dataDir() + QStringLiteral("/logs");
}

QString AppPaths::logFile()
{
    return logsDir() + QStringLiteral("/app.log");
}

QString AppPaths::hostsBackupPath()
{
    return dataDir() + QStringLiteral("/hosts.backup");
}

QString AppPaths::systemHostsPath()
{
#ifdef Q_OS_WIN
    wchar_t windowsDir[MAX_PATH] = {};
    const UINT length = GetWindowsDirectoryW(windowsDir, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        return QDir::fromNativeSeparators(QString::fromWCharArray(windowsDir, int(length)))
               + QStringLiteral("/System32/drivers/etc/hosts");
    }
#endif
    return QStringLiteral("/etc/hosts");
}

QString AppPaths::steamInstallDir()
{
    const QString override = qEnvironmentVariable("STEAM_DIR").trimmed();
    if (!override.isEmpty() && QDir(override).exists()) {
        return QDir::cleanPath(override);
    }
#ifdef Q_OS_WIN
    wchar_t path[1024] = {};
    DWORD size = sizeof(path);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath",
                     RRF_RT_REG_SZ, nullptr, path, &size) == ERROR_SUCCESS) {
        const QString value = QDir::fromNativeSeparators(QString::fromWCharArray(path));
        if (QDir(value).exists()) {
            return value;
        }
    }
#endif
    for (const QString &candidate : {QStringLiteral("C:/Program Files (x86)/Steam"),
                                     QStringLiteral("C:/Program Files/Steam")}) {
        if (QDir(candidate).exists()) {
            return candidate;
        }
    }
    return {};
}

QString AppPaths::steamLocalVdfPath()
{
    const QString local = qEnvironmentVariable("LOCALAPPDATA");
    if (local.isEmpty()) {
        return {};
    }
    return QDir::cleanPath(local) + QStringLiteral("/Steam/local.vdf");
}

QString AppPaths::steamLoginUsersPath()
{
    const QString steam = steamInstallDir();
    if (steam.isEmpty()) {
        return {};
    }
    return steam + QStringLiteral("/config/loginusers.vdf");
}

bool AppPaths::ensureDirectories(QString *error)
{
    for (const QString &path : {dataDir(), certsDir(), logsDir()}) {
        if (!QDir().mkpath(path)) {
            if (error) {
                *error = QStringLiteral("无法创建目录: %1").arg(QDir::toNativeSeparators(path));
            }
            return false;
        }
    }
    return true;
}
