// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_SETTINGS_SESSION_NETWORK_ADAPTER_H
#define SYNAPSE_SETTINGS_SESSION_NETWORK_ADAPTER_H

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

// Typed Qt6 bridge over `/usr/bin/synapse-settings network session ...`.
// Exposes bounded projections of per-session network profiles (Direct, VPN,
// Thunderbolt, Tor), live availability, discovered transports, and destination
// admission without ever exposing raw RFC 1929 proxy credentials or argv to QML.
class SynapseSessionNetworkAdapter : public QObject {
  Q_OBJECT
  Q_PROPERTY(QVariantList profiles READ profiles NOTIFY changed)
  Q_PROPERTY(QVariantList sessions READ sessions NOTIFY changed)
  Q_PROPERTY(QVariantList vpnServices READ vpnServices NOTIFY changed)
  Q_PROPERTY(QVariantList thunderboltInterfaces READ thunderboltInterfaces NOTIFY changed)
  Q_PROPERTY(QVariantList wlanInterfaces READ wlanInterfaces NOTIFY changed)
  Q_PROPERTY(QVariantList torEndpoints READ torEndpoints NOTIFY changed)
  Q_PROPERTY(bool kernelEnforced READ kernelEnforced NOTIFY changed)
  Q_PROPERTY(QString diagnostic READ diagnostic NOTIFY changed)

public:
  explicit SynapseSessionNetworkAdapter(QObject *parent = nullptr);

  QVariantList profiles() const { return profiles_; }
  QVariantList sessions() const { return sessions_; }
  QVariantList vpnServices() const { return vpnServices_; }
  QVariantList thunderboltInterfaces() const { return thunderboltInterfaces_; }
  QVariantList wlanInterfaces() const { return wlanInterfaces_; }
  QVariantList torEndpoints() const { return torEndpoints_; }
  bool kernelEnforced() const { return kernelEnforced_; }
  QString diagnostic() const { return diagnostic_; }

  Q_INVOKABLE bool refresh();
  Q_INVOKABLE bool addWlanProfile(const QString &id, const QString &label,
                                  const QString &interfaceName,
                                  const QString &gateway = QString());
  Q_INVOKABLE bool assignSession(const QString &sessionId, const QString &profileId,
                                 const QString &windowId = QString());
  Q_INVOKABLE bool unassignSession(const QString &sessionId);
  Q_INVOKABLE QVariantMap resolveSession(const QString &sessionId);
  Q_INVOKABLE QVariantMap checkDestination(const QString &sessionId, const QString &host,
                                           int port = 443);

#ifdef SYNAPSE_SETTINGS_GUI_TEST_HOOKS
  void setSettingsBinaryForTest(const QString &path) { settingsBin_ = path; }
#endif

signals:
  void changed();

private:
  bool runJson(const QStringList &args, QVariantMap *outDoc, int *exitCodeOut = nullptr);

  QString settingsBin_;
  QVariantList profiles_;
  QVariantList sessions_;
  QVariantList vpnServices_;
  QVariantList thunderboltInterfaces_;
  QVariantList wlanInterfaces_;
  QVariantList torEndpoints_;
  bool kernelEnforced_ = false;
  QString diagnostic_;
};

#endif
