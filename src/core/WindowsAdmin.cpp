#include "core/WindowsAdmin.h"

#include <QCoreApplication>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

bool WindowsAdmin::isElevated()
{
#ifdef Q_OS_WIN
    BOOL elevated = FALSE;
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION elevation = {};
        DWORD size = sizeof(elevation);
        if (GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size)) {
            elevated = elevation.TokenIsElevated;
        }
        CloseHandle(token);
    }
    return elevated == TRUE;
#else
    return true;
#endif
}

bool WindowsAdmin::relaunchElevated(const QStringList &arguments)
{
#ifdef Q_OS_WIN
    const QString executable = QCoreApplication::applicationFilePath();
    QStringList quotedArgs;
    for (const QString &argument : arguments) {
        if (argument.contains(QLatin1Char(' ')) || argument.contains(QLatin1Char('"'))) {
            quotedArgs.append(QLatin1Char('"') + QString(argument).replace(QLatin1Char('"'), QStringLiteral("\\\"")) + QLatin1Char('"'));
        } else {
            quotedArgs.append(argument);
        }
    }
    const QString parameters = quotedArgs.join(QLatin1Char(' '));
    const HINSTANCE result = ShellExecuteW(nullptr, L"runas",
                                           reinterpret_cast<const wchar_t *>(executable.utf16()),
                                           parameters.isEmpty() ? nullptr
                                                                : reinterpret_cast<const wchar_t *>(parameters.utf16()),
                                           nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<qintptr>(result) > 32;
#else
    Q_UNUSED(arguments);
    return false;
#endif
}
