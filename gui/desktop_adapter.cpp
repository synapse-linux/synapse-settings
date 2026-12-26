// SPDX-License-Identifier: MIT
#include "desktop_adapter.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>

namespace {
constexpr int kTimeoutMs = 5000;
constexpr qint64 kMaxBytes = 65536;

QString resolveSettingsBin() {
  const QString appDir = QCoreApplication::applicationDirPath();
  if (!appDir.isEmpty()) {
    const QString sib = QDir(appDir).filePath(QStringLiteral("synapse-settings"));
    QFileInfo fi(sib);
    if (fi.isFile() && fi.isExecutable()) return sib;
  }
  return QStringLiteral("/usr/bin/synapse-settings");
}
} // namespace

SynapseDesktopAdapter::SynapseDesktopAdapter(QObject *parent)
    : QObject(parent), settingsBin_(resolveSettingsBin()) {}

void SynapseDesktopAdapter::clearPlan() {
  plannedKey_.clear();
  plannedValue_.clear();
  pendingPlanSha256_.clear();
  emit changed();
}

bool SynapseDesktopAdapter::refresh() {
  clearPlan();
  return runCommand({QStringLiteral("desktop"), QStringLiteral("status"),
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("status"));
}

bool SynapseDesktopAdapter::requestPlan(const QString &key, const QString &value) {
  clearPlan();
  if (key.isEmpty() || value.isEmpty() || key.size() > 48 || value.size() > 64) {
    diagnostic_ = QStringLiteral("Invalid desktop setting key or value.");
    emit changed();
    return false;
  }
  return runCommand({QStringLiteral("desktop"), QStringLiteral("plan"),
                     QStringLiteral("--key"), key, QStringLiteral("--value"), value,
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("plan"));
}

bool SynapseDesktopAdapter::confirmApply() {
  if (!canApply()) return false;
  const QString key = plannedKey_;
  const QString val = plannedValue_;
  const QString sha = pendingPlanSha256_;
  clearPlan();
  return runCommand({QStringLiteral("desktop"), QStringLiteral("apply"),
                     QStringLiteral("--key"), key, QStringLiteral("--value"), val,
                     QStringLiteral("--confirm"), sha,
                     QStringLiteral("--ack"), QStringLiteral("synapse-settings/desktop/v1"),
                     QStringLiteral("--format"), QStringLiteral("json")},
                    QStringLiteral("apply"));
}

bool SynapseDesktopAdapter::runCommand(const QStringList &args, const QString &expectedOp) {
  QProcess proc;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
  proc.setProcessEnvironment(env);
  proc.start(settingsBin_, args, QIODevice::ReadOnly);
  if (!proc.waitForStarted(kTimeoutMs) || !proc.waitForFinished(kTimeoutMs)) {
    proc.kill();
    proc.waitForFinished(1000);
    diagnostic_ = QStringLiteral("Desktop backend timed out.");
    emit changed();
    return false;
  }

  const QByteArray raw = proc.readAllStandardOutput();
  if (raw.isEmpty() || raw.size() > kMaxBytes) {
    diagnostic_ = QStringLiteral("Invalid desktop backend response.");
    emit changed();
    return false;
  }
  QJsonParseError err{};
  const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    diagnostic_ = QStringLiteral("Malformed JSON from desktop backend.");
    emit changed();
    return false;
  }
  const QJsonObject root = doc.object();
  if (root.value(QStringLiteral("schema")).toString() != QLatin1String("synapse.settings.desktop/v1") ||
      root.value(QStringLiteral("operation")).toString() != expectedOp) {
    diagnostic_ = QStringLiteral("Desktop schema mismatch.");
    emit changed();
    return false;
  }

  status_ = root.value(QStringLiteral("status")).toString();
  diagnostic_ = root.value(QStringLiteral("diagnostic")).toString();

  const QJsonObject inp = root.value(QStringLiteral("input")).toObject();
  keyboardLayout_ = inp.value(QStringLiteral("keyboardLayout")).toString();
  repeatDelayMs_ = inp.value(QStringLiteral("repeatDelayMs")).toInt(300);
  repeatRate_ = inp.value(QStringLiteral("repeatRate")).toInt(35);
  touchpadTapToClick_ = inp.value(QStringLiteral("touchpadTapToClick")).toBool(true);
  touchpadNaturalScroll_ = inp.value(QStringLiteral("touchpadNaturalScroll")).toBool(false);

  const QJsonObject lt = root.value(QStringLiteral("localeTime")).toObject();
  locale_ = lt.value(QStringLiteral("locale")).toString();
  pinnedLocaleCount_ = lt.value(QStringLiteral("pinnedLocaleCount")).toInt(64);
  timezone_ = lt.value(QStringLiteral("timezone")).toString();
  ntpEnabled_ = lt.value(QStringLiteral("ntpEnabled")).toBool(true);

  const QJsonObject wf = root.value(QStringLiteral("workflow")).toObject();
  doNotDisturb_ = wf.value(QStringLiteral("doNotDisturb")).toBool(false);
  soundsEnabled_ = wf.value(QStringLiteral("soundsEnabled")).toBool(true);
  osdEnabled_ = wf.value(QStringLiteral("osdEnabled")).toBool(true);
  defaultBrowser_ = wf.value(QStringLiteral("defaultBrowser")).toString();
  defaultTerminal_ = wf.value(QStringLiteral("defaultTerminal")).toString();
  defaultFiles_ = wf.value(QStringLiteral("defaultFiles")).toString();

  const QJsonObject app = root.value(QStringLiteral("appearance")).toObject();
  fontPolicy_ = app.value(QStringLiteral("fontPolicy")).toString();
  animationsEnabled_ = app.value(QStringLiteral("animationsEnabled")).toBool(true);

  const QJsonObject ab = root.value(QStringLiteral("about")).toObject();
  hostname_ = ab.value(QStringLiteral("hostname")).toString();
  osPrettyName_ = ab.value(QStringLiteral("osPrettyName")).toString();
  kernelRelease_ = ab.value(QStringLiteral("kernelRelease")).toString();
  arch_ = ab.value(QStringLiteral("arch")).toString();

  if (expectedOp == QLatin1String("plan") && status_ == QLatin1String("planned")) {
    const QJsonObject pl = root.value(QStringLiteral("plan")).toObject();
    const QString sha = pl.value(QStringLiteral("planSha256")).toString();
    if (sha.size() == 64) {
      plannedKey_ = pl.value(QStringLiteral("key")).toString();
      plannedValue_ = pl.value(QStringLiteral("value")).toString();
      pendingPlanSha256_ = sha;
    }
  }

  emit changed();
  return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
}
