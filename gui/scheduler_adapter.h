// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_SETTINGS_SCHEDULER_ADAPTER_H
#define SYNAPSE_SETTINGS_SCHEDULER_ADAPTER_H

#include <QObject>
#include <QString>
#include <QStringList>

// Typed Qt6 bridge over `/usr/bin/synapse-settings scheduler ...`.
// Presentation QML consumes only typed properties; planSha256 and ack strings
// remain owned strictly inside C++ and are never exposed to QML.
class SynapseSchedulerAdapter : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString status READ status NOTIFY changed)
  Q_PROPERTY(QString kernelRelease READ kernelRelease NOTIFY changed)
  Q_PROPERTY(QString kernelLayerId READ kernelLayerId NOTIFY changed)
  Q_PROPERTY(QString kernelVariant READ kernelVariant NOTIFY changed)
  Q_PROPERTY(bool schedExtSupported READ schedExtSupported NOTIFY changed)
  Q_PROPERTY(QString schedExtState READ schedExtState NOTIFY changed)
  Q_PROPERTY(QString activeOps READ activeOps NOTIFY changed)
  Q_PROPERTY(bool scxLoaderAvailable READ scxLoaderAvailable NOTIFY changed)
  Q_PROPERTY(QString activePreset READ activePreset NOTIFY changed)
  Q_PROPERTY(QStringList availableSchedulers READ availableSchedulers NOTIFY changed)
  Q_PROPERTY(QString plannedPreset READ plannedPreset NOTIFY changed)
  Q_PROPERTY(bool canApply READ canApply NOTIFY changed)
  Q_PROPERTY(QString diagnostic READ diagnostic NOTIFY changed)

public:
  explicit SynapseSchedulerAdapter(QObject *parent = nullptr);

  QString status() const { return status_; }
  QString kernelRelease() const { return kernelRelease_; }
  QString kernelLayerId() const { return kernelLayerId_; }
  QString kernelVariant() const { return kernelVariant_; }
  bool schedExtSupported() const { return schedExtSupported_; }
  QString schedExtState() const { return schedExtState_; }
  QString activeOps() const { return activeOps_; }
  bool scxLoaderAvailable() const { return scxLoaderAvailable_; }
  QString activePreset() const { return activePreset_; }
  QStringList availableSchedulers() const { return availableSchedulers_; }
  QString plannedPreset() const { return plannedPreset_; }
  bool canApply() const { return !plannedPreset_.isEmpty() && !pendingPlanSha256_.isEmpty(); }
  QString diagnostic() const { return diagnostic_; }

  Q_INVOKABLE bool refresh();
  Q_INVOKABLE bool requestPlan(const QString &preset);
  Q_INVOKABLE bool confirmApply();
  Q_INVOKABLE void clearPlan();

#ifdef SYNAPSE_SETTINGS_GUI_TEST_HOOKS
  void setSettingsBinaryForTest(const QString &path) { settingsBin_ = path; }
#endif

signals:
  void changed();

private:
  bool runCommand(const QStringList &args, const QString &expectedOp);

  QString settingsBin_;
  QString status_;
  QString kernelRelease_;
  QString kernelLayerId_;
  QString kernelVariant_;
  bool schedExtSupported_ = false;
  QString schedExtState_;
  QString activeOps_;
  bool scxLoaderAvailable_ = false;
  QString activePreset_;
  QStringList availableSchedulers_;
  QString plannedPreset_;
  QString pendingPlanSha256_; /* Private C++ authority: never exposed to QML */
  QString diagnostic_;
};

#endif
