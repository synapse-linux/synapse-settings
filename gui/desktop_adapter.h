// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_SETTINGS_DESKTOP_ADAPTER_H
#define SYNAPSE_SETTINGS_DESKTOP_ADAPTER_H

#include <QObject>
#include <QString>

// Typed Qt6 bridge over `/usr/bin/synapse-settings desktop ...` (S2-S4).
// Keeps planSha256 and ack strictly private inside C++.
class SynapseDesktopAdapter : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString status READ status NOTIFY changed)
  Q_PROPERTY(QString keyboardLayout READ keyboardLayout NOTIFY changed)
  Q_PROPERTY(int repeatDelayMs READ repeatDelayMs NOTIFY changed)
  Q_PROPERTY(int repeatRate READ repeatRate NOTIFY changed)
  Q_PROPERTY(bool touchpadTapToClick READ touchpadTapToClick NOTIFY changed)
  Q_PROPERTY(bool touchpadNaturalScroll READ touchpadNaturalScroll NOTIFY changed)
  Q_PROPERTY(QString locale READ locale NOTIFY changed)
  Q_PROPERTY(int pinnedLocaleCount READ pinnedLocaleCount NOTIFY changed)
  Q_PROPERTY(QString timezone READ timezone NOTIFY changed)
  Q_PROPERTY(bool ntpEnabled READ ntpEnabled NOTIFY changed)
  Q_PROPERTY(bool doNotDisturb READ doNotDisturb NOTIFY changed)
  Q_PROPERTY(bool soundsEnabled READ soundsEnabled NOTIFY changed)
  Q_PROPERTY(bool osdEnabled READ osdEnabled NOTIFY changed)
  Q_PROPERTY(QString defaultBrowser READ defaultBrowser NOTIFY changed)
  Q_PROPERTY(QString defaultTerminal READ defaultTerminal NOTIFY changed)
  Q_PROPERTY(QString defaultFiles READ defaultFiles NOTIFY changed)
  Q_PROPERTY(QString fontPolicy READ fontPolicy NOTIFY changed)
  Q_PROPERTY(bool animationsEnabled READ animationsEnabled NOTIFY changed)
  Q_PROPERTY(QString hostname READ hostname NOTIFY changed)
  Q_PROPERTY(QString osPrettyName READ osPrettyName NOTIFY changed)
  Q_PROPERTY(QString kernelRelease READ kernelRelease NOTIFY changed)
  Q_PROPERTY(QString arch READ arch NOTIFY changed)
  Q_PROPERTY(QString plannedKey READ plannedKey NOTIFY changed)
  Q_PROPERTY(QString plannedValue READ plannedValue NOTIFY changed)
  Q_PROPERTY(bool canApply READ canApply NOTIFY changed)
  Q_PROPERTY(QString diagnostic READ diagnostic NOTIFY changed)

public:
  explicit SynapseDesktopAdapter(QObject *parent = nullptr);

  QString status() const { return status_; }
  QString keyboardLayout() const { return keyboardLayout_; }
  int repeatDelayMs() const { return repeatDelayMs_; }
  int repeatRate() const { return repeatRate_; }
  bool touchpadTapToClick() const { return touchpadTapToClick_; }
  bool touchpadNaturalScroll() const { return touchpadNaturalScroll_; }
  QString locale() const { return locale_; }
  int pinnedLocaleCount() const { return pinnedLocaleCount_; }
  QString timezone() const { return timezone_; }
  bool ntpEnabled() const { return ntpEnabled_; }
  bool doNotDisturb() const { return doNotDisturb_; }
  bool soundsEnabled() const { return soundsEnabled_; }
  bool osdEnabled() const { return osdEnabled_; }
  QString defaultBrowser() const { return defaultBrowser_; }
  QString defaultTerminal() const { return defaultTerminal_; }
  QString defaultFiles() const { return defaultFiles_; }
  QString fontPolicy() const { return fontPolicy_; }
  bool animationsEnabled() const { return animationsEnabled_; }
  QString hostname() const { return hostname_; }
  QString osPrettyName() const { return osPrettyName_; }
  QString kernelRelease() const { return kernelRelease_; }
  QString arch() const { return arch_; }
  QString plannedKey() const { return plannedKey_; }
  QString plannedValue() const { return plannedValue_; }
  bool canApply() const { return !plannedKey_.isEmpty() && !pendingPlanSha256_.isEmpty(); }
  QString diagnostic() const { return diagnostic_; }

  Q_INVOKABLE bool refresh();
  Q_INVOKABLE bool requestPlan(const QString &key, const QString &value);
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
  QString keyboardLayout_ = QStringLiteral("us");
  int repeatDelayMs_ = 300;
  int repeatRate_ = 35;
  bool touchpadTapToClick_ = true;
  bool touchpadNaturalScroll_ = false;
  QString locale_ = QStringLiteral("en_US");
  int pinnedLocaleCount_ = 64;
  QString timezone_ = QStringLiteral("UTC");
  bool ntpEnabled_ = true;
  bool doNotDisturb_ = false;
  bool soundsEnabled_ = true;
  bool osdEnabled_ = true;
  QString defaultBrowser_;
  QString defaultTerminal_;
  QString defaultFiles_;
  QString fontPolicy_ = QStringLiteral("JetBrains Mono / monospace");
  bool animationsEnabled_ = true;
  QString hostname_;
  QString osPrettyName_;
  QString kernelRelease_;
  QString arch_;
  QString plannedKey_;
  QString plannedValue_;
  QString pendingPlanSha256_;
  QString diagnostic_;
};

#endif
