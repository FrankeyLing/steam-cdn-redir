#include <QtTest/QtTest>
#include <QSslCertificate>
#include <QSslKey>
#include <QTemporaryDir>

#include "core/CertificateStore.h"

class CertificateStoreTest : public QObject
{
    Q_OBJECT

private slots:
    void generatesCaAndLeafCertificate();
};

void CertificateStoreTest::generatesCaAndLeafCertificate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    CertificateStore store(dir.path());
    QString error;
    QVERIFY2(store.ensure(&error), qPrintable(error));
    const CertificateStore::Paths paths = store.paths();
    QVERIFY(QFileInfo::exists(paths.caCert));
    QVERIFY(QFileInfo::exists(paths.caKey));
    QVERIFY(QFileInfo::exists(paths.serverCert));
    QVERIFY(QFileInfo::exists(paths.serverKey));
    QVERIFY(QFileInfo::exists(paths.serverChain));

    const QSslCertificate ca = QSslCertificate::fromPath(paths.caCert).value(0);
    const QSslCertificate leaf = QSslCertificate::fromPath(paths.serverCert).value(0);
    QVERIFY(!ca.isNull());
    QVERIFY(!leaf.isNull());
    QVERIFY(leaf.expiryDate() > QDateTime::currentDateTimeUtc().addDays(1));
    const QStringList san = leaf.subjectAlternativeNames().values();
    QVERIFY(san.join(QLatin1Char(' ')).contains(QStringLiteral("steamcontent.com")));

    const QSslConfiguration ssl = store.sslConfiguration(&error);
    QVERIFY2(!ssl.isNull(), qPrintable(error));
    QVERIFY(!ssl.localCertificateChain().isEmpty());
    QVERIFY(!ssl.privateKey().isNull());
}

QTEST_MAIN(CertificateStoreTest)
#include "test_certificate_store.moc"
