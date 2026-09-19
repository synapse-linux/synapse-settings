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

class ScanQtTests : public QObject {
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
        const auto point = item->mapToScene(QPointF(item->width()/2, item->height()/2));
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, point.toPoint()); QCOMPARE(clicked.size(), 1);
    }
    bool call(QObject *object, const char *method) { return QMetaObject::invokeMethod(object, method); }
private slots:
    void initTestCase() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*"))); }
    void nativePipeline() {
        QFile file(QStringLiteral(SYSTEM_PAIR_CONFIG)); QVERIFY(file.open(QIODevice::ReadOnly));
        const auto doc = QJsonDocument::fromJson(file.readAll()).object();
        const auto mode = doc.value(QStringLiteral("mode")).toString();
        const int dumpable = prctl(PR_GET_DUMPABLE);
        QQmlEngine engine; engine.addImportPath(QStringLiteral(SYSTEM_PAIR_IMPORT)); QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Synapse.Settings.System 1.0\nSystemSection { domain: \"bluetooth\"; width: 720; height: 880; hostApiMajor: 1; active: false }", QUrl(QStringLiteral("file:///private-scan.qml")));
        QScopedPointer<QObject> object(component.create()); QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data()); QVERIFY(root);
        auto *backend = root->findChild<QObject *>(QStringLiteral("systemBackend")); QVERIFY(backend);
        auto *pair = root->findChild<QObject *>(QStringLiteral("bluetoothPairing")); QVERIFY(pair);
        QQuickWindow window; window.resize(720, 880); window.setColor(root->property("backgroundColor").value<QColor>()); root->setParentItem(window.contentItem()); window.show(); QTest::qWait(40);
        QVERIFY(backend->property("items").toList().isEmpty()); QVERIFY(call(backend, "cancelScan")); root->setProperty("active", true);
        QTRY_VERIFY_WITH_TIMEOUT(backend->property("available").toBool(), 4000);
        QTRY_VERIFY_WITH_TIMEOUT(visual(root, QStringLiteral("systemPrepare")), 2000);
        click(window, visual(root, QStringLiteral("systemPrepare")));
        QTRY_VERIFY_WITH_TIMEOUT(backend->property("pending").toBool(), 4000);
        QCOMPARE(backend->property("confirmationControl").toString(), QStringLiteral("scan"));
        QVERIFY(pair->property("inhibited").toBool()); QVERIFY(!root->property("canHide").toBool()); QVERIFY(!root->property("canUnload").toBool());
        QVERIFY(call(backend, "confirm")); QVERIFY(backend->property("pending").toBool());
        QVERIFY(call(backend, "armConfirmation")); root->setProperty("active", false); root->setProperty("active", true);
        QVERIFY(call(backend, "confirm")); QVERIFY(backend->property("pending").toBool());
        root->setProperty("accentColor", QColor(QStringLiteral("#aadd88")));
        auto *effects = visual(root, QStringLiteral("bluetoothControlEffects")); QVERIFY(effects && effects->isVisible());
        QVERIFY(effects->property("text").toString().contains(QStringLiteral("BlueZ")));
        if (mode == QStringLiteral("cancel-plan")) {
            click(window, visual(root, QStringLiteral("systemCancel"))); QVERIFY(!backend->property("pending").toBool());
            QVERIFY(call(backend, "confirm")); QCOMPARE(prctl(PR_GET_DUMPABLE), dumpable); return;
        }
        click(window, visual(root, QStringLiteral("systemConfirm"))); QVERIFY(backend->property("busy").toBool());
        QVERIFY(backend->property("scanRunning").toBool()); QVERIFY(!root->property("canHide").toBool());
        QVERIFY(call(backend, "confirm")); QVERIFY(pair->property("inhibited").toBool());
        QVERIFY(QMetaObject::invokeMethod(pair, "prepare", Q_ARG(QString, QString(64, QLatin1Char('a'))))); QVERIFY(!pair->property("busy").toBool());
        const bool cancel = mode == QStringLiteral("cancel") || mode == QStringLiteral("stop-error");
        if (cancel) {
            QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(doc.value(QStringLiteral("startedMarker")).toString()), 3000);
            const auto screenshot = doc.value(QStringLiteral("screenshot")).toString();
            if (!screenshot.isEmpty()) { QTest::qWait(40); QVERIFY(window.grabWindow().save(screenshot)); }
            click(window, visual(root, QStringLiteral("systemScanStop")));
            QVERIFY(backend->property("scanStopRequested").toBool()); QVERIFY(call(backend, "cancelScan"));
            QVERIFY(backend->property("busy").toBool()); QVERIFY(!root->property("canHide").toBool());
        }
        QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 14000);
        const bool uncertain = mode == QStringLiteral("stop-error") || mode == QStringLiteral("start-timeout");
        QCOMPARE(backend->property("uncertain").toBool(), uncertain);
        QCOMPARE(backend->property("scanOutcome").toString(), uncertain ? QStringLiteral("uncertain") : cancel ? QStringLiteral("cancelled") : QStringLiteral("complete"));
        QVERIFY(root->property("canHide").toBool()); QVERIFY(!root->property("canUnload").toBool());
        QVERIFY(!backend->property("scanRunning").toBool()); QCOMPARE(prctl(PR_GET_DUMPABLE), dumpable);
        if (!uncertain) QVERIFY(visual(root, QStringLiteral("systemScanOutcome"))->isVisible());
        click(window, visual(root, QStringLiteral("systemRefresh"))); QTRY_VERIFY_WITH_TIMEOUT(!backend->property("busy").toBool(), 4000);
        QCOMPARE(backend->property("uncertain").toBool(), uncertain);
        bool shared = false;
        for (const auto &row : backend->property("items").toList()) if (row.toMap().value(QStringLiteral("kind")) == QStringLiteral("adapter")) shared = row.toMap().value(QStringLiteral("discovering")).toBool();
        QVERIFY(shared); // the independent synthetic client's discovery is still active
        root->setProperty("active", false); root->setProperty("active", true);
        QVERIFY(call(backend, "confirm")); QVERIFY(call(backend, "cancelScan")); QTest::qWait(60); QVERIFY(!backend->property("busy").toBool());
    }
};
QTEST_MAIN(ScanQtTests)
#include "test-scan-qt.moc"
