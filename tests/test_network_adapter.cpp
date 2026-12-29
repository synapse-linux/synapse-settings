// SPDX-License-Identifier: MIT
#include "../gui/network_adapter.h"

#include <QVariantMap>
#include <QtTest>

class TestNetworkAdapter : public QObject {
  Q_OBJECT
private slots:
  void refreshPlanAndApplyWithStdinSecret() {
    const QString settingsBin = QString::fromLocal8Bit(qgetenv("TEST_SETTINGS_BIN"));
    QVERIFY(!settingsBin.isEmpty());

    SynapseNetworkAdapter adapter;
    adapter.setSettingsBinaryForTest(settingsBin);

    QVERIFY(adapter.refresh());
    QCOMPARE(adapter.status(), QStringLiteral("ok"));
    QCOMPARE(adapter.available(), true);
    QCOMPARE(adapter.managerVersion(), QStringLiteral("1.52.0"));
    QCOMPARE(adapter.devices().size(), 2);
    QCOMPARE(adapter.wifiDeviceCount(), 1);
    QCOMPARE(adapter.virtualStaActive(), false);
    QCOMPARE(adapter.wifiNetworks().size(), 2);
    QCOMPARE(adapter.profiles().size(), 2);

    QString securedApId;
    for (const QVariant &v : adapter.wifiNetworks()) {
      const QVariantMap m = v.toMap();
      if (m.value(QStringLiteral("ssid")).toString() == QLatin1String("SynapseLab5G")) {
        securedApId = m.value(QStringLiteral("id")).toString();
      }
    }
    QVERIFY(!securedApId.isEmpty());

    QVERIFY(adapter.requestPlan(QStringLiteral("connect-wifi"), securedApId));
    QCOMPARE(adapter.status(), QStringLiteral("planned"));
    QCOMPARE(adapter.planRequiresSecret(), true);
    QCOMPARE(adapter.canApply(), true);

    QVERIFY(adapter.confirmApply(QStringLiteral("QtBridgeSecretPass99")));
    QCOMPARE(adapter.status(), QStringLiteral("applied"));
    QCOMPARE(adapter.canApply(), false);

    // Toggle wireless off via typed bool plan
    QVERIFY(adapter.requestBoolPlan(QStringLiteral("wifi-toggle"),
                                    QStringLiteral("wireless"), false));
    QCOMPARE(adapter.canApply(), true);
    QVERIFY(adapter.confirmApply());
    QCOMPARE(adapter.status(), QStringLiteral("applied"));
    QCOMPARE(adapter.wirelessEnabled(), false);
  }
};

QTEST_GUILESS_MAIN(TestNetworkAdapter)
#include "test_network_adapter.moc"
