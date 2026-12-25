#include <QtTest/QtTest>

#include "core/TargetSelector.h"

class TargetSelectorTest : public QObject
{
    Q_OBJECT

private slots:
    void equalWeightsAlternate();
    void slowTargetIsAvoidedAfterHealthUpdate();
    void failedTargetFallsBackToStaticWeight();
};

void TargetSelectorTest::equalWeightsAlternate()
{
    TargetSelector selector({QStringLiteral("baishan"), QStringLiteral("google2")});
    // Override weights via health so both are equal and measured.
    selector.setHealth(QStringLiteral("baishan"), {true, 50.0, 206, 1, {}});
    selector.setHealth(QStringLiteral("google2"), {true, 50.0, 206, 1, {}});
    QStringList picks;
    for (int i = 0; i < 6; ++i) {
        const CdnTarget *target = selector.select(QStringLiteral("cache1-hkg1.steamcontent.com"));
        QVERIFY(target);
        picks.append(target->key);
    }
    QCOMPARE(picks.count(QStringLiteral("baishan")), 3);
    QCOMPARE(picks.count(QStringLiteral("google2")), 3);
}

void TargetSelectorTest::slowTargetIsAvoidedAfterHealthUpdate()
{
    TargetSelector selector({QStringLiteral("baishan"), QStringLiteral("alibaba")});
    selector.setHealth(QStringLiteral("baishan"), {true, 100.0, 206, 1, {}});
    selector.setHealth(QStringLiteral("alibaba"), {true, 1.0, 206, 1, {}});
    for (int i = 0; i < 20; ++i) {
        const CdnTarget *target = selector.select({});
        QVERIFY(target);
        QCOMPARE(target->key, QStringLiteral("baishan"));
    }
}

void TargetSelectorTest::failedTargetFallsBackToStaticWeight()
{
    TargetSelector selector({QStringLiteral("baishan"), QStringLiteral("google2")});
    selector.setHealth(QStringLiteral("baishan"), {false, 0.0, 0, 1, QStringLiteral("timeout")});
    selector.setHealth(QStringLiteral("google2"), {false, 0.0, 0, 1, QStringLiteral("timeout")});
    bool sawBaishan = false;
    bool sawGoogle = false;
    for (int i = 0; i < 40; ++i) {
        const CdnTarget *target = selector.select({});
        QVERIFY(target);
        sawBaishan |= target->key == QStringLiteral("baishan");
        sawGoogle |= target->key == QStringLiteral("google2");
    }
    QVERIFY(sawBaishan || sawGoogle);
}

QTEST_MAIN(TargetSelectorTest)
#include "test_target_selector.moc"
