// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_SETTINGS_NETWORK_ADAPTER_H
#define SYNAPSE_SETTINGS_NETWORK_ADAPTER_H

#include <QObject>
#include <QString>
#include <QVariantList>

// Typed Qt6 bridge over `/usr/bin/synapse-settings network ...`.
// Ready for DankMaterialShell-derived QML Network views (Status, Wi-Fi,
// Ethernet, VPN) without importing DMS NetworkService or GTK nm-connection-editor.
// Keeps planSha256 and ack strictly private inside C++; secrets pass via stdin
// pipe only and are wiped immediately after delivery.
class SynapseNetworkAdapter : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString status READ status NOTIFY changed)
  Q_PROPERTY(bool available READ available NOTIFY changed)
  Q_PROPERTY(QString managerVersion READ managerVersion NOTIFY changed)
  Q_PROPERTY(QString managerState READ managerState NOTIFY changed)
  Q_PROPERTY(QString connectivity READ connectivity NOTIFY changed)
  Q_PROPERTY(bool wirelessEnabled READ wirelessEnabled NOTIFY changed)
  Q_PROPERTY(bool wirelessHardwareEnabled READ wirelessHardwareEnabled NOTIFY changed)
  Q_PROPERTY(int wifiDeviceCount READ wifiDeviceCount NOTIFY changed)
  Q_PROPERTY(int connectedWifiCount READ connectedWifiCount NOTIFY changed)
  Q_PROPERTY(bool virtualStaActive READ virtualStaActive NOTIFY changed)
  Q_PROPERTY(bool dualWlanPersisted READ dualWlanPersisted NOTIFY changed)
  Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)
  Q_PROPERTY(QVariantList wifiNetworks READ wifiNetworks NOTIFY changed)
  Q_PROPERTY(QVariantList profiles READ profiles NOTIFY changed)
  Q_PROPERTY(QString plannedAction READ plannedAction NOTIFY changed)
  Q_PROPERTY(QString plannedTargetId READ plannedTargetId NOTIFY changed)
  Q_PROPERTY(QString plannedDeviceId READ plannedDeviceId NOTIFY changed)
  Q_PROPERTY(bool planRequiresSecret READ planRequiresSecret NOTIFY changed)
  Q_PROPERTY(bool canApply READ canApply NOTIFY changed)
  Q_PROPERTY(QString diagnostic READ diagnostic NOTIFY changed)

public:
  explicit SynapseNetworkAdapter(QObject *parent = nullptr);

  QString status() const { return status_; }
  bool available() const { return available_; }
  QString managerVersion() const { return managerVersion_; }
  QString managerState() const { return managerState_; }
  QString connectivity() const { return connectivity_; }
  bool wirelessEnabled() const { return wirelessEnabled_; }
  bool wirelessHardwareEnabled() const { return wirelessHardwareEnabled_; }
  int wifiDeviceCount() const { return wifiDeviceCount_; }
  int connectedWifiCount() const { return connectedWifiCount_; }
  bool virtualStaActive() const { return virtualStaActive_; }
  bool dualWlanPersisted() const { return dualWlanPersisted_; }
  QVariantList devices() const { return devices_; }
  QVariantList wifiNetworks() const { return wifiNetworks_; }
  QVariantList profiles() const { return profiles_; }
  QString plannedAction() const { return plannedAction_; }
  QString plannedTargetId() const { return plannedTargetId_; }
  QString plannedDeviceId() const { return plannedDeviceId_; }
  bool planRequiresSecret() const { return planRequiresSecret_; }
  bool canApply() const { return !plannedAction_.isEmpty() && !pendingPlanSha256_.isEmpty(); }
  QString diagnostic() const { return diagnostic_; }

  Q_INVOKABLE bool refresh();
  Q_INVOKABLE bool requestScan(const QString &deviceId);
  Q_INVOKABLE bool requestPlan(const QString &action, const QString &targetId);
  Q_INVOKABLE bool requestPlanOnDevice(const QString &action, const QString &targetId,
                                       const QString &deviceId);
  Q_INVOKABLE bool requestBoolPlan(const QString &action, const QString &targetId, bool value);
  Q_INVOKABLE bool confirmApply(const QString &secret = QString());
  Q_INVOKABLE void clearPlan();

#ifdef SYNAPSE_SETTINGS_GUI_TEST_HOOKS
  void setSettingsBinaryForTest(const QString &path) { settingsBin_ = path; }
#endif

signals:
  void changed();

private:
  bool runCommand(const QStringList &args, const QString &expectedOp,
                  const QByteArray *stdinSecret = nullptr);

  QString settingsBin_;
  QString status_;
  bool available_ = false;
  QString managerVersion_;
  QString managerState_;
  QString connectivity_;
  bool wirelessEnabled_ = false;
  bool wirelessHardwareEnabled_ = false;
  int wifiDeviceCount_ = 0;
  int connectedWifiCount_ = 0;
  bool virtualStaActive_ = false;
  bool dualWlanPersisted_ = false;
  QVariantList devices_;
  QVariantList wifiNetworks_;
  QVariantList profiles_;
  QString plannedAction_;
  QString plannedTargetId_;
  QString plannedDeviceId_;
  bool plannedHasBool_ = false;
  bool plannedBoolValue_ = false;
  bool planRequiresSecret_ = false;
  QString pendingPlanSha256_; /* Private C++ authority: never exposed to QML */
  QString diagnostic_;
};

#endif
