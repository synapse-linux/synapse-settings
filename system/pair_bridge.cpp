// SPDX-License-Identifier: MIT
#include "pair_bridge.h"
#include "bridge.h"
#include "../gui/audio_command_p.h"
#include <QJsonObject>
#include <QRegularExpression>
#include <sys/stat.h>
namespace {
bool opaque(const QString &s){static const QRegularExpression r(QStringLiteral("^[0-9a-f]{64}$"));return r.match(s).hasMatch();}
bool labelValid(const QJsonValue &v){
    if(!v.isString() || v.toString().size()>255 || v.toString().toUtf8().size()>255)return false;
    for(auto c:v.toString())if(c.unicode()<32 || (c.unicode()>=127&&c.unicode()<=159) ||
        (c.unicode()>=0x202a&&c.unicode()<=0x202e)||(c.unicode()>=0x2066&&c.unicode()<=0x2069))return false;
    return true;
}
bool exactKeys(const QJsonObject &o,QStringList expected){auto keys=o.keys();keys.sort();expected.sort();return keys==expected;}
}
BluetoothPairing::~BluetoothPairing(){if(command_)delete command_;if(planCommand_)delete planCommand_;clearSecret();}
QString BluetoothPairing::program()const{
#ifdef SYNAPSE_SYSTEM_GUI_TEST_CORE
    return QStringLiteral(SYNAPSE_SYSTEM_GUI_TEST_CORE);
#else
    const QString path=QStringLiteral("/usr/bin/synapse-settings"); struct stat st{};
    if(::lstat(path.toUtf8().constData(),&st)!=0 || !S_ISREG(st.st_mode) || st.st_uid!=0 || (st.st_mode&(0022|S_ISUID|S_ISGID)) || !(st.st_mode&0111))return {};
    return path;
#endif
}
void BluetoothPairing::clearSecret(){code_.fill(QChar(0));code_.clear();kind_=QStringLiteral("none");awaitingCode_=false;armedSequence_=0;entered_=0;emit clearInput();}
void BluetoothPairing::setActive(bool v){
    if(active_==v)return;
    active_=v;
    if(!active_){disarm();clearSecret();if(command_)command_->cancel();if(planCommand_){planCancelled_=true;planCommand_->cancel();}}
    emit changed();
}
void BluetoothPairing::setInhibited(bool value){
    if(inhibited_==value)return;
    inhibited_=value;
    if(value){disarm();if(command_||planCommand_||pending_||kind_!=QStringLiteral("none"))cancel();}
    // Separate notification: activity and permission must not form a QML
    // feedback loop through SystemBackend.active's lazy inventory refresh.
    emit inhibitionChanged();
}
void BluetoothPairing::prepare(const QString &id){
    if(!active_||inhibited_||busy_||pending_||uncertain_||!opaque(id))return;
    id_=id;label_.clear();ack_.clear();disarm();clearSecret();sequence_=0;planCancelled_=false;
    const QString path=program();if(path.isEmpty()){status_=QStringLiteral("unavailable");emit changed();return;}
    busy_=true;status_=QStringLiteral("busy");emit changed();
    auto *job=new AudioCommand(path,{QStringLiteral("system"),QStringLiteral("bluetooth"),QStringLiteral("pair-plan"),id,QStringLiteral("--format"),QStringLiteral("json")},4096,14000,
        [this](int exit,const QByteArray &data,const QString &error){
            planCommand_=nullptr;busy_=false;
            if(planCancelled_){pending_=false;status_=QStringLiteral("cancelled");emit changed();return;}
            bool valid=false;const auto o=SystemContract::document(data,&valid);
            valid=valid&&error.isEmpty()&&o.value(QStringLiteral("schema"))==QStringLiteral("synapse.settings.bluetooth.pair.plan/v1")&&o.value(QStringLiteral("id"))==id_&&
                exactKeys(o,{QStringLiteral("schema"),QStringLiteral("id"),QStringLiteral("label"),QStringLiteral("status"),QStringLiteral("reason"),QStringLiteral("attempted"),QStringLiteral("pairedObserved"),QStringLiteral("confirmation")})&&
                labelValid(o.value(QStringLiteral("label")))&&o.value(QStringLiteral("attempted")).isBool()&&!o.value(QStringLiteral("attempted")).toBool()&&
                o.value(QStringLiteral("pairedObserved")).isBool()&&!o.value(QStringLiteral("pairedObserved")).toBool();
            if(valid&&exit==0&&o.value(QStringLiteral("status"))==QStringLiteral("planned")&&o.value(QStringLiteral("reason"))==QStringLiteral("none")&&
                opaque(o.value(QStringLiteral("confirmation")).toString())&&!o.value(QStringLiteral("label")).toString().isEmpty()){
                ack_=o.value(QStringLiteral("confirmation")).toString();label_=o.value(QStringLiteral("label")).toString();pending_=true;status_=QStringLiteral("planned");
            }else{status_=QStringLiteral("unavailable");pending_=false;}
            emit changed();
        },this);planCommand_=job;job->start();
}
void BluetoothPairing::arm(){
    disarm();if(!active_||inhibited_||uncertain_)return;
    if(pending_&&!busy_)armedAck_=ack_;
    else if(busy_&&!awaitingCode_&&(kind_==QStringLiteral("pin")||kind_==QStringLiteral("passkey")||kind_==QStringLiteral("confirmation")))armedSequence_=sequence_;
}
void BluetoothPairing::disarm(){armedAck_.clear();armedSequence_=0;}
void BluetoothPairing::confirm(){
    const auto armed=armedAck_;disarm();
    if(!active_||inhibited_||busy_||!pending_||uncertain_||!opaque(ack_)||armed!=ack_)return;
    const auto ack=ack_;ack_.clear();pending_=false;
    const auto path=program();if(path.isEmpty()){status_=QStringLiteral("unavailable");emit changed();return;}
    busy_=true;status_=QStringLiteral("pairing");emit changed();
    command_=new PairCommand(path,{QStringLiteral("system"),QStringLiteral("bluetooth"),QStringLiteral("pair-apply"),id_,QStringLiteral("--confirm"),ack,
        QStringLiteral("--channel-fd"),QStringLiteral("3"),QStringLiteral("--format"),QStringLiteral("json")},
        [this](unsigned op,quint32 seq,const QByteArray &data){return packet(op,seq,data);},
        [this](int exit,const QByteArray &data,const QString &error){command_=nullptr;finish(exit,data,error);},this);
    command_->start();
}
void BluetoothPairing::cancel(){
    disarm();clearSecret();
    if(command_)command_->cancel();
    else if(planCommand_){planCancelled_=true;planCommand_->cancel();}
    else if(!busy_&&pending_&&!uncertain_){pending_=false;ack_.clear();status_=QStringLiteral("cancelled");}
    emit changed();
}
bool BluetoothPairing::respond(const QString &input){
    const auto armed=armedSequence_;disarm();
    if(!active_||inhibited_||!busy_||uncertain_||!command_||awaitingCode_||!sequence_||armed!=sequence_)return false;
    const bool numeric=kind_==QStringLiteral("passkey"),confirm=kind_==QStringLiteral("confirmation");
    if(!numeric&&!confirm&&kind_!=QStringLiteral("pin"))return false;
    if(confirm?!input.isEmpty():(input.isEmpty()||input.size()>(numeric?6:16)))return false;
    for(auto c:input)if(numeric?(c<QLatin1Char('0')||c>QLatin1Char('9')):(c.unicode()<32||c.unicode()>126))return false;
    QByteArray bytes=input.toLatin1();bool sent=command_->send(16,sequence_,bytes);bytes.fill(0);clearSecret();emit changed();
    if(!sent)command_->cancel();
    return sent;
}
void BluetoothPairing::reject(){if(active_&&busy_&&command_&&sequence_)command_->send(17,sequence_,{});clearSecret();emit changed();}
bool BluetoothPairing::packet(unsigned op,quint32 seq,const QByteArray &data){
    if(inhibited_)return false;
    if(op==2){
        if(!awaitingCode_||seq!=sequence_||data.isEmpty()||data.size()>16)return false;
        const bool numeric=kind_!=QStringLiteral("display-pin");if(numeric&&data.size()!=6)return false;
        for(auto c:data)if(numeric?(c<'0'||c>'9'):(c<32||c>126))return false;
        code_=QString::fromLatin1(data);awaitingCode_=false;
        if(!active_)clearSecret();
        emit changed();return true;
    }
    if(op!=1||seq!=sequence_+1||awaitingCode_)return false;
    bool valid=false;const auto o=SystemContract::document(data,&valid);
    if(!valid||!exactKeys(o,{QStringLiteral("schema"),QStringLiteral("kind"),QStringLiteral("entered")})||o.value(QStringLiteral("schema"))!=QStringLiteral("synapse.settings.bluetooth.prompt/v1"))return false;
    const auto kind=o.value(QStringLiteral("kind")).toString();
    if(!QStringList{QStringLiteral("none"),QStringLiteral("pin"),QStringLiteral("passkey"),QStringLiteral("confirmation"),QStringLiteral("display-pin"),QStringLiteral("display-passkey")}.contains(kind))return false;
    const auto entered=o.value(QStringLiteral("entered"));if(!entered.isDouble()||entered.toDouble()!=entered.toInt()||entered.toInt()<0||entered.toInt()>6)return false;
    if(kind!=QStringLiteral("display-passkey")&&entered.toInt()!=0)return false;
    clearSecret();sequence_=seq;kind_=kind;entered_=entered.toInt();
    awaitingCode_=kind==QStringLiteral("confirmation")||kind.startsWith(QStringLiteral("display-"));
    if(!awaitingCode_)emit changed();
    return true;
}
void BluetoothPairing::finish(int exit,const QByteArray &data,const QString &error){
    bool valid=false;const auto o=SystemContract::document(data,&valid);clearSecret();disarm();busy_=false;pending_=false;
    valid=valid&&error.isEmpty()&&exactKeys(o,{QStringLiteral("schema"),QStringLiteral("id"),QStringLiteral("label"),QStringLiteral("status"),QStringLiteral("reason"),QStringLiteral("attempted"),QStringLiteral("pairedObserved")})&&
        o.value(QStringLiteral("schema"))==QStringLiteral("synapse.settings.bluetooth.pair.result/v1")&&o.value(QStringLiteral("id"))==id_&&labelValid(o.value(QStringLiteral("label")))&&
        o.value(QStringLiteral("attempted")).isBool()&&o.value(QStringLiteral("pairedObserved")).isBool();
    const auto status=o.value(QStringLiteral("status")).toString();
    if(valid&&exit==0&&status==QStringLiteral("paired")&&o.value(QStringLiteral("attempted")).toBool()&&o.value(QStringLiteral("pairedObserved")).toBool()&&o.value(QStringLiteral("reason"))==QStringLiteral("none"))status_=QStringLiteral("paired");
    else if(valid&&(exit==3||exit==4)&&!o.value(QStringLiteral("attempted")).toBool()&&!o.value(QStringLiteral("pairedObserved")).toBool()&&
        status==(exit==3?QStringLiteral("unavailable"):QStringLiteral("conflict")))status_=status;
    else{uncertain_=true;status_=QStringLiteral("uncertain");}
    emit changed();emit completed();
}
