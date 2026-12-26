// SPDX-License-Identifier: MIT
#include <QtTest>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <sys/prctl.h>
class BatteriesQtTests : public QObject {
    Q_OBJECT
    QQuickItem *visual(QQuickItem *root, const QString &name) {
        if (root->objectName() == name) return root;
        for (auto *child : root->childItems()) if (auto *found = visual(child, name)) return found;
        return nullptr;
    }
    QList<QQuickItem *> visuals(QQuickItem *root, const QString &name) {
        QList<QQuickItem *> result;
        if (root->objectName() == name) result.append(root);
        for (auto *child : root->childItems()) result.append(visuals(child, name));
        return result;
    }
    QString translated(QObject *surface, const char *key) {
        QVariant result;
        if (!QMetaObject::invokeMethod(surface, "tr", Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, QString::fromLatin1(key)))) {
            QTest::qFail("translation method unavailable", __FILE__, __LINE__); return {};
        }
        return result.toString();
    }
    QJsonObject config() {
        QFile f(QStringLiteral(SYSTEM_PAIR_CONFIG)); if (!f.open(QIODevice::ReadOnly)) return {};
        return QJsonDocument::fromJson(f.readAll()).object();
    }
    int calls() { return config().value(QStringLiteral("calls")).toArray().size(); }
    void click(QQuickWindow &window, QQuickItem *item) {
        QVERIFY(item && item->isVisible() && item->isEnabled());
        QSignalSpy frame(&window, &QQuickWindow::frameSwapped); window.update(); QVERIFY(frame.wait(2000));
        QSignalSpy clicked(item, SIGNAL(clicked()));
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(clicked.size(), 1, 2000);
    }
private slots:
    void initTestCase() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*"))); }
    void nativePipeline() {
        const QString mode = config().value(QStringLiteral("mode")).toString();
        const bool unavailable = mode == QStringLiteral("changed") || mode == QStringLiteral("timeout") || mode == QStringLiteral("no-provider");
        const int dumpable = prctl(PR_GET_DUMPABLE);
        QQmlEngine engine; engine.addImportPath(QStringLiteral(SYSTEM_PAIR_IMPORT)); QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Synapse.Settings.System 1.0\nSystemSection {domain: \"power\"; hostApiMajor: 1; width: 840; height: 1400}", QUrl());
        QScopedPointer<QObject> object(component.create()); QVERIFY2(object, qPrintable(component.errorString()));
        auto *surface = qobject_cast<QQuickItem *>(object.data()); QVERIFY(surface);
        auto *backend = surface->findChild<QObject *>(QStringLiteral("systemBackend")); QVERIFY(backend);
        QQuickWindow window; window.resize(840, 1400); window.setColor(surface->property("backgroundColor").value<QColor>());
        surface->setParentItem(window.contentItem()); window.show(); QTest::qWait(50); QCOMPARE(calls(), 0);
        QVERIFY(QMetaObject::invokeMethod(backend, "refreshBatteries")); QCOMPARE(calls(), 0);
        surface->setProperty("active", true); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 3000);
        QCOMPARE(calls(), 1); QVERIFY(!backend->property("available").toBool()); // PPD is independently absent.
        QCOMPARE(backend->property("batteriesReason").toString(), QStringLiteral("not-loaded"));
        click(window, visual(surface, QStringLiteral("batteriesRefresh")));
        if (backend->property("busy").toBool()) {
            QVERIFY(!surface->property("canHide").toBool());
            QVERIFY(QMetaObject::invokeMethod(backend, "refreshBatteries")); // Busy duplicate is rejected.
        }
        QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 4000); QCOMPARE(calls(), 2);
        QCOMPARE(backend->property("batteriesAvailable").toBool(), !unavailable);
        const auto rows = backend->property("batteriesItems").toList();
        QCOMPARE(rows.size(), unavailable || mode == QStringLiteral("empty") ? 0 : mode == QStringLiteral("one") ? 1 : 2);
        if (!rows.isEmpty()) {
            const auto row = rows.first().toMap();
            QCOMPARE(row.value(QStringLiteral("present")).toBool(), mode != QStringLiteral("absent"));
            QCOMPARE(row.value(QStringLiteral("percentageMilliPercentKnown")).toBool(), mode != QStringLiteral("absent") && mode != QStringLiteral("unknown"));
            if (mode == QStringLiteral("legacy")) QVERIFY(!row.value(QStringLiteral("thresholdSupportedKnown")).toBool());
            if (row.value(QStringLiteral("present")).toBool()) {
                QTRY_VERIFY_WITH_TIMEOUT(visuals(surface, QStringLiteral("batteryMeasurements")).size() == rows.size(), 2000);
                const auto measurements = visuals(surface, QStringLiteral("batteryMeasurements"));
                const auto text = measurements.first()->property("text").toString();
                const auto configured = translated(surface, "batteries-configured-limits").section(QLatin1String("%1"), 0, 0);
                const auto unsupported = translated(surface, "batteries-protection-unsupported");
                const auto unknown = translated(surface, "batteries-protection-unknown");
                QVERIFY(text.contains(QStringLiteral("Wh"))); QVERIFY(text.contains(QStringLiteral("UTC"))); QVERIFY(!text.contains(QStringLiteral("PRIVATE")));
                const bool known = row.value(QStringLiteral("thresholdSupportedKnown")).toBool();
                const bool supported = row.value(QStringLiteral("thresholdSupported")).toBool();
                if (!known) { QVERIFY2(text.contains(unknown), qPrintable(text)); QVERIFY(!text.contains(unsupported)); QVERIFY(!text.contains(configured)); }
                else if (!supported) { QVERIFY2(text.contains(unsupported), qPrintable(text)); QVERIFY(!text.contains(unknown)); QVERIFY(!text.contains(configured)); }
                else { QVERIFY(text.contains(configured)); QVERIFY(!text.contains(unsupported)); QVERIFY(!text.contains(unknown)); }
                if (measurements.size() == 2) QVERIFY(measurements[1]->property("text").toString().contains(configured)); // Per battery, not a global latch.
                if (mode == QStringLiteral("unsupported") || mode == QStringLiteral("supported-zero")) {
                    QVERIFY(row.value(QStringLiteral("thresholdStartPercentKnown")).toBool());
                    QCOMPARE(row.value(QStringLiteral("thresholdStartPercent")).toInt(), 0);
                    QCOMPARE(row.value(QStringLiteral("thresholdEndPercent")).toInt(), 0); // Raw typed values are preserved.
                }
                if (mode == QStringLiteral("supported-zero")) {
                    const auto zero = QLocale().toString(0);
                    QVERIFY(text.contains(translated(surface, "batteries-configured-limits").arg(zero, zero)));
                }
                if (mode == QStringLiteral("unsupported-retained") || mode == QStringLiteral("support-unknown-limits")) {
                    QVERIFY(row.value(QStringLiteral("thresholdEnabled")).toBool());
                    QCOMPARE(row.value(QStringLiteral("thresholdStartPercent")).toInt(), 75);
                    QCOMPARE(row.value(QStringLiteral("thresholdEndPercent")).toInt(), 80);
                }
                if (mode == QStringLiteral("firmware")) {
                    QVERIFY(!row.value(QStringLiteral("thresholdStartPercentKnown")).toBool()); QVERIFY(!row.value(QStringLiteral("thresholdEndPercentKnown")).toBool());
                    const auto missing = translated(surface, "batteries-unknown");
                    QVERIFY(text.contains(translated(surface, "batteries-configured-limits").arg(missing, missing)));
                }
            }
        }
        const QString screenshot = qEnvironmentVariable("SYSTEM_SCREENSHOT");
        if (!screenshot.isEmpty()) { window.update(); QTest::qWait(100); QVERIFY(window.grabWindow().save(screenshot)); }
        QVERIFY(!backend->property("uncertain").toBool()); QVERIFY(!backend->property("pending").toBool());
        QVERIFY(surface->property("canHide").toBool()); QVERIFY(!surface->property("canUnload").toBool());
        surface->setProperty("active", false); surface->setProperty("accentColor", QColor("#aadd88")); surface->setProperty("active", true);
        QTest::qWait(60); QCOMPARE(calls(), 2); QCOMPARE(backend->property("batteriesItems").toList(), rows);
        QVERIFY(QMetaObject::invokeMethod(backend, "confirm")); QCOMPARE(calls(), 2);
        QVERIFY(QMetaObject::invokeMethod(backend, "refresh")); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 3000);
        QCOMPARE(calls(), 3); QCOMPARE(backend->property("batteriesItems").toList(), rows);
        QCOMPARE(prctl(PR_GET_DUMPABLE), dumpable); surface->setParentItem(nullptr);
    }
};
QTEST_MAIN(BatteriesQtTests)
#include "test-batteries-qt.moc"
