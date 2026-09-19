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

class RfkillQtTests : public QObject {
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
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint());
        QCOMPARE(clicked.size(), 1);
    }
    bool call(QObject *object, const char *method) { return QMetaObject::invokeMethod(object, method); }
private slots:
    void initTestCase() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*"))); }
    void nativePipeline() {
        QFile file(QStringLiteral(SYSTEM_PAIR_CONFIG)); QVERIFY(file.open(QIODevice::ReadOnly));
        const auto doc = QJsonDocument::fromJson(file.readAll()).object(); const auto mode = doc.value(QStringLiteral("mode")).toString();
        const int dumpable = prctl(PR_GET_DUMPABLE);
        QQmlEngine engine; engine.addImportPath(QStringLiteral(SYSTEM_PAIR_IMPORT)); QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Synapse.Settings.System 1.0\nSystemSection { domain: \"bluetooth\"; width: 720; height: 880; hostApiMajor: 1; active: false }", QUrl(QStringLiteral("file:///private-rfkill.qml")));
        QScopedPointer<QObject> object(component.create()); QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data()); QVERIFY(root);
        auto *backend = root->findChild<QObject *>(QStringLiteral("systemBackend")); QVERIFY(backend);
        auto *pair = root->findChild<QObject *>(QStringLiteral("bluetoothPairing")); QVERIFY(pair);
        QQuickWindow window; window.resize(720, 880); window.setColor(root->property("backgroundColor").value<QColor>());
        root->setParentItem(window.contentItem()); window.show(); QTest::qWait(40);
        QVERIFY(call(backend,"refreshRfkill")); QCOMPARE(backend->property("rfkillReason").toString(), QStringLiteral("not-loaded"));
        root->setProperty("active",true); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(),4000);
        QVERIFY(!backend->property("available").toBool()); // BlueZ is absent in EVERY scenario.
        QCOMPARE(backend->property("rfkillReason").toString(),QStringLiteral("not-loaded"));
        click(window,visual(root,QStringLiteral("rfkillRefresh"))); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(),4000);
        if (mode == QStringLiteral("denied")) {
            QVERIFY(!backend->property("rfkillAvailable").toBool()); QVERIFY(backend->property("rfkillItems").toList().isEmpty());
            QCOMPARE(backend->property("rfkillReason").toString(),QStringLiteral("access-denied")); return;
        }
        QVERIFY(backend->property("rfkillAvailable").toBool());
        const auto rows = backend->property("rfkillItems").toList(); QCOMPARE(rows.size(),2);
        const auto row = rows.first().toMap(); const auto id = row.value(QStringLiteral("id")).toString();
        auto *prepare = visual(root,QStringLiteral("rfkillPrepare-")+id); QVERIFY(prepare);
        const bool disabled = mode == QStringLiteral("hard") || mode == QStringLiteral("hard-owner") || mode == QStringLiteral("v1") || mode == QStringLiteral("permission");
        QCOMPARE(prepare->isEnabled(),!disabled);
        const auto screenshot = doc.value(QStringLiteral("screenshot")).toString();
        if (!screenshot.isEmpty()) { QTest::qWait(60); QVERIFY(window.grabWindow().save(screenshot)); }
        if (disabled) {
            QVERIFY(QMetaObject::invokeMethod(backend,"prepareRfkill",Q_ARG(QString,id))); QVERIFY(!backend->property("busy").toBool());
            QVERIFY(!backend->property("pending").toBool()); QCOMPARE(prctl(PR_GET_DUMPABLE),dumpable); return;
        }
        click(window,prepare); QTRY_VERIFY_WITH_TIMEOUT(backend->property("pending").toBool(),4000);
        QCOMPARE(backend->property("confirmationControl").toString(),QStringLiteral("rfkill-unblock"));
        QVERIFY(pair->property("inhibited").toBool()); QVERIFY(!root->property("canHide").toBool()); QVERIFY(!root->property("canUnload").toBool());
        QVERIFY(call(backend,"confirm")); QVERIFY(backend->property("pending").toBool());
        QVERIFY(call(backend,"armConfirmation")); root->setProperty("active",false); root->setProperty("active",true);
        QVERIFY(call(backend,"confirm")); QVERIFY(backend->property("pending").toBool());
        root->setProperty("accentColor",QColor(QStringLiteral("#aadd88")));
        auto *effects=visual(root,QStringLiteral("bluetoothControlEffects")); QVERIFY(effects && effects->isVisible());
        QVERIFY(effects->property("text").toString().contains(QStringLiteral("hardware"),Qt::CaseInsensitive));
        if (mode == QStringLiteral("cancel-plan")) {
            click(window,visual(root,QStringLiteral("systemCancel"))); QVERIFY(call(backend,"confirm")); QVERIFY(!backend->property("pending").toBool()); return;
        }
        click(window,visual(root,QStringLiteral("systemConfirm"))); QVERIFY(backend->property("busy").toBool());
        QVERIFY(!root->property("canHide").toBool()); QVERIFY(pair->property("inhibited").toBool()); QVERIFY(call(backend,"confirm"));
        QVERIFY(QMetaObject::invokeMethod(pair,"prepare",Q_ARG(QString,id))); QVERIFY(!pair->property("busy").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(),6000);
        const bool uncertain = mode != QStringLiteral("apply"); QCOMPARE(backend->property("uncertain").toBool(),uncertain);
        QCOMPARE(backend->property("rfkillOutcome").toString(),uncertain ? QStringLiteral("uncertain") : QStringLiteral("applied"));
        QVERIFY(root->property("canHide").toBool()); QVERIFY(!root->property("canUnload").toBool()); QCOMPARE(prctl(PR_GET_DUMPABLE),dumpable);
        if (!uncertain) QVERIFY(visual(root,QStringLiteral("rfkillOutcome"))->isVisible());
        click(window,visual(root,QStringLiteral("rfkillRefresh"))); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(),4000);
        QCOMPARE(backend->property("uncertain").toBool(),uncertain);
        click(window,visual(root,QStringLiteral("systemRefresh"))); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(),4000);
        QCOMPARE(backend->property("uncertain").toBool(),uncertain);
        root->setProperty("active",false); root->setProperty("active",true); QVERIFY(call(backend,"confirm")); QTest::qWait(60);
        QVERIFY(!backend->property("busy").toBool()); QCOMPARE(prctl(PR_GET_DUMPABLE),dumpable);
    }
};
QTEST_MAIN(RfkillQtTests)
#include "test-rfkill-qt.moc"
