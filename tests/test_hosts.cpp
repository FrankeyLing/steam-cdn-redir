#include <QtTest/QtTest>

#include "core/HostsFile.h"
#include "core/TargetCatalog.h"

#include <QFile>
#include <QTemporaryDir>

class HostsFileTest : public QObject
{
    Q_OBJECT

private slots:
    void entriesCountInForceMode();
    void entriesCountInSmartMode();
    void applyReplaceRestore();
};

void HostsFileTest::entriesCountInForceMode()
{
    const QStringList entries = HostsFile::buildEntries({QStringLiteral("baishan")}, true, QStringLiteral("force"));
    QVERIFY(entries.contains(QStringLiteral("dl.steam.clngaa.com")));
    QVERIFY(entries.contains(QStringLiteral("xz.pphimalayanrt.com")));
    QVERIFY(entries.contains(QStringLiteral("cache1-hkg1.steamcontent.com")));
    QVERIFY(!entries.contains(QStringLiteral("st.dl.bscstorage.net")));
    QCOMPARE(entries.size(), QSet<QString>(entries.begin(), entries.end()).size());
}

void HostsFileTest::entriesCountInSmartMode()
{
    const QStringList entries = HostsFile::buildEntries({QStringLiteral("baishan")}, true, QStringLiteral("smart"));
    QVERIFY(!entries.contains(QStringLiteral("dl.steam.clngaa.com")));
    QVERIFY(!entries.contains(QStringLiteral("xz.pphimalayanrt.com")));
    QVERIFY(!entries.contains(QStringLiteral("st.dl.eccdnx.com")));
    QVERIFY(!entries.contains(QStringLiteral("st.dl.bscstorage.net")));
    QVERIFY(entries.contains(QStringLiteral("steampipe.akamaized.net")));
    QVERIFY(entries.contains(QStringLiteral("cache1-hkg1.steamcontent.com")));
}

void HostsFileTest::applyReplaceRestore()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString hostsPath = dir.filePath(QStringLiteral("hosts"));
    const QString backupPath = dir.filePath(QStringLiteral("hosts.backup"));
    const QByteArray original = QByteArrayLiteral("# user line\r\n127.0.0.1 localhost\r\n");
    QFile file(hostsPath);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(original);
    file.close();

    HostsFile hosts(hostsPath, backupPath);
    QString error;
    QVERIFY2(hosts.apply({QStringLiteral("baishan")}, false, QStringLiteral("smart"), &error), qPrintable(error));
    QVERIFY(hosts.isApplied());
    QVERIFY(hosts.apply({QStringLiteral("baishan")}, false, QStringLiteral("smart"), &error));

    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray applied = file.readAll();
    file.close();
    QCOMPARE(applied.count("# >>> steam-cdn-redir managed block >>>"), 1);
    QCOMPARE(QFileInfo(backupPath).size(), original.size());

    QVERIFY2(hosts.restore(&error), qPrintable(error));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
    QVERIFY(!hosts.isApplied());
}

QTEST_MAIN(HostsFileTest)
#include "test_hosts.moc"
