// SPDX-License-Identifier: MIT
#include "session_network_adapter.h"

#include <QtTest/QtTest>

class TestSessionNetworkAdapter : public QObject {
  Q_OBJECT

private:
  QString settingsBin_;

private slots:
  void initTestCase() {
    settingsBin_ = qEnvironmentVariable("TEST_SETTINGS_BIN");
    QVERIFY2(!settingsBin_.isEmpty(), "TEST_SETTINGS_BIN required");
  }

  void testDiscoverProfilesSessionsAndDestinationChecks() {
    SynapseSessionNetworkAdapter adapter;
    adapter.setSettingsBinaryForTest(settingsBin_);

    QVERIFY(adapter.refresh());
    QVERIFY(!adapter.kernelEnforced());
    QVERIFY(adapter.vpnServices().size() >= 2);
    QVERIFY(adapter.thunderboltInterfaces().size() >= 2);
    QVERIFY(adapter.wlanInterfaces().size() >= 2);
    QVERIFY(adapter.torEndpoints().size() >= 2);
    QVERIFY(adapter.profiles().size() >= 4);

    QVERIFY(adapter.addWlanProfile(QStringLiteral("wlan-wlan1"),
                                   QStringLiteral("WLAN wlan1"),
                                   QStringLiteral("wlan1"),
                                   QStringLiteral("192.168.2.1")));
    QVERIFY(adapter.assignSession(QStringLiteral("qt-shell-wlan1"),
                                  QStringLiteral("wlan-wlan1")));
    const QVariantMap resWlan = adapter.resolveSession(QStringLiteral("qt-shell-wlan1"));
    QCOMPARE(resWlan.value(QStringLiteral("admitted")).toBool(), true);
    QCOMPARE(resWlan.value(QStringLiteral("profileKind")).toString(), QStringLiteral("wlan"));
    QVERIFY(adapter.unassignSession(QStringLiteral("qt-shell-wlan1")));

    QVERIFY(adapter.assignSession(QStringLiteral("qt-shell-tor"), QStringLiteral("tor-main"),
                                  QStringLiteral("win-qt-1")));
    const QVariantMap resTor = adapter.resolveSession(QStringLiteral("qt-shell-tor"));
    QCOMPARE(resTor.value(QStringLiteral("admitted")).toBool(), true);
    QCOMPARE(resTor.value(QStringLiteral("dnsMode")).toString(), QStringLiteral("socks5h-remote-atyp03"));
    QCOMPARE(resTor.value(QStringLiteral("atyp")).toString(), QStringLiteral("0x03"));
    QVERIFY(!resTor.value(QStringLiteral("rfc1929UserHash")).toString().isEmpty());

    // .onion allowed on Tor, LAN blocked on Tor
    const QVariantMap onionOk = adapter.checkDestination(
        QStringLiteral("qt-shell-tor"), QStringLiteral("synapseexample1234.onion"), 443);
    QCOMPARE(onionOk.value(QStringLiteral("admitted")).toBool(), true);

    const QVariantMap lanBlocked = adapter.checkDestination(
        QStringLiteral("qt-shell-tor"), QStringLiteral("192.168.1.10"), 80);
    QCOMPARE(lanBlocked.value(QStringLiteral("admitted")).toBool(), false);
    QCOMPARE(lanBlocked.value(QStringLiteral("reason")).toString(),
             QStringLiteral("tor-local-destination-blocked"));

    // Fail-closed disconnected VPN
    QVERIFY(adapter.assignSession(QStringLiteral("qt-shell-vpn-down"), QStringLiteral("vpn-down")));
    const QVariantMap vpnDown = adapter.resolveSession(QStringLiteral("qt-shell-vpn-down"));
    QCOMPARE(vpnDown.value(QStringLiteral("admitted")).toBool(), false);
    QCOMPARE(vpnDown.value(QStringLiteral("availability")).toString(), QStringLiteral("disconnected"));

    QVERIFY(adapter.unassignSession(QStringLiteral("qt-shell-tor")));
    QVERIFY(adapter.unassignSession(QStringLiteral("qt-shell-vpn-down")));
  }
};

QTEST_GUILESS_MAIN(TestSessionNetworkAdapter)
#include "test_session_network_adapter.moc"
