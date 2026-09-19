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

class OutputsQtTests : public QObject {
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
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint());
        QCOMPARE(clicked.size(),1);
    }
    QJsonObject config() {
        QFile file(QStringLiteral(SYSTEM_PAIR_CONFIG)); if (!file.open(QIODevice::ReadOnly)) return {};
        return QJsonDocument::fromJson(file.readAll()).object();
    }
    int calls() { return config().value(QStringLiteral("calls")).toArray().size(); }
private slots:
    void initTestCase() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*"))); }
    void nativePipeline() {
        const auto doc=config(); const auto mode=doc.value(QStringLiteral("mode")).toString();
        const bool available=QStringList({"normal","v1","disabled","unknown"}).contains(mode);
        const int dumpable=prctl(PR_GET_DUMPABLE);
        QQmlEngine engine; engine.addImportPath(QStringLiteral(SYSTEM_PAIR_IMPORT)); QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Synapse.Settings.System 1.0\nSystemSection { domain: \"display\"; width: 720; height: 900; hostApiMajor: 1; active: false }",QUrl(QStringLiteral("file:///private-outputs.qml")));
        QScopedPointer<QObject> object(component.create()); QVERIFY2(object,qPrintable(component.errorString()));
        auto *root=qobject_cast<QQuickItem *>(object.data()); QVERIFY(root);
        auto *b=root->findChild<QObject *>(QStringLiteral("systemBackend")); QVERIFY(b);
        QQuickWindow window; window.resize(720,900); window.setColor(root->property("backgroundColor").value<QColor>());
        root->setParentItem(window.contentItem()); window.show(); QTest::qWait(40);
        QVERIFY(QMetaObject::invokeMethod(b,"refreshOutputs")); QCOMPARE(calls(),0);
        root->setProperty("active",true); QTRY_VERIFY_WITH_TIMEOUT(!b->property("busy").toBool(),4000);
        QVERIFY(!b->property("available").toBool()); // Backlight/D-Bus are absent in every native scenario.
        QCOMPARE(b->property("outputsReason").toString(),QStringLiteral("not-loaded")); QCOMPARE(calls(),1);
        click(window,visual(root,QStringLiteral("outputsRefresh"))); QVERIFY(b->property("busy").toBool()); QVERIFY(!root->property("canHide").toBool());
        QVERIFY(!root->property("canUnload").toBool()); QVERIFY(QMetaObject::invokeMethod(b,"refreshOutputs"));
        QTRY_VERIFY_WITH_TIMEOUT(!b->property("busy").toBool(),6000); QCOMPARE(calls(),2);
        QCOMPARE(b->property("outputsAvailable").toBool(),available); QCOMPARE(root->property("backendAvailable").toBool(),available);
        if (available) {
            const auto rows=b->property("outputsItems").toList(); QCOMPARE(rows.size(),2);
            const auto row=rows[0].toMap(); const auto id=row.value(QStringLiteral("id")).toString();
            auto *name=visual(root,QStringLiteral("outputName-")+id); QVERIFY(name && name->isVisible());
            QVERIFY(name->property("text").toString().contains(QStringLiteral("DP-1")));
            QVERIFY(!visual(root,QStringLiteral("outputApply")));
            QVERIFY(QMetaObject::invokeMethod(b,"prepare",Q_ARG(QString,id))); QVERIFY(!b->property("pending").toBool());
            QVERIFY(QMetaObject::invokeMethod(b,"confirm")); QCOMPARE(calls(),2);
            QCOMPARE(row.value(QStringLiteral("currentModeKnown")).toBool(),mode != QStringLiteral("unknown"));
            if (mode==QStringLiteral("v1")) QVERIFY(!row.value(QStringLiteral("adaptiveSyncKnown")).toBool());
            if (mode==QStringLiteral("disabled")) QVERIFY(!rows[1].toMap().value(QStringLiteral("enabled")).toBool());
            if (!doc.value(QStringLiteral("screenshot")).toString().isEmpty()) {
                QTest::qWait(60); QVERIFY(window.grabWindow().save(doc.value(QStringLiteral("screenshot")).toString()));
            }
        } else QVERIFY(b->property("outputsItems").toList().isEmpty());
        QVERIFY(root->property("canHide").toBool()); QVERIFY(!b->property("uncertain").toBool());
        const auto rows=b->property("outputsItems"); root->setProperty("accentColor",QColor(QStringLiteral("#aadd88")));
        root->setProperty("active",false); root->setProperty("active",true); QTest::qWait(40);
        QCOMPARE(calls(),2); QCOMPARE(b->property("outputsItems"),rows); QCOMPARE(prctl(PR_GET_DUMPABLE),dumpable);
        click(window,visual(root,QStringLiteral("systemRefresh"))); QTRY_VERIFY_WITH_TIMEOUT(!b->property("busy").toBool(),4000);
        QCOMPARE(calls(),3); QCOMPARE(b->property("outputsItems"),rows);
        click(window,visual(root,QStringLiteral("outputsRefresh"))); QTRY_VERIFY_WITH_TIMEOUT(!b->property("busy").toBool(),6000);
        QCOMPARE(calls(),4); QCOMPARE(prctl(PR_GET_DUMPABLE),dumpable); QVERIFY(!root->property("canUnload").toBool());
    }
};
QTEST_MAIN(OutputsQtTests)
#include "test-outputs-qt.moc"
