#pragma once

#include <QStringList>

class WindowsAdmin
{
public:
    static bool isElevated();

    /// Relaunches the current executable with the "runas" verb. Returns true if
    /// the elevated process was started (the caller should then exit).
    static bool relaunchElevated(const QStringList &arguments = {});
};
