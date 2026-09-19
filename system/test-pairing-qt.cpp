// SPDX-License-Identifier: MIT
#include <QtTest>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QColor>
#include <sys/prctl.h>
#include <sys/resource.h>

class PairingQtTests : public QObject {
    Q_OBJECT
    QQuickItem *visual(QQuickItem *item, const QString &name) {
        if(item->objectName()==name)return item;
        for(auto *child:item->childItems())if(auto *found=visual(child,name))return found;
        return nullptr;
    }
    void click(QQuickWindow &window,QQuickItem *item) {
        QVERIFY(item); QVERIFY(item->isVisible()); QVERIFY(item->isEnabled());
        // A prompt changes the layout and the visible button set. Target the
        // rendered/polished frame, not coordinates from its previous layout.
        // No framebuffer or displayed secret is captured.
        QSignalSpy frame(&window,&QQuickWindow::frameSwapped);window.update();QVERIFY(frame.wait(1500));
        QVERIFY(item->width()>0 && item->height()>0);
        QSignalSpy clicked(item,SIGNAL(clicked()));QVERIFY(clicked.isValid());
        QTest::mouseClick(&window,Qt::LeftButton,Qt::NoModifier,item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint());
        QCOMPARE(clicked.size(),1);
    }
    bool call(QObject *object,const char *method) { return QMetaObject::invokeMethod(object,method); }
private slots:
    void initTestCase(){QTest::failOnWarning(QRegularExpression(QStringLiteral(".*")));}
    void nativePipeline(){
        QFile config(QStringLiteral(SYSTEM_PAIR_CONFIG)); QVERIFY(config.open(QIODevice::ReadOnly));
        auto doc=QJsonDocument::fromJson(config.readAll()).object();
        const auto mode=doc.value(QStringLiteral("mode")).toString();
        QQmlEngine engine; engine.addImportPath(QStringLiteral(SYSTEM_PAIR_IMPORT));
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Synapse.Settings.System 1.0\nSystemSection { domain: \"bluetooth\"; width: 720; height: 780; hostApiMajor: 1; active: false }",QUrl(QStringLiteral("file:///private-pairing.qml")));
        QScopedPointer<QObject> object(component.create()); QVERIFY2(object, qPrintable(component.errorString()));
        auto *root=qobject_cast<QQuickItem *>(object.data()); QVERIFY(root);
        auto *pair=root->findChild<QObject *>(QStringLiteral("bluetoothPairing")); QVERIFY(pair);
        auto *backend=root->findChild<QObject *>(QStringLiteral("systemBackend")); QVERIFY(backend);
        QQuickWindow window; window.resize(720,780); window.setColor(root->property("backgroundColor").value<QColor>());
        root->setParentItem(window.contentItem()); window.show();
        QTest::qWait(40);
        QVERIFY(call(pair,"confirm")); QVERIFY(!pair->property("busy").toBool());
        QVERIFY(!pair->property("active").toBool());
        QVERIFY(backend->property("items").toList().isEmpty());
        QVERIFY(root->setProperty("active",true));
        QTRY_VERIFY_WITH_TIMEOUT(backend->property("available").toBool(),4000);
        QTRY_VERIFY_WITH_TIMEOUT(visual(root,QStringLiteral("systemPairPrepare")),1000);
        click(window,visual(root,QStringLiteral("systemPairPrepare")));
        if(mode==QStringLiteral("cancel-planning")){
            QVERIFY(pair->property("busy").toBool()); QVERIFY(call(pair,"cancel"));
            QTRY_VERIFY_WITH_TIMEOUT(!pair->property("busy").toBool(),4000);
            QVERIFY(!pair->property("pending").toBool()); QVERIFY(call(pair,"confirm"));
            QTest::qWait(100); QVERIFY(!pair->property("pending").toBool()); return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(pair->property("pending").toBool(),4000);
        QVERIFY(!root->property("canHide").toBool()); QVERIFY(!root->property("canUnload").toBool());
        QVERIFY(call(pair,"confirm")); QVERIFY(pair->property("pending").toBool());
        QVERIFY(call(pair,"arm")); QVERIFY(root->setProperty("active",false));
        QVERIFY(root->setProperty("active",true)); QVERIFY(call(pair,"confirm"));
        QVERIFY(pair->property("pending").toBool()); QVERIFY(!pair->property("busy").toBool());
        if(mode==QStringLiteral("cancel-plan")){
            click(window,visual(root,QStringLiteral("pairCancel")));
            QVERIFY(!pair->property("pending").toBool()); QVERIFY(root->property("canHide").toBool());
            QVERIFY(call(pair,"confirm")); QVERIFY(!pair->property("busy").toBool()); return;
        }
        click(window,visual(root,QStringLiteral("pairConfirm")));
        QVERIFY(pair->property("busy").toBool()); QVERIFY(!root->property("canHide").toBool());
        QCOMPARE(prctl(PR_GET_DUMPABLE),0);
        struct rlimit limit{}; QVERIFY(getrlimit(RLIMIT_CORE,&limit)==0); QCOMPARE(limit.rlim_cur,rlim_t(0));
        const auto expectedPrompt=(mode==QStringLiteral("hide")||mode==QStringLiteral("cancel")||mode==QStringLiteral("timeout"))?QStringLiteral("pin"):mode;
        QTRY_COMPARE_WITH_TIMEOUT(pair->property("promptKind").toString(),expectedPrompt,4000);
        auto *input=visual(root,QStringLiteral("pairSecretInput")); QVERIFY(input);
        const auto promptScreenshot=doc.value(QStringLiteral("promptScreenshot")).toString();
        if(!promptScreenshot.isEmpty()){
            QVERIFY(input->property("text").toString().isEmpty()); QVERIFY(pair->property("displayCode").toString().isEmpty());
            QTest::qWait(30); QVERIFY(window.grabWindow().save(promptScreenshot));
        }
        if(mode.startsWith(QStringLiteral("display-"))||mode==QStringLiteral("confirmation")){
            const auto wanted=mode==QStringLiteral("display-pin")?QStringLiteral("SyntheticPin7"):QStringLiteral("470291");
            QVERIFY(pair->property("displayCode").toString()==wanted);
            if(mode==QStringLiteral("display-passkey"))QTRY_COMPARE(pair->property("entered").toInt(),6);
        }
        if(expectedPrompt==QStringLiteral("pin")||expectedPrompt==QStringLiteral("passkey")){
            input->forceActiveFocus();
            const auto keys=expectedPrompt==QStringLiteral("passkey")?QByteArray("470291"):QByteArray("SyntheticPin7");
            for(char key:keys)QTest::keyClick(&window,key);
            QVERIFY(!input->property("text").toString().isEmpty());
            QVERIFY(input->property("canUndo").toBool());
        }
        if(mode==QStringLiteral("hide")){
            // A press armed against this prompt is invalid after deactivation/reactivation.
            QVERIFY(call(pair,"arm")); QVERIFY(root->setProperty("active",false)); QVERIFY(root->setProperty("active",true));
            bool sent=true; QVERIFY(QMetaObject::invokeMethod(pair,"respond",Q_RETURN_ARG(bool,sent),Q_ARG(QString,QStringLiteral("SyntheticPin7")))); QVERIFY(!sent);
        }else if(mode==QStringLiteral("cancel"))click(window,visual(root,QStringLiteral("pairCancel")));
        else if(mode!=QStringLiteral("timeout")&&!mode.startsWith(QStringLiteral("display-"))){
            bool sent=true; QVERIFY(QMetaObject::invokeMethod(pair,"respond",Q_RETURN_ARG(bool,sent),Q_ARG(QString,QString()))); QVERIFY(!sent);
            click(window,visual(root,QStringLiteral("pairRespond")));
        }
        QTRY_VERIFY_WITH_TIMEOUT(!pair->property("busy").toBool(),6000);
        QTRY_VERIFY_WITH_TIMEOUT(root->property("canHide").toBool(),4000);
        QVERIFY(input->property("text").toString().isEmpty()); QVERIFY(!input->property("canUndo").toBool());
        QVERIFY(!input->property("canRedo").toBool());
        QVERIFY(QMetaObject::invokeMethod(input,"undo")); QVERIFY(input->property("text").toString().isEmpty());
        QVERIFY(pair->property("displayCode").toString().isEmpty()); QCOMPARE(pair->property("promptKind").toString(),QStringLiteral("none"));
        const bool uncertain=mode==QStringLiteral("hide")||mode==QStringLiteral("cancel")||mode==QStringLiteral("timeout");
        QCOMPARE(pair->property("uncertain").toBool(),uncertain);
        QCOMPARE(pair->property("status").toString(),uncertain?QStringLiteral("uncertain"):QStringLiteral("paired"));
        if(uncertain){
            click(window,visual(root,QStringLiteral("systemRefresh")));
            QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(),4000);
            QVERIFY(pair->property("uncertain").toBool());
        }
        QVERIFY(root->setProperty("active",false)); QVERIFY(root->setProperty("active",true));
        QVERIFY(call(pair,"confirm")); QVERIFY(!pair->property("busy").toBool());
        QVERIFY(call(pair,"cancel"));
        if(uncertain)QCOMPARE(pair->property("status").toString(),QStringLiteral("uncertain"));
        const auto screenshot=doc.value(QStringLiteral("screenshot")).toString();
        if(!screenshot.isEmpty()){QTest::qWait(60);QVERIFY(window.grabWindow().save(screenshot));}
    }
};
QTEST_MAIN(PairingQtTests)
#include "test-pairing-qt.moc"
