// SPDX-License-Identifier: MIT
#pragma once
#include <QObject>
#include <QPointer>
#include "pair_command.h"
class AudioCommand;
class BluetoothPairing : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY changed)
    Q_PROPERTY(bool inhibited READ inhibited WRITE setInhibited NOTIFY inhibitionChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(bool uncertain READ uncertain NOTIFY changed)
    Q_PROPERTY(bool canHide READ canHide NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString label READ label NOTIFY changed)
    Q_PROPERTY(QString promptKind READ promptKind NOTIFY changed)
    Q_PROPERTY(QString displayCode READ displayCode NOTIFY changed)
    Q_PROPERTY(int entered READ entered NOTIFY changed)
public:
    explicit BluetoothPairing(QObject *parent=nullptr):QObject(parent){}
    ~BluetoothPairing() override;
    bool active()const{return active_;} void setActive(bool value);
    bool inhibited()const{return inhibited_;} void setInhibited(bool value);
    bool busy()const{return busy_;} bool pending()const{return pending_;}
    bool uncertain()const{return uncertain_;} bool canHide()const{return !busy_&&!pending_;}
    QString status()const{return status_;} QString label()const{return label_;}
    QString promptKind()const{return awaitingCode_?QStringLiteral("none"):kind_;}
    QString displayCode()const{return code_;} int entered()const{return entered_;}
    Q_INVOKABLE void prepare(const QString &id);
    Q_INVOKABLE void arm();
    Q_INVOKABLE void disarm();
    Q_INVOKABLE void confirm();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE bool respond(const QString &input);
    Q_INVOKABLE void reject();
    bool packet(unsigned op,quint32 seq,const QByteArray &data);
signals:
    void changed();
    void inhibitionChanged();
    void clearInput();
    void completed();
private:
    QString program()const;
    void clearSecret();
    void finish(int exitCode,const QByteArray &payload,const QString &error);
    bool active_=false,busy_=false,pending_=false,uncertain_=false,awaitingCode_=false,planCancelled_=false,inhibited_=false;
    QString status_=QStringLiteral("idle"),id_,label_,ack_,armedAck_,kind_=QStringLiteral("none"),code_;
    quint32 sequence_=0,armedSequence_=0;
    int entered_=0;
    QPointer<PairCommand> command_;
    QPointer<AudioCommand> planCommand_;
};
