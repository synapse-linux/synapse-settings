// SPDX-License-Identifier: MIT
#include "../gui/scheduler_adapter.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

class TestSchedulerAdapter : public QObject {
  Q_OBJECT
private slots:
  void fullRefreshPlanAndApply() {
    const QString settingsBin = QString::fromLocal8Bit(qgetenv("TEST_SETTINGS_BIN"));
    const QString schedulerBin = QString::fromLocal8Bit(qgetenv("TEST_SCHEDULER_BIN"));
    QVERIFY(!settingsBin.isEmpty());
    QVERIFY(!schedulerBin.isEmpty());

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString sysfs = tmp.filePath(QStringLiteral("sysfs"));
    const QString binDir = tmp.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(sysfs + QStringLiteral("/root")));
    QVERIFY(QDir().mkpath(binDir));

    {
      QFile f(sysfs + QStringLiteral("/state"));
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("disabled\n");
    }
    const QString scxctl = binDir + QStringLiteral("/scxctl");
    {
      QFile f(scxctl);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("#!/bin/sh\nset -eu\nSYSFS=\"");
      f.write(sysfs.toUtf8());
      f.write("\"\nprintf 'enabled\\n' > \"$SYSFS/state\"\nprintf 'lavd_1.0\\n' > \"$SYSFS/root/ops\"\n");
      f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
    {
      QFile f(binDir + QStringLiteral("/scx_lavd"));
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("#!/bin/sh\nexit 0\n");
      f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
    const QString lockPath = tmp.filePath(QStringLiteral("composition.lock.json"));
    {
      QFile f(lockPath);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("{\"schema\":1,\"kernel\":{\"layer_id\":\"kernel.cachyos.bore\",\"variant\":\"cachyos-bore\"}}\n");
    }

    qputenv("SYNAPSE_SETTINGS_TEST_SCHEDULER_BIN", schedulerBin.toUtf8());
    qputenv("SYNAPSE_SCHED_TEST_SYSFS", sysfs.toUtf8());
    qputenv("SYNAPSE_SCHED_TEST_SCXCTL", scxctl.toUtf8());
    qputenv("SYNAPSE_SCHED_TEST_BINDIR", binDir.toUtf8());
    qputenv("SYNAPSE_SCHED_TEST_LOCK", lockPath.toUtf8());

    SynapseSchedulerAdapter adapter;
    adapter.setSettingsBinaryForTest(settingsBin);

    QVERIFY(adapter.refresh());
    QCOMPARE(adapter.status(), QStringLiteral("ok"));
    QCOMPARE(adapter.kernelLayerId(), QStringLiteral("kernel.cachyos.bore"));
    QCOMPARE(adapter.schedExtSupported(), true);
    QCOMPARE(adapter.schedExtState(), QStringLiteral("disabled"));
    QCOMPARE(adapter.canApply(), false);

    // Reject unknown preset without invoking apply
    QVERIFY(!adapter.requestPlan(QStringLiteral("nonexistent")));
    QCOMPARE(adapter.status(), QStringLiteral("rejected"));
    QCOMPARE(adapter.canApply(), false);

    // Valid plan -> confirmApply keeps planSha256 internal to C++
    QVERIFY(adapter.requestPlan(QStringLiteral("desktop-interactive")));
    QCOMPARE(adapter.status(), QStringLiteral("planned"));
    QCOMPARE(adapter.plannedPreset(), QStringLiteral("desktop-interactive"));
    QCOMPARE(adapter.canApply(), true);

    QVERIFY(adapter.confirmApply());
    QCOMPARE(adapter.status(), QStringLiteral("applied"));
    QCOMPARE(adapter.schedExtState(), QStringLiteral("enabled"));
    QCOMPARE(adapter.activeOps(), QStringLiteral("lavd_1.0"));
    QCOMPARE(adapter.canApply(), false);
  }
};

QTEST_GUILESS_MAIN(TestSchedulerAdapter)
#include "test_scheduler_adapter.moc"
