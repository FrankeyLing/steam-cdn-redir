#include <QtTest/QtTest>

#include "core/SteamTokenClient.h"

class TokenConsentTest : public QObject
{
    Q_OBJECT

private slots:
    void doesNotReadCredentialsWithoutConsent();
    void getTokenFailsWithoutSelectedAccount();
};

void TokenConsentTest::doesNotReadCredentialsWithoutConsent()
{
    SteamTokenClient client;
    QVERIFY(!client.hasCredentials());
    QVERIFY(!client.status().hasCredentials);
    QVERIFY(client.status().accountName.isEmpty());
}

void TokenConsentTest::getTokenFailsWithoutSelectedAccount()
{
    SteamTokenClient client;
    QString token = QStringLiteral("unset");
    client.getToken(2347770, QStringLiteral("dl.steam.clngaa.com"),
                    [&token](const QString &value) { token = value; });
    QTRY_VERIFY_WITH_TIMEOUT(token.isEmpty(), 2000);
}

QTEST_MAIN(TokenConsentTest)
#include "test_token_consent.moc"
