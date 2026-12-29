// SPDX-License-Identifier: MIT
#include "network_adapter.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QVariantMap>

namespace {
constexpr qint64 kMaxOutputBytes = 262144;
constexpr int kTimeoutMs = 6000;

QProcessEnvironment restrictedNetEnv() {
  QProcessEnvironment env;
  env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
  env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
  env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
  const QByteArray sysBus = qgetenv("DBUS_SYSTEM_BUS_ADDRESS");
  if (!sysBus.isEmpty() && sysBus.size() < 4096 && !sysBus.contains('\0'))
    env.insert(QStringLiteral("DBUS_SYSTEM_BUS_ADDRESS"), QString::fromLocal8Bit(sysBus));
#ifdef SYNAPSE_SETTINGS_GUI_TEST_HOOKS
  for (const char *name : {
           "LD_LIBRARY_PATH",
           "DBUS_SESSION_BUS_ADDRESS",
           "SYNAPSE_SETTINGS_TEST_NM_BUS",
           "SYNAPSE_SETTINGS_TEST_SYS_NET",
           "SYNAPSE_SETTINGS_TEST_DUAL_WLAN_STATE",
           "SYNAPSE_SETTINGS_TEST_DUAL_WLAN_BIN",
       }) {
    const QByteArray v = qgetenv(name);
    if (!v.isEmpty() && v.size() < 4096 && !v.contains('\0'))
      env.insert(QString::fromLatin1(name), QString::fromLocal8Bit(v));
  }
#endif
  return env;
}

bool isValidAction(const QString &action) {
  return action == QLatin1String("wifi-toggle") ||
         action == QLatin1String("dual-wlan-toggle") ||
         action == QLatin1String("connect-profile") ||
         action == QLatin1String("disconnect-device") ||
         action == QLatin1String("connect-wifi") ||
         action == QLatin1String("forget-profile") ||
         action == QLatin1String("set-autoconnect");
}
} // namespace

SynapseNetworkAdapter::SynapseNetworkAdapter(QObject *parent)
    : QObject(parent),
      settingsBin_(QStringLiteral("/usr/bin/synapse-settings")),
      status_(QStringLiteral("unavailable")),
      managerState_(QStringLiteral("unknown")),
      connectivity_(QStringLiteral("unknown")) {}

void SynapseNetworkAdapter::clearPlan() {
  plannedAction_.clear();
  plannedTargetId_.clear();
  plannedDeviceId_.clear();
  plannedHasBool_ = false;
  plannedBoolValue_ = false;
  planRequiresSecret_ = false;
  pendingPlanSha256_.clear();
  emit changed();
}

bool SynapseNetworkAdapter::refresh() {
  clearPlan();
  return runCommand({QStringLiteral("network"), QStringLiteral("status"),
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("status"));
}

bool SynapseNetworkAdapter::requestScan(const QString &deviceId) {
  if (deviceId.isEmpty() || deviceId.size() > 32) return false;
  return runCommand({QStringLiteral("network"), QStringLiteral("scan"),
                     QStringLiteral("--device"), deviceId,
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("scan"));
}

bool SynapseNetworkAdapter::requestPlan(const QString &action, const QString &targetId) {
  clearPlan();
  if (!isValidAction(action) || targetId.isEmpty() || targetId.size() > 64) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Invalid network action or target.");
    emit changed();
    return false;
  }
  return runCommand({QStringLiteral("network"), QStringLiteral("plan"),
                     QStringLiteral("--action"), action,
                     QStringLiteral("--target"), targetId,
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("plan"));
}

bool SynapseNetworkAdapter::requestPlanOnDevice(const QString &action,
                                                const QString &targetId,
                                                const QString &deviceId) {
  clearPlan();
  if (!isValidAction(action) || targetId.isEmpty() || targetId.size() > 64 ||
      deviceId.isEmpty() || deviceId.size() > 32) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Invalid network action, target, or device.");
    emit changed();
    return false;
  }
  return runCommand({QStringLiteral("network"), QStringLiteral("plan"),
                     QStringLiteral("--action"), action,
                     QStringLiteral("--target"), targetId,
                     QStringLiteral("--device"), deviceId,
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("plan"));
}

bool SynapseNetworkAdapter::requestBoolPlan(const QString &action, const QString &targetId, bool value) {
  clearPlan();
  if (!isValidAction(action) || targetId.isEmpty() || targetId.size() > 64) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Invalid network action or target.");
    emit changed();
    return false;
  }
  return runCommand({QStringLiteral("network"), QStringLiteral("plan"),
                     QStringLiteral("--action"), action,
                     QStringLiteral("--target"), targetId,
                     QStringLiteral("--value"), value ? QStringLiteral("true") : QStringLiteral("false"),
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("plan"));
}

bool SynapseNetworkAdapter::confirmApply(const QString &secret) {
  if (!canApply()) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("No pending network plan to apply.");
    emit changed();
    return false;
  }
  const QString action = plannedAction_;
  const QString target = plannedTargetId_;
  const QString devId = plannedDeviceId_;
  const bool hasBool = plannedHasBool_;
  const bool boolVal = plannedBoolValue_;
  const bool needsSecret = planRequiresSecret_;
  const QString sha = pendingPlanSha256_;
  clearPlan();

  QStringList args = {
      QStringLiteral("network"),
      QStringLiteral("apply"),
      QStringLiteral("--action"),
      action,
      QStringLiteral("--target"),
      target,
  };
  if (!devId.isEmpty()) {
    args << QStringLiteral("--device") << devId;
  }
  if (hasBool) {
    args << QStringLiteral("--value")
         << (boolVal ? QStringLiteral("true") : QStringLiteral("false"));
  }
  QByteArray secretBytes;
  if (needsSecret) {
    args << QStringLiteral("--secret-stdin");
    secretBytes = secret.toUtf8();
    secretBytes.append('\n');
  }
  args << QStringLiteral("--confirm") << sha
       << QStringLiteral("--ack") << QStringLiteral("synapse-settings/network/v1")
       << QStringLiteral("--format") << QStringLiteral("json");

  const bool ok = runCommand(args, QStringLiteral("apply"),
                             needsSecret ? &secretBytes : nullptr);
  if (!secretBytes.isEmpty()) secretBytes.fill('\0');
  return ok;
}

bool SynapseNetworkAdapter::runCommand(const QStringList &args, const QString &expectedOp,
                                       const QByteArray *stdinSecret) {
  QProcess proc;
  proc.setProgram(settingsBin_);
  proc.setArguments(args);
  proc.setProcessEnvironment(restrictedNetEnv());
  proc.setProcessChannelMode(QProcess::SeparateChannels);
  proc.start();
  if (!proc.waitForStarted(kTimeoutMs)) {
    status_ = QStringLiteral("unavailable");
    diagnostic_ = QStringLiteral("Unable to start synapse-settings network backend.");
    emit changed();
    return false;
  }
  if (stdinSecret != nullptr) {
    proc.write(*stdinSecret);
  }
  proc.closeWriteChannel();

  if (!proc.waitForFinished(kTimeoutMs)) {
    proc.kill();
    proc.waitForFinished(1000);
    status_ = QStringLiteral("unavailable");
    diagnostic_ = QStringLiteral("synapse-settings network timed out.");
    emit changed();
    return false;
  }

  const QByteArray raw = proc.readAllStandardOutput();
  if (raw.isEmpty() || raw.size() > kMaxOutputBytes) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Invalid or oversized network response.");
    emit changed();
    return false;
  }

  QJsonParseError err{};
  const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Malformed JSON from synapse-settings network.");
    emit changed();
    return false;
  }

  const QJsonObject root = doc.object();
  if (root.value(QStringLiteral("schema")).toString() != QLatin1String("synapse.settings.network/v1") ||
      root.value(QStringLiteral("operation")).toString() != expectedOp) {
    status_ = QStringLiteral("rejected");
    diagnostic_ = QStringLiteral("Network schema or operation mismatch.");
    emit changed();
    return false;
  }

  status_ = root.value(QStringLiteral("status")).toString();
  diagnostic_ = root.value(QStringLiteral("diagnostic")).toString();

  const QJsonObject mgr = root.value(QStringLiteral("manager")).toObject();
  available_ = mgr.value(QStringLiteral("available")).toBool(false);
  managerVersion_ = mgr.value(QStringLiteral("version")).toString();
  managerState_ = mgr.value(QStringLiteral("state")).toString();
  connectivity_ = mgr.value(QStringLiteral("connectivity")).toString();
  wirelessEnabled_ = mgr.value(QStringLiteral("wirelessEnabled")).toBool(false);
  wirelessHardwareEnabled_ = mgr.value(QStringLiteral("wirelessHardwareEnabled")).toBool(false);

  devices_.clear();
  int fallbackWifiCount = 0;
  int fallbackConnectedWifi = 0;
  for (const QJsonValue &v : root.value(QStringLiteral("devices")).toArray()) {
    if (v.isObject()) {
      const QVariantMap dm = v.toObject().toVariantMap();
      if (dm.value(QStringLiteral("kind")).toString() == QLatin1String("wifi")) {
        ++fallbackWifiCount;
        if (dm.value(QStringLiteral("state")).toString() == QLatin1String("activated"))
          ++fallbackConnectedWifi;
      }
      devices_.append(dm);
    }
  }
  if (root.value(QStringLiteral("dualWlan")).isObject()) {
    const QJsonObject dw = root.value(QStringLiteral("dualWlan")).toObject();
    wifiDeviceCount_ = dw.value(QStringLiteral("wifiDeviceCount")).toInt(fallbackWifiCount);
    connectedWifiCount_ = dw.value(QStringLiteral("connectedWifiCount")).toInt(fallbackConnectedWifi);
    virtualStaActive_ = dw.value(QStringLiteral("virtualStaActive")).toBool(false);
    dualWlanPersisted_ = dw.value(QStringLiteral("persisted")).toBool(false);
  } else {
    wifiDeviceCount_ = fallbackWifiCount;
    connectedWifiCount_ = fallbackConnectedWifi;
    virtualStaActive_ = false;
    dualWlanPersisted_ = false;
  }
  wifiNetworks_.clear();
  for (const QJsonValue &v : root.value(QStringLiteral("wifiNetworks")).toArray()) {
    if (v.isObject()) wifiNetworks_.append(v.toObject().toVariantMap());
  }
  profiles_.clear();
  for (const QJsonValue &v : root.value(QStringLiteral("profiles")).toArray()) {
    if (v.isObject()) profiles_.append(v.toObject().toVariantMap());
  }

  if (expectedOp == QLatin1String("plan") && status_ == QLatin1String("planned")) {
    const QJsonObject po = root.value(QStringLiteral("plan")).toObject();
    const QString act = po.value(QStringLiteral("action")).toString();
    const QString tgt = po.value(QStringLiteral("targetId")).toString();
    const QString sha = po.value(QStringLiteral("planSha256")).toString();
    if (isValidAction(act) && !tgt.isEmpty() && sha.size() == 64) {
      plannedAction_ = act;
      plannedTargetId_ = tgt;
      plannedDeviceId_ = po.value(QStringLiteral("deviceId")).toString();
      plannedHasBool_ = po.value(QStringLiteral("valueBool")).isBool();
      plannedBoolValue_ = po.value(QStringLiteral("valueBool")).toBool(false);
      planRequiresSecret_ = po.value(QStringLiteral("requiresSecret")).toBool(false);
      pendingPlanSha256_ = sha;
    }
  }

  emit changed();
  return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
}
