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
class PowerQtTests : public QObject {
    Q_OBJECT
    QQuickItem *visual(QQuickItem *root, const QString &name) {
        if (root->objectName() == name) return root;
        for (auto *child : root->childItems()) if (auto *found = visual(child, name)) return found;
        return nullptr;
    }
    QJsonObject config() {
        QFile f(QStringLiteral(SYSTEM_PAIR_CONFIG)); if (!f.open(QIODevice::ReadOnly)) return {};
        return QJsonDocument::fromJson(f.readAll()).object();
    }
    int calls() { return config().value(QStringLiteral("calls")).toArray().size(); }
    void click(QQuickWindow &w, QQuickItem *item) {
        QVERIFY(item && item->isEnabled() && item->isVisible());
        QSignalSpy frame(&w, &QQuickWindow::frameSwapped); w.update(); QVERIFY(frame.wait(2000));
        QSignalSpy clicked(item, SIGNAL(clicked()));
        const QPoint p = item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint();
        QTest::mouseClick(&w, Qt::LeftButton, Qt::NoModifier, p); QTRY_COMPARE_WITH_TIMEOUT(clicked.size(), 1, 2000);
    }
private slots:
    void initTestCase() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*"))); }
    void nativePipeline() {
        const auto mode = config().value(QStringLiteral("mode")).toString();
        const bool held = mode == QStringLiteral("held"), legacy = mode == QStringLiteral("legacy"), cancel = mode == QStringLiteral("cancel-plan");
        const bool expectedUncertain = mode == QStringLiteral("late-error") || mode == QStringLiteral("hold-race") || mode == QStringLiteral("ignored");
        const int dumpable = prctl(PR_GET_DUMPABLE);
        QQmlEngine engine; engine.addImportPath(QStringLiteral(SYSTEM_PAIR_IMPORT)); QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Synapse.Settings.System 1.0\nSystemSection {domain: \"power\"; hostApiMajor: 1; width: 840; height: 1000}", QUrl());
        QScopedPointer<QObject> object(component.create()); QVERIFY2(object, qPrintable(component.errorString()));
        auto *surface = qobject_cast<QQuickItem *>(object.data()); QVERIFY(surface);
        auto *backend = surface->findChild<QObject *>(QStringLiteral("systemBackend")); QVERIFY(backend);
        QQuickWindow window; window.resize(840, 1000); window.setColor(surface->property("backgroundColor").value<QColor>());
        surface->setParentItem(window.contentItem()); window.show(); QTest::qWait(50); QCOMPARE(calls(), 0);
        surface->setProperty("active", true); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(backend->property("available").toBool(), 3000); QCOMPARE(calls(), 1);
        QCOMPARE(backend->property("powerReason").toString(), QStringLiteral("not-loaded"));
        click(window, visual(surface, QStringLiteral("powerRefresh"))); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 3000);
        QVERIFY(backend->property("powerAvailable").toBool()); QCOMPARE(calls(), 2);
        auto *button = visual(surface, QStringLiteral("batteryAwarePrepare")); QVERIFY(button);
        if (held || legacy) { QVERIFY(!button->isEnabled()); QCOMPARE(calls(), 2); }
        else {
            click(window, button); QTRY_VERIFY_WITH_TIMEOUT(backend->property("pending").toBool(), 3000); QCOMPARE(calls(), 3);
            QVERIFY(!surface->property("canHide").toBool()); QVERIFY(!surface->property("canUnload").toBool());
            QVERIFY(QMetaObject::invokeMethod(backend, "confirm")); QCOMPARE(calls(), 3);
            QVERIFY(!visual(surface, QStringLiteral("powerRefresh"))->isEnabled());
            const QString screenshot = qEnvironmentVariable("SYSTEM_SCREENSHOT");
            if (!screenshot.isEmpty()) { window.update(); QTest::qWait(80); QVERIFY(window.grabWindow().save(screenshot)); }
            click(window, visual(surface, cancel ? QStringLiteral("systemCancel") : QStringLiteral("systemConfirm")));
            QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 6000);
            QCOMPARE(backend->property("uncertain").toBool(), expectedUncertain);
            if (!cancel) QCOMPARE(backend->property("powerOutcome").toString(), expectedUncertain ? QStringLiteral("uncertain") : QStringLiteral("applied"));
            const int n = calls(); QVERIFY(QMetaObject::invokeMethod(backend, "confirm")); QTest::qWait(30); QCOMPARE(calls(), n);
        }
        const auto details = backend->property("powerDetails").toMap(); const int n = calls();
        surface->setProperty("active", false); surface->setProperty("accentColor", QColor("#aadd88")); surface->setProperty("active", true);
        QTest::qWait(40); QCOMPARE(calls(), n); QCOMPARE(backend->property("powerDetails").toMap(), details);
        QVERIFY(QMetaObject::invokeMethod(backend, "refresh")); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 3000);
        QCOMPARE(backend->property("powerDetails").toMap(), details); QCOMPARE(backend->property("uncertain").toBool(), expectedUncertain);
        QVERIFY(surface->property("canHide").toBool()); QVERIFY(!surface->property("canUnload").toBool());
        QCOMPARE(prctl(PR_GET_DUMPABLE), dumpable); surface->setParentItem(nullptr);
    }
};
QTEST_MAIN(PowerQtTests)
#include "test-power-qt.moc"
