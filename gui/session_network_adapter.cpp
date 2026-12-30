// SPDX-License-Identifier: MIT
#include "session_network_adapter.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>

namespace {

constexpr int kCommandTimeoutMs = 5000;
constexpr qint64 kMaxJsonBytes = 256 * 1024;

QString resolveProductionSettingsBinary() {
  const QString appDir = QCoreApplication::applicationDirPath();
  if (!appDir.isEmpty()) {
    const QString sibling = QDir(appDir).filePath(QStringLiteral("synapse-settings"));
    QFileInfo sibInfo(sibling);
    if (sibInfo.isFile() && sibInfo.isExecutable()) return sibling;
  }
  return QStringLiteral("/usr/bin/synapse-settings");
}

bool validSlug(const QString &s) {
  if (s.isEmpty() || s.size() > 64) return false;
  for (int i = 0; i < s.size(); ++i) {
    const QChar c = s.at(i);
    const bool ok = (c >= QLatin1Char('a') && c <= QLatin1Char('z')) ||
                    (c >= QLatin1Char('A') && c <= QLatin1Char('Z')) ||
                    (c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
                    c == QLatin1Char('-') || c == QLatin1Char('_') || c == QLatin1Char('.');
    if (!ok) return false;
    if (c == QLatin1Char('.') && i > 0 && s.at(i - 1) == QLatin1Char('.')) return false;
  }
  return true;
}

bool validWlanIface(const QString &s) {
  if (!s.startsWith(QLatin1String("wl")) || s.size() > 32) return false;
  return validSlug(s);
}

bool validLabel(const QString &s) {
  if (s.isEmpty() || s.size() > 64) return false;
  for (int i = 0; i < s.size(); ++i) {
    const ushort u = s.at(i).unicode();
    if (u < 0x20U || u == 0x7FU) return false;
  }
  return true;
}

} // namespace

SynapseSessionNetworkAdapter::SynapseSessionNetworkAdapter(QObject *parent)
    : QObject(parent), settingsBin_(resolveProductionSettingsBinary()) {}

bool SynapseSessionNetworkAdapter::runJson(const QStringList &args, QVariantMap *outDoc,
                                           int *exitCodeOut) {
  if (!outDoc) return false;
  outDoc->clear();
  if (exitCodeOut) *exitCodeOut = -1;

  QFileInfo binInfo(settingsBin_);
  if (!binInfo.isAbsolute() || !binInfo.isFile() || !binInfo.isExecutable()) {
    diagnostic_ = QStringLiteral("settings-binary-unavailable");
    emit changed();
    return false;
  }

  QProcess proc;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
  proc.setProcessEnvironment(env);
  proc.start(settingsBin_, args, QIODevice::ReadOnly);
  if (!proc.waitForStarted(kCommandTimeoutMs) || !proc.waitForFinished(kCommandTimeoutMs)) {
    proc.kill();
    proc.waitForFinished(1000);
    diagnostic_ = QStringLiteral("backend-timeout");
    emit changed();
    return false;
  }

  if (exitCodeOut) *exitCodeOut = proc.exitCode();
  const QByteArray raw = proc.readAllStandardOutput();
  if (raw.size() <= 0 || raw.size() > kMaxJsonBytes) {
    diagnostic_ = QStringLiteral("backend-empty-or-oversized");
    emit changed();
    return false;
  }

  QJsonParseError err;
  const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    diagnostic_ = QStringLiteral("backend-invalid-json");
    emit changed();
    return false;
  }

  const QVariantMap map = doc.object().toVariantMap();
  if (map.value(QStringLiteral("schema")).toString() !=
      QLatin1String("synapse.settings.session-network/v1")) {
    diagnostic_ = QStringLiteral("backend-schema-mismatch");
    emit changed();
    return false;
  }

  *outDoc = map;
  return true;
}

bool SynapseSessionNetworkAdapter::refresh() {
  QVariantMap discDoc;
  int discCode = -1;
  if (!runJson({QStringLiteral("network"), QStringLiteral("session"),
                QStringLiteral("discover"), QStringLiteral("--format"), QStringLiteral("json")},
               &discDoc, &discCode) ||
      discCode != 0) {
    return false;
  }

  QVariantMap statusDoc;
  int stCode = -1;
  if (!runJson({QStringLiteral("network"), QStringLiteral("session"),
                QStringLiteral("status"), QStringLiteral("--format"), QStringLiteral("json")},
               &statusDoc, &stCode) ||
      stCode != 0) {
    return false;
  }

  vpnServices_ = discDoc.value(QStringLiteral("vpnServices")).toList();
  thunderboltInterfaces_ = discDoc.value(QStringLiteral("thunderboltInterfaces")).toList();
  wlanInterfaces_ = discDoc.value(QStringLiteral("wlanInterfaces")).toList();
  torEndpoints_ = discDoc.value(QStringLiteral("torEndpoints")).toList();
  profiles_ = statusDoc.value(QStringLiteral("profiles")).toList();
  sessions_ = statusDoc.value(QStringLiteral("sessions")).toList();
  kernelEnforced_ = statusDoc.value(QStringLiteral("kernelEnforced")).toBool();
  diagnostic_.clear();
  emit changed();
  return true;
}

bool SynapseSessionNetworkAdapter::addWlanProfile(const QString &id,
                                                  const QString &label,
                                                  const QString &interfaceName,
                                                  const QString &gateway) {
  if (!validSlug(id) || !validLabel(label) || !validWlanIface(interfaceName) ||
      (!gateway.isEmpty() && !validSlug(gateway))) {
    diagnostic_ = QStringLiteral("invalid-wlan-profile-arguments");
    emit changed();
    return false;
  }
  QStringList args = {QStringLiteral("network"), QStringLiteral("session"),
                      QStringLiteral("profile-add"), QStringLiteral("--id"), id,
                      QStringLiteral("--kind"), QStringLiteral("wlan"),
                      QStringLiteral("--label"), label,
                      QStringLiteral("--interface"), interfaceName};
  if (!gateway.isEmpty()) args << QStringLiteral("--gateway") << gateway;
  args << QStringLiteral("--format") << QStringLiteral("json");

  QVariantMap doc;
  int code = -1;
  if (!runJson(args, &doc, &code) || code != 0) return false;
  profiles_ = doc.value(QStringLiteral("profiles")).toList();
  sessions_ = doc.value(QStringLiteral("sessions")).toList();
  diagnostic_.clear();
  emit changed();
  return true;
}

bool SynapseSessionNetworkAdapter::assignSession(const QString &sessionId,
                                                 const QString &profileId,
                                                 const QString &windowId) {
  if (!validSlug(sessionId) || !validSlug(profileId) ||
      (!windowId.isEmpty() && !validSlug(windowId))) {
    diagnostic_ = QStringLiteral("invalid-assignment-arguments");
    emit changed();
    return false;
  }
  QStringList args = {QStringLiteral("network"), QStringLiteral("session"),
                      QStringLiteral("assign"), QStringLiteral("--session"), sessionId,
                      QStringLiteral("--profile"), profileId,
                      QStringLiteral("--format"), QStringLiteral("json")};
  if (!windowId.isEmpty()) args << QStringLiteral("--window") << windowId;

  QVariantMap doc;
  int code = -1;
  if (!runJson(args, &doc, &code) || code != 0) return false;
  profiles_ = doc.value(QStringLiteral("profiles")).toList();
  sessions_ = doc.value(QStringLiteral("sessions")).toList();
  diagnostic_.clear();
  emit changed();
  return true;
}

bool SynapseSessionNetworkAdapter::unassignSession(const QString &sessionId) {
  if (!validSlug(sessionId)) {
    diagnostic_ = QStringLiteral("invalid-session-id");
    emit changed();
    return false;
  }
  QVariantMap doc;
  int code = -1;
  if (!runJson({QStringLiteral("network"), QStringLiteral("session"),
                QStringLiteral("unassign"), QStringLiteral("--session"), sessionId,
                QStringLiteral("--format"), QStringLiteral("json")},
               &doc, &code) ||
      code != 0) {
    return false;
  }
  profiles_ = doc.value(QStringLiteral("profiles")).toList();
  sessions_ = doc.value(QStringLiteral("sessions")).toList();
  diagnostic_.clear();
  emit changed();
  return true;
}

QVariantMap SynapseSessionNetworkAdapter::resolveSession(const QString &sessionId) {
  QVariantMap doc;
  if (!validSlug(sessionId)) return doc;
  int code = -1;
  (void)runJson({QStringLiteral("network"), QStringLiteral("session"),
                 QStringLiteral("resolve"), QStringLiteral("--session"), sessionId,
                 QStringLiteral("--format"), QStringLiteral("json")},
                &doc, &code);
  return doc;
}

QVariantMap SynapseSessionNetworkAdapter::checkDestination(const QString &sessionId,
                                                           const QString &host, int port) {
  QVariantMap doc;
  if (!validSlug(sessionId) || host.isEmpty() || port < 1 || port > 65535) return doc;
  int code = -1;
  (void)runJson({QStringLiteral("network"), QStringLiteral("session"),
                 QStringLiteral("check-dest"), QStringLiteral("--session"), sessionId,
                 QStringLiteral("--host"), host, QStringLiteral("--port"), QString::number(port),
                 QStringLiteral("--format"), QStringLiteral("json")},
                &doc, &code);
  return doc;
}
