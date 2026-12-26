// SPDX-License-Identifier: MIT
#include "scheduler_adapter.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>

namespace {
constexpr qint64 kMaxOutputBytes = 65536;
constexpr int kTimeoutMs = 5000;

QProcessEnvironment restrictedEnvironment() {
  QProcessEnvironment env;
  env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
  env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
  env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
#ifdef SYNAPSE_SETTINGS_GUI_TEST_HOOKS
  for (const char *name : {
           "LD_LIBRARY_PATH",
           "SYNAPSE_SETTINGS_TEST_SCHEDULER_BIN",
           "SYNAPSE_SCHED_TEST_SYSFS",
           "SYNAPSE_SCHED_TEST_SCXCTL",
           "SYNAPSE_SCHED_TEST_BINDIR",
           "SYNAPSE_SCHED_TEST_LOCK",
           "SYNAPSE_SCHED_TEST_TIMEOUT_MS",
       }) {
    const QByteArray value = qgetenv(name);
    if (!value.isEmpty() && value.size() < 4096 && !value.contains('\0')) {
      env.insert(QString::fromLatin1(name), QString::fromLocal8Bit(value));
    }
  }
#endif
  return env;
}

bool isAllowedPreset(const QString &preset) {
  return preset == QLatin1String("default-kernel") ||
         preset == QLatin1String("desktop-interactive") ||
         preset == QLatin1String("low-power-mobile") ||
         preset == QLatin1String("local-ai-unified");
}
} // namespace

SynapseSchedulerAdapter::SynapseSchedulerAdapter(QObject *parent)
    : QObject(parent),
      settingsBin_(QStringLiteral("/usr/bin/synapse-settings")),
      status_(QStringLiteral("unavailable")),
      schedExtState_(QStringLiteral("unsupported")),
      activePreset_(QStringLiteral("unknown")) {}

void SynapseSchedulerAdapter::clearPlan() {
  plannedPreset_.clear();
  pendingPlanSha256_.clear();
  emit changed();
}

bool SynapseSchedulerAdapter::refresh() {
  plannedPreset_.clear();
  pendingPlanSha256_.clear();
  return runCommand({QStringLiteral("scheduler"), QStringLiteral("status"),
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("status"));
}

bool SynapseSchedulerAdapter::requestPlan(const QString &preset) {
  plannedPreset_.clear();
  pendingPlanSha256_.clear();
  if (!isAllowedPreset(preset)) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Unsupported scheduler preset.");
    emit changed();
    return false;
  }
  return runCommand({QStringLiteral("scheduler"), QStringLiteral("plan"),
                     QStringLiteral("--preset"), preset,
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("plan"));
}

bool SynapseSchedulerAdapter::confirmApply() {
  if (!canApply()) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("No pending scheduler plan to apply.");
    emit changed();
    return false;
  }
  const QString preset = plannedPreset_;
  const QString sha = pendingPlanSha256_;
  plannedPreset_.clear();
  pendingPlanSha256_.clear();
  return runCommand({QStringLiteral("scheduler"), QStringLiteral("apply"),
                     QStringLiteral("--preset"), preset,
                     QStringLiteral("--confirm"), sha,
                     QStringLiteral("--ack"), QStringLiteral("synapse-settings/scheduler-scx/v1"),
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("apply"));
}

bool SynapseSchedulerAdapter::runCommand(const QStringList &args, const QString &expectedOp) {
  QProcess proc;
  proc.setProgram(settingsBin_);
  proc.setArguments(args);
  proc.setProcessEnvironment(restrictedEnvironment());
  proc.setProcessChannelMode(QProcess::SeparateChannels);
  proc.start();
  if (!proc.waitForStarted(kTimeoutMs)) {
    status_ = QStringLiteral("unavailable");
    diagnostic_ = QStringLiteral("Unable to start synapse-settings backend.");
    emit changed();
    return false;
  }
  if (!proc.waitForFinished(kTimeoutMs)) {
    proc.kill();
    proc.waitForFinished(1000);
    status_ = QStringLiteral("unavailable");
    diagnostic_ = QStringLiteral("synapse-settings scheduler timed out.");
    emit changed();
    return false;
  }

  const QByteArray raw = proc.readAllStandardOutput();
  if (raw.isEmpty() || raw.size() > kMaxOutputBytes) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Invalid or oversized scheduler response.");
    emit changed();
    return false;
  }

  QJsonParseError err{};
  const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Malformed JSON from synapse-settings scheduler.");
    emit changed();
    return false;
  }

  const QJsonObject root = doc.object();
  if (root.value(QStringLiteral("schema")).toString() != QLatin1String("synapse.scheduler.scx/v1") ||
      root.value(QStringLiteral("operation")).toString() != expectedOp) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Schema or operation mismatch.");
    emit changed();
    return false;
  }

  status_ = root.value(QStringLiteral("status")).toString();
  diagnostic_ = root.value(QStringLiteral("diagnostic")).toString();

  const QJsonObject kobj = root.value(QStringLiteral("kernel")).toObject();
  kernelRelease_ = kobj.value(QStringLiteral("release")).toString();
  kernelLayerId_ = kobj.value(QStringLiteral("layerId")).toString();
  kernelVariant_ = kobj.value(QStringLiteral("variant")).toString();

  const QJsonObject sobj = root.value(QStringLiteral("schedExt")).toObject();
  schedExtSupported_ = sobj.value(QStringLiteral("supported")).toBool(false);
  schedExtState_ = sobj.value(QStringLiteral("state")).toString();
  activeOps_ = sobj.value(QStringLiteral("ops")).toString();
  scxLoaderAvailable_ = sobj.value(QStringLiteral("scxLoaderAvailable")).toBool(false);
  activePreset_ = sobj.value(QStringLiteral("activePreset")).toString();

  availableSchedulers_.clear();
  const QJsonArray arr = sobj.value(QStringLiteral("availableSchedulers")).toArray();
  for (const QJsonValue &v : arr) {
    if (v.isString()) availableSchedulers_.append(v.toString());
  }

  if (expectedOp == QLatin1String("plan") && status_ == QLatin1String("planned")) {
    const QJsonObject pobj = root.value(QStringLiteral("plan")).toObject();
    const QString preset = pobj.value(QStringLiteral("preset")).toString();
    const QString sha = pobj.value(QStringLiteral("planSha256")).toString();
    if (isAllowedPreset(preset) && sha.size() == 64) {
      plannedPreset_ = preset;
      pendingPlanSha256_ = sha;
    }
  }

  emit changed();
  return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
}
