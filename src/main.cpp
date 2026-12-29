#include "core/AppPaths.h"
#include "core/CertificateStore.h"
#include "core/Logger.h"
#include "core/SteamTokenClient.h"
#include "core/WindowsAdmin.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QIcon>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <memory>

namespace
{
QString argumentValue(const QStringList &arguments, const QString &name)
{
    const int index = arguments.indexOf(name);
    if (index >= 0 && index + 1 < arguments.size()) {
        return arguments.at(index + 1);
    }
    return {};
}
} // namespace

int main(int argc, char *argv[])
{
    QStringList rawArguments;
    for (int i = 1; i < argc; ++i) {
        rawArguments.append(QString::fromLocal8Bit(argv[i]));
    }
    const bool noElevate = rawArguments.contains(QStringLiteral("--no-elevate"))
                           || rawArguments.contains(QStringLiteral("--ui-smoke"))
                           || rawArguments.contains(QStringLiteral("--screenshot"))
                           || rawArguments.contains(QStringLiteral("--generate-certs"))
                           || rawArguments.contains(QStringLiteral("--diagnose-token"))
                           || rawArguments.contains(QStringLiteral("--no-consent-prompt"));

    if (!noElevate && !WindowsAdmin::isElevated()) {
        QStringList forwarded;
        for (const QString &argument : rawArguments) {
            if (argument != QStringLiteral("--no-elevate")) {
                forwarded.append(argument);
            }
        }
        if (WindowsAdmin::relaunchElevated(forwarded)) {
            return 0;
        }
    }

    QCoreApplication::setOrganizationName(QStringLiteral("SteamCdnRedirector"));
    QCoreApplication::setApplicationName(QStringLiteral("SteamCdnRedirector"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.1"));

    QApplication app(argc, argv);
    const QStringList arguments = QCoreApplication::arguments();
    QApplication::setStyle(QStringLiteral("Fusion"));
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/app.svg")));

    QFile styleFile(QStringLiteral(":/styles/app.qss"));
    if (styleFile.open(QIODevice::ReadOnly)) {
        app.setStyleSheet(QString::fromUtf8(styleFile.readAll()));
    }
    QFont font = app.font();
    font.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI")});
    font.setPointSize(10);
    app.setFont(font);

    Logger::instance().setEchoToStderr(arguments.contains(QStringLiteral("--verbose")));

    if (arguments.contains(QStringLiteral("--generate-certs"))) {
        QString error;
        if (!AppPaths::ensureDirectories(&error)) {
            std::fprintf(stderr, "%s\n", error.toLocal8Bit().constData());
            return 1;
        }
        CertificateStore store(AppPaths::certsDir());
        if (!store.ensure(&error)) {
            std::fprintf(stderr, "%s\n", error.toLocal8Bit().constData());
            return 1;
        }
        std::printf("%s\n", AppPaths::certsDir().toLocal8Bit().constData());
        return 0;
    }

    if (arguments.contains(QStringLiteral("--diagnose-token"))) {
        auto *client = new SteamTokenClient(&app);
        const QVector<SteamAccount> accounts = client->discoverAccounts();
        if (accounts.isEmpty()) {
            std::fprintf(stderr, "no usable local Steam credentials found\n");
            return 2;
        }
        client->useAccount(accounts.first().name);
        const QStringList hosts = {
            QStringLiteral("dl.steam.clngaa.com"),
            QStringLiteral("xz.pphimalayanrt.com"),
            QStringLiteral("st.dl.eccdnx.com"),
        };
        auto next = std::make_shared<std::function<void(int)>>();
        *next = [&app, client, hosts, next](int index) {
            if (index >= hosts.size()) {
                client->close();
                app.quit();
                return;
            }
            const QString host = hosts.at(index);
            client->getToken(2347770, host, [&app, host, next, index](const QString &token) {
                std::printf("%s: %s\n", host.toLocal8Bit().constData(),
                            token.isEmpty() ? "unavailable"
                                            : QStringLiteral("ok len=%1 prefix=%2")
                                                  .arg(token.size())
                                                  .arg(token.left(4))
                                                  .toLocal8Bit()
                                                  .constData());
                std::fflush(stdout);
                (*next)(index + 1);
                Q_UNUSED(app);
            });
        };
        QTimer::singleShot(30000, &app, [&app]() {
            std::fprintf(stderr, "token diagnostics timed out\n");
            app.exit(2);
        });
        QTimer::singleShot(0, &app, [next]() { (*next)(0); });
        return app.exec();
    }

    MainWindow window;
    const QString pageValue = argumentValue(arguments, QStringLiteral("--page"));
    if (!pageValue.isEmpty()) {
        bool ok = false;
        const int page = pageValue.toInt(&ok);
        if (ok) {
            window.showPage(page);
        }
    }
    window.show();

    const QString screenshotPath = argumentValue(arguments, QStringLiteral("--screenshot"));
    if (!screenshotPath.isEmpty()) {
        QTimer::singleShot(900, &app, [&window, screenshotPath]() {
            window.grab().save(screenshotPath);
            QCoreApplication::quit();
        });
    } else if (arguments.contains(QStringLiteral("--ui-smoke"))) {
        QTimer::singleShot(1200, &app, &QCoreApplication::quit);
    }

    return app.exec();
}
