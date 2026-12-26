// SPDX-License-Identifier: MIT
#include <QtTest>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <sys/prctl.h>

class ControlsQtTests : public QObject {
    Q_OBJECT
    QQuickItem *visual(QQuickItem *item, const QString &name) {
        if (item->objectName() == name) return item;
        for (auto *child : item->childItems()) if (auto *found = visual(child, name)) return found;
        return nullptr;
    }
    void click(QQuickWindow &window, QQuickItem *item) {
        QVERIFY(item); QVERIFY(item->isVisible()); QVERIFY(item->isEnabled());
        QSignalSpy frame(&window, &QQuickWindow::frameSwapped); window.update(); QVERIFY(frame.wait(1500));
        QSignalSpy clicked(item, SIGNAL(clicked())); QVERIFY(clicked.isValid());
        QVERIFY(item->width() > 0 && item->height() > 0);
        const auto point = item->mapToScene(QPointF(item->width()/2, item->height()/2));
        QVERIFY(point.y() > 0 && point.y() < window.height());
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, point.toPoint());
        QCOMPARE(clicked.size(), 1);
    }
    bool call(QObject *object, const char *method) { return QMetaObject::invokeMethod(object, method); }
private slots:
    void initTestCase() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*"))); }
    void nativePipeline() {
        QFile file(QStringLiteral(SYSTEM_PAIR_CONFIG)); QVERIFY(file.open(QIODevice::ReadOnly));
        const auto doc = QJsonDocument::fromJson(file.readAll()).object();
        const auto action = doc.value(QStringLiteral("controlAction")).toString();
        const auto mode = doc.value(QStringLiteral("mode")).toString();
        const int dumpable = prctl(PR_GET_DUMPABLE);
        QQmlEngine engine; engine.addImportPath(QStringLiteral(SYSTEM_PAIR_IMPORT));
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Synapse.Settings.System 1.0\nSystemSection { domain: \"bluetooth\"; width: 720; height: 880; hostApiMajor: 1; active: false }", QUrl(QStringLiteral("file:///private-controls.qml")));
        QScopedPointer<QObject> object(component.create()); QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data()); QVERIFY(root);
        auto *backend = root->findChild<QObject *>(QStringLiteral("systemBackend")); QVERIFY(backend);
        auto *pair = root->findChild<QObject *>(QStringLiteral("bluetoothPairing")); QVERIFY(pair);
        QQuickWindow window; window.resize(720, 880); window.setColor(root->property("backgroundColor").value<QColor>());
        root->setParentItem(window.contentItem()); window.show(); QTest::qWait(50);
        QVERIFY(backend->property("items").toList().isEmpty());
        root->setProperty("active", true);
        QTRY_VERIFY_WITH_TIMEOUT(backend->property("available").toBool(), 4000);
        const bool blocking = action == QStringLiteral("block") || action == QStringLiteral("unblock");
        QString prepare = (blocking ? QStringLiteral("bluetoothBlock-") : QStringLiteral("bluetoothControl-")) + action;
        if (action == QStringLiteral("forget")) {
            for (const auto &row : backend->property("items").toList()) {
                const auto item = row.toMap();
                if (item.value(QStringLiteral("kind")) == QStringLiteral("device")) prepare = QStringLiteral("systemForgetPrepare-") + item.value(QStringLiteral("id")).toString();
            }
        }
        QTRY_VERIFY_WITH_TIMEOUT(visual(root, prepare), 2000);
        QTest::qWait(40);
        const QString actionLabel = visual(root, prepare)->property("text").toString();
        click(window, visual(root, prepare));
        QTRY_VERIFY_WITH_TIMEOUT(backend->property("pending").toBool(), 4000);
        QCOMPARE(backend->property("confirmationControl").toString(), action);
        QVERIFY(pair->property("inhibited").toBool()); QVERIFY(!root->property("canHide").toBool());
        QVERIFY(!root->property("canUnload").toBool());
        QVERIFY(call(backend, "confirm")); QVERIFY(backend->property("pending").toBool());
        QVERIFY(call(backend, "armConfirmation")); root->setProperty("active", false); root->setProperty("active", true);
        QVERIFY(call(backend, "confirm")); QVERIFY(backend->property("pending").toBool());
        root->setProperty("accentColor", QColor(QStringLiteral("#aadd88")));
        auto *effects = visual(root, QStringLiteral("bluetoothControlEffects")); QVERIFY(effects);
        QVERIFY(effects->isVisible()); QVERIFY(!effects->property("text").toString().contains(QStringLiteral("synapse.settings.")));
        QVERIFY(effects->property("text").toString().size() > 80);
        if (action == QStringLiteral("forget")) {
            QCOMPARE(visual(root, QStringLiteral("systemConfirm"))->property("text").toString(), actionLabel);
            QVERIFY(effects->property("text").toString().contains(QStringLiteral("cache")));
            QVERIFY(effects->property("text").toString().contains(QStringLiteral("BlueZ")));
            QCOMPARE(backend->property("confirmationConnectedDevices").toInt(), mode == QStringLiteral("connected") ? 1 : 0);
        }
        if (blocking) {
            QCOMPARE(visual(root, QStringLiteral("systemConfirm"))->property("text").toString(), actionLabel);
            QVERIFY(effects->property("text").toString().contains(QStringLiteral("BlueZ")));
            QVERIFY(effects->property("text").toString().contains(QStringLiteral("kernel")));
            QCOMPARE(backend->property("confirmationConnectedDevices").toInt(), mode == QStringLiteral("connected") ? 1 : 0);
        }
        const auto screenshot = doc.value(QStringLiteral("screenshot")).toString();
        QTest::qWait(40);
        if (!screenshot.isEmpty()) QVERIFY(window.grabWindow().save(screenshot));
        if (mode == QStringLiteral("cancel")) {
            click(window, visual(root, QStringLiteral("systemCancel")));
            QVERIFY(!backend->property("pending").toBool()); QVERIFY(call(backend, "confirm"));
            QVERIFY(root->property("canHide").toBool()); QCOMPARE(prctl(PR_GET_DUMPABLE), dumpable); return;
        }
        click(window, visual(root, QStringLiteral("systemConfirm")));
        QVERIFY(backend->property("busy").toBool()); QVERIFY(!root->property("canHide").toBool());
        QVERIFY(pair->property("inhibited").toBool());
        QVERIFY(QMetaObject::invokeMethod(pair, "prepare", Q_ARG(QString, QString(64, QLatin1Char('a')))));
        QVERIFY(!pair->property("busy").toBool());
        QVERIFY(call(backend, "confirm"));
        QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 15000);
        const bool uncertain = mode == QStringLiteral("uncertain") || mode == QStringLiteral("timeout") || mode == QStringLiteral("reappear");
        QCOMPARE(backend->property("uncertain").toBool(), uncertain);
        QVERIFY(root->property("canHide").toBool()); QVERIFY(!root->property("canUnload").toBool());
        QCOMPARE(prctl(PR_GET_DUMPABLE), dumpable); // controls do not handle credentials or alter host dump policy
        if (action == QStringLiteral("forget") && !uncertain) {
            for (const auto &row : backend->property("items").toList())
                QVERIFY(!row.toMap().value(QStringLiteral("forgettable")).toBool());
        }
        if (blocking && !uncertain) {
            bool found = false;
            for (const auto &row : backend->property("items").toList()) {
                const auto item = row.toMap();
                if (item.value(QStringLiteral("kind")) != QStringLiteral("device")) continue;
                found = true; QVERIFY(item.value(QStringLiteral("blockedKnown")).toBool());
                QCOMPARE(item.value(QStringLiteral("blocked")).toBool(), action == QStringLiteral("block"));
                QCOMPARE(item.value(QStringLiteral("blockControls")).toStringList(), QStringList{action == QStringLiteral("block") ? QStringLiteral("unblock") : QStringLiteral("block")});
            }
            QVERIFY(found);
        }
        if (uncertain) {
            QVERIFY(pair->property("inhibited").toBool());
            click(window, visual(root, QStringLiteral("systemRefresh")));
            QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 4000);
            QVERIFY(backend->property("uncertain").toBool());
        }
        root->setProperty("active", false); root->setProperty("active", true);
        QVERIFY(call(backend, "confirm")); QVERIFY(!backend->property("busy").toBool());
        QTest::qWait(80); QVERIFY(!backend->property("busy").toBool());
    }
};
QTEST_MAIN(ControlsQtTests)
#include "test-controls-qt.moc"
