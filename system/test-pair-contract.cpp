// SPDX-License-Identifier: MIT
#include "pair_bridge.h"
#include <QtTest>
#include <QJsonDocument>
#include <QJsonObject>

class PairContractTests : public QObject {
    Q_OBJECT
    QByteArray metadata(const QString &kind,int entered=0) {
        return QJsonDocument(QJsonObject{{"schema","synapse.settings.bluetooth.prompt/v1"},{"kind",kind},{"entered",entered}}).toJson(QJsonDocument::Compact);
    }
private slots:
    void init(){QTest::failOnWarning(QRegularExpression(QStringLiteral(".*")));}
    void splitCodeAndSequenceAreRequired(){
        BluetoothPairing pair;pair.setActive(true);
        QSignalSpy cleared(&pair,&BluetoothPairing::clearInput);
        QVERIFY(!pair.packet(2,1,"470291"));
        QVERIFY(pair.packet(1,1,metadata(QStringLiteral("confirmation"))));
        QCOMPARE(pair.promptKind(),QStringLiteral("none"));QVERIFY(pair.displayCode().isEmpty());
        QVERIFY(!pair.packet(2,2,"470291"));QVERIFY(!pair.packet(1,2,metadata(QStringLiteral("pin"))));
        QVERIFY(pair.packet(2,1,"470291"));QVERIFY(pair.displayCode()==QStringLiteral("470291"));
        QCOMPARE(pair.promptKind(),QStringLiteral("confirmation"));
        QVERIFY(!pair.packet(2,1,"470291"));
        QVERIFY(pair.packet(1,2,metadata(QStringLiteral("none"))));QVERIFY(pair.displayCode().isEmpty());
        QVERIFY(!pair.packet(1,2,metadata(QStringLiteral("pin"))));
        QVERIFY(cleared.size()>=2);
    }
    void inhibitionBlocksPlansAndSecretsWithoutActivityFeedback(){
        BluetoothPairing pair;pair.setActive(true);pair.setInhibited(true);
        QVERIFY(pair.active());QVERIFY(pair.inhibited());
        pair.prepare(QString(64,QLatin1Char('a')));pair.arm();pair.confirm();
        QVERIFY(!pair.busy());QVERIFY(!pair.pending());
        QVERIFY(!pair.packet(1,1,metadata(QStringLiteral("display-pin"))));
        pair.setInhibited(false);
        QVERIFY(pair.packet(1,1,metadata(QStringLiteral("display-pin"))));
        QVERIFY(pair.packet(2,1,"SyntheticPin7"));
        pair.setInhibited(true);QVERIFY(pair.displayCode().isEmpty());
        QCOMPARE(pair.promptKind(),QStringLiteral("none"));
        QVERIFY(!pair.respond(QStringLiteral("SyntheticPin7")));
    }
    void inactiveDoesNotExposeDisplayCode(){
        BluetoothPairing pair;
        QVERIFY(pair.packet(1,1,metadata(QStringLiteral("display-pin"))));
        QVERIFY(pair.packet(2,1,"SyntheticPin7"));QVERIFY(pair.displayCode().isEmpty());
        QCOMPARE(pair.promptKind(),QStringLiteral("none"));
        pair.arm();QVERIFY(!pair.respond(QStringLiteral("SyntheticPin7")));
    }
    void malformedMetadata_data(){
        QTest::addColumn<QByteArray>("data");
        QTest::newRow("unknown-major")<<QByteArray("{\"schema\":\"synapse.settings.bluetooth.prompt/v2\",\"kind\":\"pin\",\"entered\":0}");
        QTest::newRow("duplicate")<<QByteArray("{\"schema\":\"synapse.settings.bluetooth.prompt/v1\",\"kind\":\"pin\",\"kind\":\"pin\",\"entered\":0}");
        QTest::newRow("secret-json")<<QByteArray("{\"schema\":\"synapse.settings.bluetooth.prompt/v1\",\"kind\":\"pin\",\"entered\":0,\"pin\":\"secret\"}");
        QTest::newRow("wrong-kind")<<metadata(QStringLiteral("authorization"));
        QTest::newRow("progress-on-pin")<<metadata(QStringLiteral("pin"),1);
        QTest::newRow("progress-limit")<<metadata(QStringLiteral("display-passkey"),7);
        QTest::newRow("depth-and-size")<<QByteArray(131073,' ');
    }
    void malformedMetadata(){QFETCH(QByteArray,data);BluetoothPairing pair;QVERIFY(!pair.packet(1,1,data));}
    void malformedCode(){
        for(const auto &data:{QByteArray(),QByteArray(17,'x'),QByteArray("12\0",3),QByteArray("1\n"),QByteArray("\xff",1)}){
            BluetoothPairing pair;pair.setActive(true);
            QVERIFY(pair.packet(1,1,metadata(QStringLiteral("display-pin"))));QVERIFY(!pair.packet(2,1,data));QVERIFY(pair.displayCode().isEmpty());
        }
        BluetoothPairing pair;
        QVERIFY(pair.packet(1,1,metadata(QStringLiteral("display-passkey"),3)));
        QVERIFY(!pair.packet(2,1,"12345"));QVERIFY(!pair.packet(2,1,"abcdef"));
    }
};
QTEST_GUILESS_MAIN(PairContractTests)
#include "test-pair-contract.moc"
