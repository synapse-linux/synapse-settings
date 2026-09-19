// SPDX-License-Identifier: MIT
#pragma once
#include <QObject>
#include <QVariantList>
#include <QHash>
#include <QJsonObject>

class ScanCommand;
class SystemBackend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString domain READ domain WRITE setDomain NOTIFY changed)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool scanRunning READ scanRunning NOTIFY changed)
    Q_PROPERTY(bool scanStopRequested READ scanStopRequested NOTIFY changed)
    Q_PROPERTY(QString scanOutcome READ scanOutcome NOTIFY changed)
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(bool batteriesAvailable READ batteriesAvailable NOTIFY changed)
    Q_PROPERTY(QString batteriesReason READ batteriesReason NOTIFY changed)
    Q_PROPERTY(QVariantMap batteriesSummary READ batteriesSummary NOTIFY changed)
    Q_PROPERTY(QVariantList batteriesItems READ batteriesItems NOTIFY changed)
    Q_PROPERTY(bool powerAvailable READ powerAvailable NOTIFY changed)
    Q_PROPERTY(QString powerReason READ powerReason NOTIFY changed)
    Q_PROPERTY(QString powerOutcome READ powerOutcome NOTIFY changed)
    Q_PROPERTY(QVariantMap powerDetails READ powerDetails NOTIFY changed)
    Q_PROPERTY(bool outputsAvailable READ outputsAvailable NOTIFY changed)
    Q_PROPERTY(QString outputsReason READ outputsReason NOTIFY changed)
    Q_PROPERTY(QVariantList outputsItems READ outputsItems NOTIFY changed)
    Q_PROPERTY(bool rfkillAvailable READ rfkillAvailable NOTIFY changed)
    Q_PROPERTY(QString rfkillReason READ rfkillReason NOTIFY changed)
    Q_PROPERTY(QString rfkillOutcome READ rfkillOutcome NOTIFY changed)
    Q_PROPERTY(QVariantList rfkillItems READ rfkillItems NOTIFY changed)
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(bool uncertain READ uncertain NOTIFY changed)
    Q_PROPERTY(bool canHide READ canHide NOTIFY changed)
    Q_PROPERTY(QString reason READ reason NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QVariantList items READ items NOTIFY itemsChanged)
    Q_PROPERTY(int draftRevision READ draftRevision NOTIFY draftsChanged)
    Q_PROPERTY(QString confirmationLabel READ confirmationLabel NOTIFY changed)
    Q_PROPERTY(int confirmationValue READ confirmationValue NOTIFY changed)
    Q_PROPERTY(QString confirmationControl READ confirmationControl NOTIFY changed)
    Q_PROPERTY(int confirmationConnectedDevices READ confirmationConnectedDevices NOTIFY changed)
public:
    explicit SystemBackend(QObject *parent = nullptr);
    QString domain() const { return domain_; }
    void setDomain(const QString &value);
    bool active() const { return active_; }
    void setActive(bool value);
    bool busy() const { return busy_; }
    bool scanRunning() const { return scanRunning_; }
    bool scanStopRequested() const { return scanStopRequested_; }
    QString scanOutcome() const { return scanOutcome_; }
    bool available() const { return available_; }
    bool batteriesAvailable() const { return batteriesAvailable_; }
    QString batteriesReason() const { return batteriesReason_; }
    QVariantMap batteriesSummary() const { return batteriesSummary_; }
    QVariantList batteriesItems() const { return batteriesItems_; }
    bool powerAvailable() const { return powerAvailable_; }
    QString powerReason() const { return powerReason_; }
    QString powerOutcome() const { return powerOutcome_; }
    QVariantMap powerDetails() const { return powerDetails_; }
    bool outputsAvailable() const { return outputsAvailable_; }
    QString outputsReason() const { return outputsReason_; }
    QVariantList outputsItems() const { return outputsItems_; }
    bool rfkillAvailable() const { return rfkillAvailable_; }
    QString rfkillReason() const { return rfkillReason_; }
    QString rfkillOutcome() const { return rfkillOutcome_; }
    QVariantList rfkillItems() const { return rfkillItems_; }
    bool pending() const { return pending_; }
    bool uncertain() const { return uncertain_; }
    bool canHide() const { return !busy_ && !pending_; }
    QString reason() const { return reason_; }
    QString status() const { return status_; }
    QVariantList items() const { return items_; }
    int draftRevision() const { return draftRevision_; }
    Q_INVOKABLE int requestedLevel(const QString &id, int observed) const { return drafts_.value(id, observed); }
    QString confirmationLabel() const { return plannedLabel_; }
    int confirmationValue() const { return effectiveValue_; }
    QString confirmationControl() const { return plannedControl_; }
    int confirmationConnectedDevices() const { return plannedConnected_; }
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void refreshRfkill();
    Q_INVOKABLE void refreshOutputs();
    Q_INVOKABLE void refreshPower();
    Q_INVOKABLE void refreshBatteries();
    Q_INVOKABLE void prepareBatteryAware(bool enabled);
    Q_INVOKABLE void prepareRfkill(const QString &id);
    Q_INVOKABLE void setLevel(const QString &id, int level);
    Q_INVOKABLE void prepare(const QString &id);
    Q_INVOKABLE void prepareScan(const QString &id);
    Q_INVOKABLE void cancelScan();
    Q_INVOKABLE void prepareControl(const QString &id, const QString &action);
    Q_INVOKABLE void prepareForget(const QString &id);
    Q_INVOKABLE void prepareBlock(const QString &id, const QString &action);
    Q_INVOKABLE void cancelPlan();
    Q_INVOKABLE void armConfirmation();
    Q_INVOKABLE void cancelConfirmationPress();
    Q_INVOKABLE void confirm();
signals:
    void changed();
    void itemsChanged();
    void draftsChanged();
private:
    void command(const QStringList &arguments, const QString &phase);
    void finished(const QString &phase, int exitCode, const QByteArray &payload, const QString &error);
    bool decodeInventory(const QJsonObject &o, int exitCode);
    bool decodeOutputs(const QJsonObject &o, int exitCode);
    bool decodeBatteries(const QJsonObject &o, int exitCode);
    bool decodePower(const QJsonObject &o, int exitCode, bool inventory, bool apply);
    bool decodeTransaction(const QJsonObject &o, int exitCode, bool apply);
    bool decodeScan(const QJsonObject &o, int exitCode, bool apply);
    bool decodeRfkill(const QJsonObject &o, int exitCode, bool inventory, bool apply);
    enum class BluetoothFamily { Control, Forget, Block };
    bool decodeControl(const QJsonObject &o, int exitCode, bool apply, BluetoothFamily family);
    QString domain_, reason_ = QStringLiteral("not-loaded"), status_ = QStringLiteral("not-loaded");
    bool active_ = false, busy_ = false, available_ = false, pending_ = false, uncertain_ = false;
    bool loaded_ = false;
    bool scanRunning_ = false, scanStopRequested_ = false;
    QString scanOutcome_;
    ScanCommand *scanCommand_ = nullptr;
    QVariantList items_;
    bool batteriesAvailable_ = false;
    QString batteriesReason_ = QStringLiteral("not-loaded");
    QVariantMap batteriesSummary_;
    QVariantList batteriesItems_;
    bool powerAvailable_ = false;
    QString powerReason_ = QStringLiteral("not-loaded"), powerOutcome_, powerId_;
    QVariantMap powerDetails_;
    bool outputsAvailable_ = false;
    QString outputsReason_ = QStringLiteral("not-loaded");
    QVariantList outputsItems_;
    bool rfkillAvailable_ = false;
    QString rfkillReason_ = QStringLiteral("not-loaded"), rfkillOutcome_;
    QVariantList rfkillItems_;
    QHash<QString, int> drafts_;
    int draftRevision_ = 0;
    QString plannedId_, plannedLabel_, plannedKind_, confirmation_, armedConfirmation_;
    int plannedValue_ = 0, effectiveValue_ = 0, plannedConnected_ = 0;
    bool plannedOriginal_ = false;
    QString plannedControl_;
};

// Strict, bounded decoder shared with the unit tests; no transport in QML.
namespace SystemContract {
QJsonObject document(const QByteArray &payload, bool *valid);
}
