// SPDX-License-Identifier: MIT
#include "bridge.h"
#include <QtTest>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSaveFile>
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>

class BridgeTests : public QObject {
    Q_OBJECT
    QString id = QString(64, QLatin1Char('a'));
    QQuickItem *visual(QQuickItem *item, const QString &name) {
        if (item->objectName() == name) return item;
        for (auto *child : item->childItems()) if (auto *found = visual(child, name)) return found;
        return nullptr;
    }
    void configure(const QString &mode = QStringLiteral("normal"), double delay = 0) {
        QSaveFile f(QStringLiteral(SYSTEM_FIXTURE_CONFIG));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QJsonDocument(QJsonObject{{QStringLiteral("mode"), mode}, {QStringLiteral("delay"), delay}}).toJson());
        QVERIFY(f.commit());
    }
    QJsonArray calls() {
        QFile f(QStringLiteral(SYSTEM_FIXTURE_CONFIG));
        if (!f.open(QIODevice::ReadOnly)) return {};
        return QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("calls")).toArray();
    }
    void start(SystemBackend &b) {
        b.setDomain(QStringLiteral("display")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(b.available());
    }
private slots:
    void init() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*"))); configure(); }
    void batteriesRejections_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"major", "extra", "bool", "reason", "id", "duplicate", "many", "row-extra", "missing", "number", "fraction", "range",
            "time", "epoch", "threshold", "limits", "state", "direction", "health", "absent-bad", "exit"}) QTest::newRow(s) << QStringLiteral("batteries-") + QLatin1String(s);
    }
    void batteriesRejections() {
        QFETCH(QString, mode); configure(mode); SystemBackend b;
        b.setDomain(QStringLiteral("power")); b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        const auto profiles = b.items(); b.refreshBatteries(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(!b.batteriesAvailable()); QVERIFY(b.batteriesItems().isEmpty()); QCOMPARE(b.batteriesReason(), QStringLiteral("invalid-contract"));
        QVERIFY(!b.pending()); QVERIFY(!b.uncertain()); QCOMPARE(b.items(), profiles); QCOMPARE(calls().size(), 2);
    }
    void batteriesProjection_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"normal", "unknown", "absent", "empty", "unavailable"}) QTest::newRow(s) << QStringLiteral("batteries-") + QLatin1String(s);
    }
    void batteriesProjection() {
        QFETCH(QString, mode); configure(mode, 0.02); SystemBackend b;
        b.setDomain(QStringLiteral("power")); b.refreshBatteries(); QCOMPARE(calls().size(), 0);
        b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(calls().size(), 1);
        QCOMPARE(b.batteriesReason(), QStringLiteral("not-loaded")); b.refreshBatteries(); b.refreshBatteries(); b.refreshPower();
        QVERIFY(!b.canHide()); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(calls().size(), 2);
        QCOMPARE(calls()[1].toArray(), QJsonArray({"system","power","batteries-inventory","--format","json"}));
        QCOMPARE(b.batteriesAvailable(), mode != QStringLiteral("batteries-unavailable"));
        if (!b.batteriesItems().isEmpty()) {
            const auto row = b.batteriesItems().first().toMap(); QCOMPARE(row.value(QStringLiteral("percentageMilliPercentKnown")).toBool(), mode == QStringLiteral("batteries-normal"));
            QCOMPARE(row.value(QStringLiteral("thresholdSupportedKnown")).toBool(), mode == QStringLiteral("batteries-normal"));
            QVERIFY(!row.contains(QStringLiteral("writable"))); QVERIFY(!row.contains(QStringLiteral("NativePath")));
        }
        const auto rows = b.batteriesItems(); b.setActive(false); b.setActive(true); b.confirm(); QCOMPARE(calls().size(), 2); QCOMPARE(b.batteriesItems(), rows);
        b.prepare(id); QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000); const auto n = calls().size();
        b.refreshBatteries(); b.confirm(); QCOMPARE(calls().size(), n); QVERIFY(b.pending()); b.cancelPlan();
        b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(b.batteriesItems(), rows); QVERIFY(!b.uncertain());
    }
    void batteriesDoNotConsumeUncertaintyOrProviderState() {
        configure(QStringLiteral("uncertain")); SystemBackend b; start(b); b.refreshBatteries(); QCOMPARE(calls().size(), 1);
        SystemBackend p; p.setDomain(QStringLiteral("power")); p.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!p.busy(), 3000);
        p.refreshPower(); QTRY_VERIFY_WITH_TIMEOUT(!p.busy(), 3000); const auto details = p.powerDetails();
        p.prepare(id); QTRY_VERIFY_WITH_TIMEOUT(p.pending(), 3000); p.armConfirmation(); p.confirm(); QTRY_VERIFY_WITH_TIMEOUT(!p.busy(), 3000); QVERIFY(p.uncertain());
        p.refreshBatteries(); QTRY_VERIFY_WITH_TIMEOUT(!p.busy(), 3000); QVERIFY(p.batteriesAvailable()); QVERIFY(p.uncertain()); QCOMPARE(p.powerDetails(), details);
        const auto n = calls().size(); p.prepareBatteryAware(true); p.confirm(); QCOMPARE(calls().size(), n);
    }
    void powerRejections_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"inv-major", "inv-extra", "inv-bool", "inv-holds", "inv-profile", "inv-degraded", "inv-id", "inv-missing",
             "plan-extra", "plan-family", "plan-ack", "plan-original", "plan-observed", "plan-bool"}) QTest::newRow(s) << QStringLiteral("power-") + QLatin1String(s);
    }
    void powerRejections() {
        QFETCH(QString, mode); configure(mode); SystemBackend b;
        b.setDomain(QStringLiteral("power")); b.refreshPower(); b.prepareBatteryAware(true); QCOMPARE(calls().size(), 0);
        b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(calls().size(), 1);
        b.refreshPower(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        if (mode.startsWith(QStringLiteral("power-inv-"))) { QVERIFY(!b.powerAvailable()); QCOMPARE(b.powerReason(), QStringLiteral("invalid-contract")); }
        b.prepareBatteryAware(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(!b.pending()); QVERIFY(!b.uncertain()); QVERIFY(b.available()); b.confirm(); QVERIFY(b.canHide());
        QCOMPARE(calls().size(), mode.startsWith(QStringLiteral("power-inv-")) ? 2 : 3);
    }
    void powerUnknownAndHeld_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"legacy", "holds", "unknown-holds", "unknown"}) QTest::newRow(s) << QStringLiteral("power-") + QLatin1String(s);
    }
    void powerUnknownAndHeld() {
        QFETCH(QString, mode); configure(mode); SystemBackend b;
        b.setDomain(QStringLiteral("power")); b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        b.refreshPower(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(b.powerAvailable());
        b.prepareBatteryAware(true); b.armConfirmation(); b.confirm(); QCOMPARE(calls().size(), 2); QVERIFY(!b.pending());
        QVERIFY(!b.powerDetails().contains(QStringLiteral("id")));
    }
    void powerConsentAndResults_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"normal", "cancel", "uncertain", "false-success", "extra-result"}) QTest::newRow(s) << QStringLiteral("power-") + QLatin1String(s);
    }
    void powerConsentAndResults() {
        QFETCH(QString, mode); configure(mode); SystemBackend b;
        b.setDomain(QStringLiteral("power")); b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QCOMPARE(b.powerReason(), QStringLiteral("not-loaded")); b.refreshPower(); b.refreshPower(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QCOMPARE(calls().size(), 2); QVERIFY(b.powerAvailable()); const auto profiles = b.items();
        b.prepareBatteryAware(true); b.prepareBatteryAware(false); QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000); QCOMPARE(calls().size(), 3);
        QCOMPARE(b.confirmationControl(), QStringLiteral("battery-aware-enable")); QVERIFY(!b.canHide());
        b.refreshPower(); b.refresh(); b.confirm(); QCOMPARE(calls().size(), 3);
        b.armConfirmation(); b.setActive(false); b.setActive(true); b.confirm(); QCOMPARE(calls().size(), 3);
        if (mode == QStringLiteral("power-cancel")) { b.cancelPlan(); b.confirm(); QVERIFY(b.canHide()); QCOMPARE(calls().size(), 3); return; }
        b.armConfirmation(); b.confirm(); b.confirm(); QVERIFY(!b.canHide()); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        const bool uncertain = mode != QStringLiteral("power-normal"); QCOMPARE(b.uncertain(), uncertain);
        QCOMPARE(b.powerOutcome(), uncertain ? QStringLiteral("uncertain") : QStringLiteral("applied"));
        const auto args = calls()[3].toArray(); QCOMPARE(args.size(), 9); QCOMPARE(args[2].toString(), QStringLiteral("battery-apply"));
        QCOMPARE(args[4].toString(), QStringLiteral("enable")); QVERIFY(!args.contains(QStringLiteral("--channel-fd")));
        QCOMPARE(b.items(), profiles); b.refreshPower(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(b.uncertain(), uncertain);
        b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(b.uncertain(), uncertain);
        if (!uncertain) { b.prepareBatteryAware(false); QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000); b.cancelPlan(); }
        const auto n = calls().size(); b.setActive(false); b.setActive(true); b.confirm(); QCOMPARE(calls().size(), n);
    }
    void powerWrongDomainAndOtherUncertainty() {
        configure(QStringLiteral("uncertain")); SystemBackend b; start(b);
        b.refreshPower(); b.prepareBatteryAware(true); QCOMPARE(calls().size(), 1);
        SystemBackend p; p.setDomain(QStringLiteral("power")); p.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!p.busy(), 3000);
        p.prepare(id); QTRY_VERIFY_WITH_TIMEOUT(p.pending(), 3000); p.armConfirmation(); p.confirm(); QTRY_VERIFY_WITH_TIMEOUT(!p.busy(), 3000); QVERIFY(p.uncertain());
        p.refreshPower(); QTRY_VERIFY_WITH_TIMEOUT(!p.busy(), 3000); QVERIFY(p.powerAvailable()); QVERIFY(p.uncertain());
        const auto n = calls().size(); p.prepareBatteryAware(true); p.confirm(); QCOMPARE(calls().size(), n);
    }
    void outputsRejections_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *mode : {"major", "extra", "numeric", "reason", "version", "label", "duplicate", "row-extra", "null-pair", "scale", "transform", "vrr",
             "foreign", "disabled-bad", "mode-extra", "mode-head", "mode-bool", "mode-null", "mode-size", "mode-rate", "mode-duplicate", "mode-missing", "v1-bad"})
            QTest::newRow(mode) << QStringLiteral("outputs-") + QLatin1String(mode);
    }
    void outputsRejections() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; start(b); b.refreshOutputs(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(!b.outputsAvailable()); QVERIFY(b.outputsItems().isEmpty()); QCOMPARE(b.outputsReason(), QStringLiteral("invalid-contract"));
        QVERIFY(b.available()); QVERIFY(!b.uncertain()); QVERIFY(b.canHide()); QCOMPARE(calls().size(), 2);
    }
    void outputsProjection_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"normal", "v1", "unknown", "unavailable"}) QTest::newRow(s) << QStringLiteral("outputs-") + QLatin1String(s);
    }
    void outputsProjection() {
        QFETCH(QString, mode); configure(mode, 0.02);
        SystemBackend b; b.refreshOutputs(); QCOMPARE(calls().size(), 0); start(b);
        QCOMPARE(b.outputsReason(), QStringLiteral("not-loaded")); QCOMPARE(calls().size(), 1);
        b.setLevel(id, 63); b.refreshOutputs(); b.refreshOutputs(); b.prepare(id); QVERIFY(!b.canHide()); QVERIFY(!b.pending());
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        const bool available = mode != QStringLiteral("outputs-unavailable"); QCOMPARE(b.outputsAvailable(), available);
        QCOMPARE(calls().size(), 2); QCOMPARE(calls()[1].toArray(), QJsonArray({"system","display","outputs-inventory","--format","json"}));
        if (available) {
            const auto row = b.outputsItems().first().toMap();
            QCOMPARE(row.value(QStringLiteral("positionKnown")).toBool(), mode != QStringLiteral("outputs-unknown"));
            QCOMPARE(row.value(QStringLiteral("adaptiveSyncKnown")).toBool(), mode == QStringLiteral("outputs-normal"));
            QCOMPARE(row.value(QStringLiteral("modes")).toList().size(), 1);
        }
        b.setActive(false); b.setActive(true); b.confirm(); QCOMPARE(calls().size(), 2); QCOMPARE(b.requestedLevel(id, 0), 63);
        QVERIFY(b.available()); QVERIFY(b.canHide()); QVERIFY(!b.uncertain());
        b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(b.outputsAvailable(), available);
    }
    void outputsRunnerBounds_data() {
        QTest::addColumn<QString>("mode"); QTest::addColumn<double>("delay"); QTest::addColumn<QString>("reason");
        QTest::newRow("oversized") << QStringLiteral("oversized") << 0.0 << QStringLiteral("output-too-large");
        QTest::newRow("timeout") << QStringLiteral("normal") << 6.0 << QStringLiteral("timeout");
    }
    void outputsRunnerBounds() {
        QFETCH(QString, mode); QFETCH(double, delay); QFETCH(QString, reason);
        SystemBackend b; start(b); configure(mode, delay); b.refreshOutputs();
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 6000); QCOMPARE(b.outputsReason(), reason);
        QVERIFY(!b.outputsAvailable()); QVERIFY(b.available()); QVERIFY(!b.uncertain()); QVERIFY(b.canHide());
    }
    void outputsRunnerEnvironmentIsSeparateFromAudio() {
        const bool existed=qEnvironmentVariableIsSet("WAYLAND_DISPLAY"), socketExisted=qEnvironmentVariableIsSet("WAYLAND_SOCKET");
        const auto old=qgetenv("WAYLAND_DISPLAY"), oldSocket=qgetenv("WAYLAND_SOCKET");
        configure(QStringLiteral("outputs-environment")); SystemBackend b; start(b);
        qputenv("WAYLAND_DISPLAY","wayland-unit"); qputenv("WAYLAND_SOCKET","invalid-unit-fd");
        b.refreshOutputs();
        if (existed) qputenv("WAYLAND_DISPLAY",old); else qunsetenv("WAYLAND_DISPLAY");
        if (socketExisted) qputenv("WAYLAND_SOCKET",oldSocket); else qunsetenv("WAYLAND_SOCKET");
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(),3000); QVERIFY(b.outputsAvailable());
    }
    void outputsCannotConsumeConsentOrClearUncertainty() {
        configure(QStringLiteral("uncertain")); SystemBackend b; start(b); b.prepare(id); QTRY_VERIFY(b.pending());
        b.refreshOutputs(); QCOMPARE(calls().size(), 2); b.armConfirmation(); b.confirm(); QTRY_VERIFY(!b.busy()); QVERIFY(b.uncertain());
        b.refreshOutputs(); QTRY_VERIFY(!b.busy()); QVERIFY(b.uncertain()); QVERIFY(b.outputsAvailable());
        b.setActive(false); b.setActive(true); QVERIFY(b.uncertain()); b.prepare(id); QVERIFY(!b.pending());
        SystemBackend bluetooth; bluetooth.setDomain(QStringLiteral("bluetooth")); bluetooth.setActive(true); QTRY_VERIFY(!bluetooth.busy());
        const auto count = calls().size(); bluetooth.refreshOutputs(); QCOMPARE(calls().size(), count);
    }
    void rfkillRejections_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"rfkill-inv-major", "rfkill-inv-extra", "rfkill-inv-numeric", "rfkill-inv-reason", "rfkill-inv-cap", "rfkill-inv-state",
             "rfkill-inv-duplicate", "rfkill-inv-kind", "rfkill-inv-null", "rfkill-major", "rfkill-family", "rfkill-label", "rfkill-ack", "rfkill-hard"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void rfkillRejections() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.refreshRfkill(); b.prepareRfkill(id); QCOMPARE(calls().size(), 0);
        b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QCOMPARE(calls().size(), 1); QVERIFY(b.rfkillItems().isEmpty()); // No implicit rfkill probe.
        b.refreshRfkill(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        if (mode.startsWith(QStringLiteral("rfkill-inv-"))) { QVERIFY(!b.rfkillAvailable()); QVERIFY(b.rfkillItems().isEmpty()); }
        b.prepareRfkill(id); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(!b.pending()); QVERIFY(!b.uncertain()); b.armConfirmation(); b.confirm(); QVERIFY(b.canHide());
        QCOMPARE(calls().size(), mode.startsWith(QStringLiteral("rfkill-inv-")) || mode == QStringLiteral("rfkill-hard") ? 2 : 3);
    }
    void rfkillConsentAndResults_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"rfkill", "rfkill-cancel", "rfkill-uncertain", "rfkill-false-success", "rfkill-extra-result"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void rfkillConsentAndResults() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        b.refreshRfkill(); b.refreshRfkill(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(b.rfkillAvailable()); QCOMPARE(calls().size(), 2);
        b.prepareRfkill(id); b.prepareRfkill(id); QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000); QCOMPARE(calls().size(), 3);
        QCOMPARE(b.confirmationControl(), QStringLiteral("rfkill-unblock")); QVERIFY(!b.canHide()); b.confirm(); QCOMPARE(calls().size(), 3);
        b.armConfirmation(); b.setActive(false); b.setActive(true); b.confirm(); QCOMPARE(calls().size(), 3);
        if (mode == QStringLiteral("rfkill-cancel")) { b.cancelPlan(); b.confirm(); QCOMPARE(calls().size(), 3); QVERIFY(b.canHide()); return; }
        b.armConfirmation(); b.confirm(); b.confirm(); QVERIFY(b.busy()); QVERIFY(!b.canHide());
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        const bool uncertain = mode != QStringLiteral("rfkill"); QCOMPARE(b.uncertain(), uncertain);
        QCOMPARE(b.rfkillOutcome(), uncertain ? QStringLiteral("uncertain") : QStringLiteral("applied"));
        const auto args = calls()[3].toArray(); QCOMPARE(args.size(), 8); QCOMPARE(args[2].toString(), QStringLiteral("rfkill-apply"));
        QCOMPARE(args[4].toString(), QStringLiteral("--confirm")); QVERIFY(!args.contains(QStringLiteral("--channel-fd")));
        b.refreshRfkill(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(b.uncertain(), uncertain);
        b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(b.uncertain(), uncertain);
        const auto count = calls().size(); b.setActive(false); b.setActive(true); b.confirm(); QTest::qWait(30); QCOMPARE(calls().size(), count);
    }
    void scanInventoryAndPlanRejections_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"scan-legacy", "scan-bad-cap", "scan-bad-state", "scan-bad-discovering", "scan-major", "scan-family", "scan-extra", "scan-numeric"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void scanInventoryAndPlanRejections() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.prepareScan(id); b.cancelScan(); QCOMPARE(calls().size(), 0);
        b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        b.prepareScan(id); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(!b.pending()); QVERIFY(!b.uncertain()); b.armConfirmation(); b.confirm();
        QVERIFY(!b.scanRunning()); QVERIFY(b.canHide());
        QCOMPARE(calls().size(), mode == QStringLiteral("scan-legacy") || mode.startsWith(QStringLiteral("scan-bad")) ? 1 : 2);
    }
    void scanCancellationAndResults_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"scan", "scan-cancel", "scan-uncertain", "scan-false-success"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void scanCancellationAndResults() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(b.available());
        b.prepare(id); QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000);
        QCOMPARE(b.confirmationControl(), QStringLiteral("scan")); b.confirm(); QCOMPARE(calls().size(), 2);
        b.armConfirmation(); b.setActive(false); b.setActive(true); b.confirm(); QCOMPARE(calls().size(), 2);
        b.armConfirmation(); b.confirm(); b.confirm(); QVERIFY(b.scanRunning()); QVERIFY(!b.canHide());
        if (mode == QStringLiteral("scan-cancel")) { b.cancelScan(); b.cancelScan(); QVERIFY(b.scanStopRequested()); QVERIFY(b.busy()); }
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(!b.scanRunning()); QVERIFY(b.canHide());
        const bool uncertain = mode == QStringLiteral("scan-uncertain") || mode == QStringLiteral("scan-false-success");
        QCOMPARE(b.uncertain(), uncertain); QCOMPARE(b.scanOutcome(), uncertain ? QStringLiteral("uncertain") : mode == QStringLiteral("scan-cancel") ? QStringLiteral("cancelled") : QStringLiteral("complete"));
        const auto args = calls()[2].toArray(); QCOMPARE(args.size(), 10); QCOMPARE(args[2].toString(), QStringLiteral("scan-apply"));
        QCOMPARE(args[6].toString(), QStringLiteral("--cancel-fd")); QCOMPARE(args[7].toString(), QStringLiteral("3"));
        b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QCOMPARE(b.uncertain(), uncertain);
        const int count = calls().size(); b.setActive(false); b.setActive(true); b.confirm(); b.cancelScan(); QTest::qWait(30); QCOMPARE(calls().size(), count);
    }
    void documentBoundaries() {
        bool valid = false;
        (void)SystemContract::document("{\"domain\":\"display\"}", &valid); QVERIFY(valid);
        for (const auto &bytes : {QByteArray("{\"a\":1,\"a\":2}"), QByteArray("{\"a\":1,\"\\u0061\":2}"),
             QByteArray("{\"unknown\":\"\\u0000\"}"), QByteArray("{\"\\u0000\":1}"),
             QByteArray("{\"unknown\":\"\\ud800\"}"), QByteArray("{\"\\udc00\":1}"),
             QByteArray("[]"), QByteArray("{} trailing"), QByteArray("{\"x\":\"")+char(0xff)+"\"}", QByteArray(131073, ' '),
             QByteArray("{\"a\":")+QByteArray(17, '[')+"0"+QByteArray(17, ']')+"}"}) {
            (void)SystemContract::document(bytes, &valid); QVERIFY2(!valid, bytes.left(100).constData());
        }
        (void)SystemContract::document("{\"a\":1,\"nested\":{\"a\":2}}", &valid); QVERIFY(valid);
        (void)SystemContract::document("{\"unknown\":\"\\ud83d\\ude00\"}", &valid); QVERIFY(valid);
    }
    void inactiveNeverStartsAndDomainIsImmutable() {
        SystemBackend b; b.setDomain(QStringLiteral("display")); b.setDomain(QStringLiteral("power"));
        QCOMPARE(b.domain(), QStringLiteral("display"));
        b.refresh(); b.prepare(id); b.confirm(); QTest::qWait(40);
        QCOMPARE(calls().size(), 0);
    }
    void planCancelAndNoReplayAcrossHide() {
        SystemBackend b; start(b); b.setLevel(id, 65); b.prepare(id);
        b.prepare(id); // duplicate during planning is ignored
        QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000);
        QVERIFY(!b.canHide());
        QCOMPARE(calls().size(), 2);
        b.armConfirmation();
        b.setActive(false); b.confirm(); QCOMPARE(calls().size(), 2);
        b.setActive(true); b.confirm(); QCOMPARE(calls().size(), 2);
        QVERIFY(b.pending()); b.cancelPlan(); QVERIFY(b.canHide());
        b.confirm(); QCOMPARE(calls().size(), 2);
    }
    void draftsDoNotRecreateSliderModel() {
        SystemBackend b; start(b);
        QSignalSpy modelChanges(&b, &SystemBackend::itemsChanged);
        b.setLevel(id, 51); b.setLevel(id, 69);
        QCOMPARE(modelChanges.size(), 0);
        QCOMPARE(b.requestedLevel(id, 0), 69);
        b.setActive(false); b.setActive(true);
        QCOMPARE(b.requestedLevel(id, 0), 69);
        b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QCOMPARE(b.requestedLevel(id, 0), 69);
    }
    void confirmedApplyOccursOnceAndRefreshIsReadOnly() {
        SystemBackend b; start(b); b.setLevel(id, 65); b.prepare(id);
        QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000);
        b.confirm(); QCOMPARE(calls().size(), 2); // no fresh press, no consent
        b.armConfirmation(); b.confirm(); b.confirm();
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QCOMPARE(calls().size(), 4);
        QCOMPARE(calls()[2].toArray()[2].toString(), QStringLiteral("apply"));
        QCOMPARE(calls()[3].toArray()[2].toString(), QStringLiteral("inventory"));
        QCOMPARE(b.items().first().toMap().value(QStringLiteral("level")).toInt(), 65);
        QVERIFY(!b.uncertain());
    }
    void malformedInventories_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"invalid", "duplicate", "oversized"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void malformedInventories() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("display")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(!b.available()); QVERIFY(b.items().isEmpty());
        b.prepare(id); QCOMPARE(calls().size(), 1);
    }
    void uncertainLatchSurvivesNavigationAndRefresh_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("readback") << QStringLiteral("uncertain");
        QTest::newRow("forged-receipt") << QStringLiteral("fake-success");
    }
    void uncertainLatchSurvivesNavigationAndRefresh() {
        QFETCH(QString, mode);
        SystemBackend b; start(b); b.setLevel(id, 65); b.prepare(id);
        QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000);
        configure(mode); b.armConfirmation(); b.confirm(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(b.uncertain()); QVERIFY(b.canHide());
        b.setActive(false); b.setActive(true); b.prepare(id); b.confirm(); QCOMPARE(calls().size(), 1);
        configure(); b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(b.uncertain()); b.prepare(id); QCOMPARE(calls().size(), 1);
    }
    void applyTimeoutCannotRetry() {
        SystemBackend b; start(b); b.prepare(id);
        QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000);
        configure(QStringLiteral("normal"), 20.0);
        b.armConfirmation(); b.confirm();
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 17000);
        QVERIFY(b.uncertain());
        QCOMPARE(b.reason(), QStringLiteral("timeout"));
        b.prepare(id); b.armConfirmation(); b.confirm();
        QCOMPARE(calls().size(), 1);
    }
    void controlInventoryRejectsMalformedCapabilities_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"control-bad-actions", "control-bad-duplicate", "control-bad-bool", "control-bad-state", "control-bad-radio"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void controlInventoryRejectsMalformedCapabilities() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(!b.available()); QVERIFY(b.items().isEmpty());
        b.prepareControl(id, QStringLiteral("connect")); QCOMPARE(calls().size(), 1);
    }
    void controlPlansRejectMalformedContract_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"control-bad-major", "control-extra", "control-wrong-action", "control-bad-requested", "control-no-ack"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void controlPlansRejectMalformedContract() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(b.available());
        b.prepareControl(id, QStringLiteral("connect")); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(!b.pending()); QVERIFY(!b.uncertain());
        b.armConfirmation(); b.confirm(); QCOMPARE(calls().size(), 2);
    }
    void controlConfirmationAndFailureLatch_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"control", "control-conflict", "control-false-success"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void controlConfirmationAndFailureLatch() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(b.available());
        b.prepareControl(id, QStringLiteral("forget")); QCOMPARE(calls().size(), 1);
        b.prepareControl(id, QStringLiteral("connect")); QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000);
        QCOMPARE(b.confirmationControl(), QStringLiteral("connect"));
        QVERIFY(!b.canHide()); b.confirm(); QCOMPARE(calls().size(), 2);
        b.armConfirmation(); b.setActive(false); b.setActive(true); b.confirm(); QCOMPARE(calls().size(), 2);
        b.armConfirmation(); b.confirm(); b.confirm(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QCOMPARE(calls().size(), mode == QStringLiteral("control") ? 4 : 3);
        QCOMPARE(calls()[2].toArray()[2].toString(), QStringLiteral("control-apply"));
        QCOMPARE(b.uncertain(), mode == QStringLiteral("control-false-success"));
        if (b.uncertain()) {
            b.setActive(false); b.setActive(true); b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
            QVERIFY(b.uncertain()); QCOMPARE(calls().size(), 4);
            b.prepareControl(id, QStringLiteral("connect")); b.confirm(); QCOMPARE(calls().size(), 4);
        }
    }
    void forgetInventoryAndLegacyDefaults_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"forget-missing-cap", "forget-bad-cap", "forget-bad-kind", "forget-in-old-controls"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void forgetInventoryAndLegacyDefaults() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.prepareForget(id); QCOMPARE(calls().size(), 0);
        b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QCOMPARE(b.available(), mode == QStringLiteral("forget-missing-cap"));
        b.prepareForget(id); b.armConfirmation(); b.confirm(); QCOMPARE(calls().size(), 1);
    }
    void forgetRejectsMalformedPlans_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"forget-bad-major", "forget-wrong-family", "forget-bad-observation", "forget-extra"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void forgetRejectsMalformedPlans() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(b.available());
        b.prepareForget(id); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        QVERIFY(!b.pending()); QVERIFY(!b.uncertain()); b.armConfirmation(); b.confirm(); QCOMPARE(calls().size(), 2);
    }
    void forgetConfirmationAndHonestAbsence_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"forget", "forget-uncertain", "forget-false-success"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void forgetConfirmationAndHonestAbsence() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(b.available());
        b.prepareControl(id, QStringLiteral("forget")); QCOMPARE(calls().size(), 1);
        b.prepareForget(id); b.prepareForget(id); QTRY_VERIFY_WITH_TIMEOUT(b.pending(), 3000);
        QCOMPARE(b.confirmationControl(), QStringLiteral("forget")); QVERIFY(!b.canHide());
        b.confirm(); QCOMPARE(calls().size(), 2);
        b.armConfirmation(); b.setActive(false); b.setActive(true); b.confirm(); QCOMPARE(calls().size(), 2);
        b.armConfirmation(); b.confirm(); b.confirm(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000);
        const bool uncertain = mode != QStringLiteral("forget");
        QCOMPARE(b.uncertain(), uncertain); QVERIFY(b.canHide());
        const auto invocation = calls()[2].toArray(); QCOMPARE(invocation.size(), 8);
        QCOMPARE(invocation[2].toString(), QStringLiteral("forget-apply"));
        QCOMPARE(invocation[4].toString(), QStringLiteral("--confirm"));
        if (uncertain) { b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(), 3000); QVERIFY(b.uncertain()); }
        QCOMPARE(calls().size(), 4);
        for (const auto &row : b.items()) QVERIFY(!row.toMap().value(QStringLiteral("forgettable")).toBool());
        b.prepareForget(id); b.armConfirmation(); b.confirm(); QCOMPARE(calls().size(), 4);
    }
    void blockInventoryIsTypedAndLegacyFailsClosed_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"blocking-legacy", "blocking-bad-bool", "blocking-bad-cap", "blocking-bad-action", "blocking-bad-kind", "blocking-unknown", "blocking-bad-state", "blocking-bad-pair", "blocking-bad-connect"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void blockInventoryIsTypedAndLegacyFailsClosed() {
        QFETCH(QString, mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.prepareBlock(id, QStringLiteral("block")); QCOMPARE(calls().size(),0);
        b.setActive(true); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(),3000);
        QCOMPARE(b.available(), mode == QStringLiteral("blocking-legacy"));
        b.prepareBlock(id,QStringLiteral("block")); b.armConfirmation(); b.confirm(); QCOMPARE(calls().size(),1);
        if (b.available()) QVERIFY(!b.items().first().toMap().value(QStringLiteral("blockedKnown")).toBool());
    }
    void blockPlansRejectMalformedContract_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"blocking-major", "blocking-family", "blocking-observation", "blocking-extra"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void blockPlansRejectMalformedContract() {
        QFETCH(QString,mode); configure(mode);
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(),3000); QVERIFY(b.available());
        b.prepareBlock(id,QStringLiteral("block")); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(),3000);
        QVERIFY(!b.pending()); QVERIFY(!b.uncertain()); b.armConfirmation(); b.confirm(); QCOMPARE(calls().size(),2);
    }
    void blockConfirmationNoReplayAndUncertainty_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *s : {"blocking", "blocking-unblock", "blocking-uncertain", "blocking-false-success"}) QTest::newRow(s) << QString::fromLatin1(s);
    }
    void blockConfirmationNoReplayAndUncertainty() {
        QFETCH(QString,mode); configure(mode);
        const QString action = mode == QStringLiteral("blocking-unblock") ? QStringLiteral("unblock") : QStringLiteral("block");
        SystemBackend b; b.setDomain(QStringLiteral("bluetooth")); b.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.busy(),3000); QVERIFY(b.available());
        b.prepareControl(id,action); b.prepareBlock(id,QStringLiteral("radio-on")); b.prepareForget(id); QCOMPARE(calls().size(),1);
        b.prepareBlock(id,action); b.prepareBlock(id,action); QTRY_VERIFY_WITH_TIMEOUT(b.pending(),3000);
        QCOMPARE(b.confirmationControl(),action); QVERIFY(!b.canHide()); b.confirm(); QCOMPARE(calls().size(),2);
        b.armConfirmation(); b.setActive(false); b.setActive(true); b.confirm(); QCOMPARE(calls().size(),2);
        b.armConfirmation(); b.confirm(); b.confirm(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(),3000);
        const bool uncertain = mode == QStringLiteral("blocking-uncertain") || mode == QStringLiteral("blocking-false-success");
        QCOMPARE(b.uncertain(),uncertain); QVERIFY(b.canHide());
        const auto invocation = calls()[2].toArray(); QCOMPARE(invocation.size(),9);
        QCOMPARE(invocation[2].toString(),QStringLiteral("block-apply")); QCOMPARE(invocation[4].toString(),action);
        if (uncertain) { b.refresh(); QTRY_VERIFY_WITH_TIMEOUT(!b.busy(),3000); QVERIFY(b.uncertain()); }
        QCOMPARE(calls().size(),4);
        QCOMPARE(b.items().first().toMap().value(QStringLiteral("blocked")).toBool(), action == QStringLiteral("block"));
        b.prepareBlock(id,action); b.armConfirmation(); b.confirm(); QCOMPARE(calls().size(),4);
    }
    void qmlSurfaceGatesAndDraftPreservation() {
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(SYSTEM_TEST_IMPORT));
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Synapse.Settings.System 1.0\nSystemSection { domain: \"display\"; width: 720; height: 640; active: true }", QUrl());
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *surface = qobject_cast<QQuickItem *>(object.data()); QVERIFY(surface);
        auto *backend = surface->findChild<QObject *>(QStringLiteral("systemBackend")); QVERIFY(backend);
        QTest::qWait(40); QCOMPARE(calls().size(), 0); // default API 0 is fail-closed
        surface->setProperty("hostApiMajor", 1);
        QTRY_VERIFY_WITH_TIMEOUT(surface->property("backendAvailable").toBool(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(visual(surface, QStringLiteral("systemBrightness")), 3000);
        auto *slider = visual(surface, QStringLiteral("systemBrightness")); QVERIFY(slider);
        QVERIFY(QMetaObject::invokeMethod(backend, "setLevel", Q_ARG(QString, id), Q_ARG(int, 63)));
        QCOMPARE(visual(surface, QStringLiteral("systemBrightness")), slider);
        QCOMPARE(slider->property("value").toDouble(), 63.0);
        surface->setProperty("accentColor", QColor(QStringLiteral("#aadd88")));
        QCOMPARE(visual(surface, QStringLiteral("systemBrightness")), slider);
        QCOMPARE(slider->property("value").toDouble(), 63.0);
        surface->setEnabled(false);
        QVERIFY(QMetaObject::invokeMethod(backend, "prepare", Q_ARG(QString, id)));
        QCOMPARE(calls().size(), 1);
        surface->setEnabled(true);
        surface->setVisible(false);
        QVERIFY(QMetaObject::invokeMethod(backend, "prepare", Q_ARG(QString, id)));
        QCOMPARE(calls().size(), 1);
        surface->setVisible(true);
        QQuickWindow window;
        window.resize(760, 680);
        window.setColor(surface->property("backgroundColor").value<QColor>());
        surface->setParentItem(window.contentItem());
        window.show(); QTest::qWait(80);
        QVERIFY(slider->width() > 100 && slider->height() > 10);
        const QString output = qEnvironmentVariable("SYSTEM_SCREENSHOT");
        if (!output.isEmpty()) QVERIFY(window.grabWindow().save(output));
        surface->setParentItem(nullptr);
    }
};
QTEST_MAIN(BridgeTests)
#include "test-bridge.moc"
