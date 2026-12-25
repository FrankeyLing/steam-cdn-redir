#include <QtTest/QtTest>
#include <QSslCertificate>
#include <QSslSocket>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "core/CertificateStore.h"
#include "core/RedirectServer.h"
#include "core/TargetSelector.h"

namespace
{
QByteArray requestOnce(quint16 port, const QByteArray &path, const QByteArray &host = "cache1-hkg1.steamcontent.com")
{
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, port);
    QElapsedTimer timer;
    timer.start();
    while (socket.state() != QAbstractSocket::ConnectedState && timer.elapsed() < 2000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    if (socket.state() != QAbstractSocket::ConnectedState) {
        return {};
    }
    QByteArray request = "GET " + path + " HTTP/1.1\r\nHost: " + host
                         + "\r\nConnection: keep-alive\r\n\r\n";
    socket.write(request);
    QByteArray response;
    while (!response.contains("\r\n\r\n") && timer.elapsed() < 3000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (socket.bytesAvailable() > 0) {
            response.append(socket.readAll());
        }
    }
    return response;
}

QString headerValue(const QByteArray &response, const QByteArray &name)
{
    for (const QByteArray &line : response.split('\n')) {
        const QByteArray trimmed = line.trimmed();
        if (trimmed.toLower().startsWith(name.toLower() + ':')) {
            return QString::fromUtf8(trimmed.mid(name.size() + 1).trimmed());
        }
    }
    return {};
}
} // namespace

class RedirectServerTest : public QObject
{
    Q_OBJECT

private slots:
    void redirectsTokenTargetWithQuerySuffix();
    void fallsBackWhenTokenUnavailable();
    void interceptsHttpsWithLocalCa();
};

void RedirectServerTest::redirectsTokenTargetWithQuerySuffix()
{
    TargetSelector selector({QStringLiteral("clngaa")});
    RedirectServer server(&selector);
    server.setTokenRequestFunction([](quint32, const QString &, std::function<void(const QString &)> callback) {
        callback(QStringLiteral("?t=123&k=abc"));
    });
    quint16 http = 0, https = 0;
    QString error;
    QVERIFY2(server.start(0, 0, QSslConfiguration(), false, &http, &https, &error), qPrintable(error));
    QVERIFY(http > 0);
    QCOMPARE(https, quint16(0));

    const QByteArray response = requestOnce(http, "/depot/2347770/chunk/abc");
    QVERIFY2(response.startsWith("HTTP/1.1 302 Found"), response.constData());
    QCOMPARE(headerValue(response, "Location"),
             QStringLiteral("http://dl.steam.clngaa.com/depot/2347770/chunk/abc?t=123&k=abc"));
    QVERIFY(response.contains("Connection: keep-alive"));
    QCOMPARE(server.requestCount(), quint64(1));
    server.stop();
}

void RedirectServerTest::fallsBackWhenTokenUnavailable()
{
    TargetSelector selector({QStringLiteral("clngaa"), QStringLiteral("baishan")});
    RedirectServer server(&selector);
    server.setTokenRequestFunction([](quint32, const QString &, std::function<void(const QString &)> callback) {
        callback(QString());
    });
    quint16 http = 0, https = 0;
    QString error;
    QVERIFY2(server.start(0, 0, QSslConfiguration(), false, &http, &https, &error), qPrintable(error));

    // First selection is Baishan (tokenless); the second would be clngaa,
    // whose empty token must fall back to Baishan rather than produce a bad 302.
    QByteArray response = requestOnce(http, "/depot/2347770/chunk/abc");
    QVERIFY(response.startsWith("HTTP/1.1 302 Found"));
    response = requestOnce(http, "/depot/2347770/chunk/abc");
    QVERIFY(response.startsWith("HTTP/1.1 302 Found"));
    QVERIFY(headerValue(response, "Location").startsWith(QStringLiteral("http://st.dl.bscstorage.net/")));
    QCOMPARE(server.requestCount(), quint64(2));
    server.stop();
}

void RedirectServerTest::interceptsHttpsWithLocalCa()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    CertificateStore certs(dir.path());
    QString error;
    QVERIFY2(certs.ensure(&error), qPrintable(error));
    const QSslConfiguration serverSsl = certs.sslConfiguration(&error);
    QVERIFY2(!serverSsl.isNull(), qPrintable(error));

    TargetSelector selector({QStringLiteral("baishan")});
    RedirectServer server(&selector);
    quint16 http = 0, https = 0;
    QVERIFY2(server.start(0, 0, serverSsl, true, &http, &https, &error), qPrintable(error));
    QVERIFY(https > 0);

    QSslConfiguration clientSsl = QSslConfiguration::defaultConfiguration();
    clientSsl.addCaCertificate(QSslCertificate::fromPath(certs.paths().caCert).value(0));

    QSslSocket client;
    client.setSslConfiguration(clientSsl);
    client.setPeerVerifyName(QStringLiteral("cache1-hkg1.steamcontent.com"));
    connect(&client, &QSslSocket::sslErrors, this, [](const QList<QSslError> &errors) {
        for (const QSslError &e : errors) {
            qWarning() << "ssl error:" << e.errorString();
        }
    });
    client.connectToHostEncrypted(QStringLiteral("127.0.0.1"), https);
    QTRY_VERIFY_WITH_TIMEOUT(client.isEncrypted(), 5000);
    client.write("GET /depot/2347770/chunk/abc HTTP/1.1\r\n"
                 "Host: cache1-hkg1.steamcontent.com\r\n"
                 "Connection: close\r\n\r\n");
    QByteArray response;
    QElapsedTimer timer;
    timer.start();
    while (!response.contains("\r\n\r\n") && timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (client.bytesAvailable() > 0) {
            response.append(client.readAll());
        }
    }
    QVERIFY2(response.startsWith("HTTP/1.1 302 Found"), response.constData());
    QCOMPARE(headerValue(response, "Location"),
             QStringLiteral("http://st.dl.bscstorage.net/depot/2347770/chunk/abc"));
    server.stop();
}

QTEST_MAIN(RedirectServerTest)
#include "test_redirect_server.moc"
