#pragma once

#include <QString>

/// Centralizes every on-disk location used by the application.
/// `STEAM_CDN_REDIRECTOR_HOME` overrides the default for tests and portable use.
class AppPaths
{
public:
    static QString dataDir();
    static QString certsDir();
    static QString logsDir();
    static QString logFile();
    static QString hostsBackupPath();

    static QString steamInstallDir();
    static QString steamLocalVdfPath();
    static QString steamLoginUsersPath();
    static QString systemHostsPath();

    /// Ensures the data directories exist. Returns false and fills `error` on failure.
    static bool ensureDirectories(QString *error = nullptr);
};
