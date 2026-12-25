#include "core/Logger.h"

#include "core/AppPaths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QTime>

#include <cstdio>

Logger::Logger(QObject *parent)
    : QObject(parent)
{
}

Logger &Logger::instance()
{
    static Logger logger;
    return logger;
}

void Logger::setFileEnabled(bool enabled)
{
    m_fileEnabled = enabled;
}

void Logger::setEchoToStderr(bool enabled)
{
    m_echo = enabled;
}

void Logger::info(const QString &message)
{
    write(Level::Info, message);
}

void Logger::warning(const QString &message)
{
    write(Level::Warning, message);
}

void Logger::error(const QString &message)
{
    write(Level::Error, message);
}

void Logger::addSink(QObject *context, std::function<void(const QString &, int)> sink)
{
    QObject::connect(this, &Logger::messageLogged, context,
                     [sink = std::move(sink)](const QString &line, int level) {
                         sink(line, level);
                     });
}

void Logger::write(Level level, const QString &message)
{
    QString prefix;
    switch (level) {
    case Level::Info:
        prefix = QStringLiteral("信息");
        break;
    case Level::Warning:
        prefix = QStringLiteral("警告");
        break;
    case Level::Error:
        prefix = QStringLiteral("错误");
        break;
    }

    const QString timestamp = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    const QString line = QStringLiteral("%1  %2  %3")
                             .arg(timestamp)
                             .arg(prefix)
                             .arg(message);
    if (m_echo) {
        std::fprintf(stderr, "%s\n", line.toLocal8Bit().constData());
    }
    if (m_fileEnabled) {
        appendFile(QStringLiteral("%1  %2  %3  %4")
                       .arg(QDate::currentDate().toString(Qt::ISODate))
                       .arg(timestamp)
                       .arg(prefix)
                       .arg(message));
    }
    emit messageLogged(line, static_cast<int>(level));
}

void Logger::appendFile(const QString &line)
{
    QString error;
    AppPaths::ensureDirectories(&error);
    const QString path = AppPaths::logFile();
    const QFileInfo info(path);
    if (info.exists() && info.size() > 2 * 1024 * 1024) {
        const QString rotated = path + QStringLiteral(".1");
        QFile::remove(rotated);
        QFile::rename(path, rotated);
    }

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        return;
    }
    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);
    stream << line << '\n';
}
