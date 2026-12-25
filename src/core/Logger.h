#pragma once

#include <QObject>
#include <QString>

/// Process-wide, low-volume logger. All events are emitted on the thread that
/// logs them (the GUI thread in normal operation), so the UI can append directly.
class Logger : public QObject
{
    Q_OBJECT

public:
    enum class Level { Info, Warning, Error };

    static Logger &instance();

    /// Set to false in unit tests to avoid touching the user's log directory.
    void setFileEnabled(bool enabled);
    void setEchoToStderr(bool enabled);

    void info(const QString &message);
    void warning(const QString &message);
    void error(const QString &message);

    void addSink(QObject *context, std::function<void(const QString &formatted, int level)> sink);

signals:
    void messageLogged(const QString &formatted, int level);

private:
    explicit Logger(QObject *parent = nullptr);

    void write(Level level, const QString &message);
    void appendFile(const QString &line);

    bool m_fileEnabled = true;
    bool m_echo = false;
};
