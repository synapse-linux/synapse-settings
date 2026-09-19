// SPDX-License-Identifier: MIT
#include "pair_command.h"
#include <QProcessEnvironment>
#include <QtEndian>
#include <algorithm>
#include <csignal>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

PairCommand::PairCommand(const QString &program, const QStringList &argv, Packet packet, Finished finished, QObject *parent)
    : QObject(parent), packet_(std::move(packet)), finished_(std::move(finished)) {
    int fds[2];
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, fds) == 0) { peer_ = fds[0]; child_ = fds[1]; }
    process_.setProgram(program); process_.setArguments(argv);
    QProcessEnvironment env;
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
    env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    process_.setProcessEnvironment(env); process_.setWorkingDirectory(QStringLiteral("/"));
    process_.setStandardInputFile(QProcess::nullDevice()); process_.setStandardErrorFile(QProcess::nullDevice());
    const pid_t parentPid = ::getpid(); const int child = child_, peer = peer_;
    process_.setChildProcessModifier([parentPid, child, peer]() {
        if (child < 0 || ::getppid()!=parentPid || ::setpgid(0,0) || ::prctl(PR_SET_PDEATHSIG,SIGKILL) || ::getppid()!=parentPid ||
            ::dup2(child,3)<0 || ::fcntl(3,F_SETFD,0)<0) _exit(126);
        if(child!=3)::close(child);
        if(peer!=3)::close(peer);
    });
    QProcess::UnixProcessParameters params;
    params.flags = QProcess::UnixProcessFlag::CloseFileDescriptors;
    params.lowestFileDescriptorToClose = 4;
    process_.setUnixProcessParameters(params);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this] { finish(-1,QStringLiteral("timeout")); });
    connect(&process_, &QProcess::started, this, [this] {
        group_ = process_.processId();
        if(child_>=0){::close(child_);child_=-1;}
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, [this] { drain(); });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if(e==QProcess::FailedToStart)finish(-1,QStringLiteral("start-failed"));
    });
    connect(&process_, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this, [this](int code,QProcess::ExitStatus status) {
        drain(); if(complete_)return;
        finish(code,status==QProcess::NormalExit?QString():QStringLiteral("process-crashed"));
    });
    if(peer_>=0){notifier_=new QSocketNotifier(peer_,QSocketNotifier::Read,this);connect(notifier_,&QSocketNotifier::activated,this,[this]{receive();});}
}
void PairCommand::start(){
    if(peer_<0){finish(-1,QStringLiteral("channel-unavailable"));return;}
    // Secrets will enter this process too. Do not re-enable dumps after a prompt:
    // Qt/rendering copies cannot be proven to have been physically wiped.
    struct rlimit zero={0,0};
    if(::setrlimit(RLIMIT_CORE,&zero) || ::prctl(PR_SET_DUMPABLE,0)){
        finish(-1,QStringLiteral("protection-unavailable"));return;
    }
    timer_.start(135000);process_.start();
}
PairCommand::~PairCommand(){complete_=true;QObject::disconnect(&process_,nullptr,this,nullptr);timer_.stop();stop();}
void PairCommand::stop(){
    if(notifier_)notifier_->setEnabled(false);
    if(peer_>=0){::close(peer_);peer_=-1;}
    if(child_>=0){::close(child_);child_=-1;}
    const qint64 pid=group_>0?group_:process_.processId();
    if(pid>0 && process_.state()!=QProcess::NotRunning){if(::kill(-static_cast<pid_t>(pid),SIGKILL)!=0)process_.kill(); (void)process_.waitForFinished(1000);}
    group_=0;
}
void PairCommand::drain(){
    process_.setReadChannel(QProcess::StandardOutput);
    while(!complete_ && process_.bytesAvailable()>0){
        QByteArray chunk=process_.read(std::min<qint64>(process_.bytesAvailable(),4097-output_.size()));
        if(chunk.isEmpty()){finish(-1,QStringLiteral("output-read-failed"));return;}
        output_.append(chunk);
        if(output_.size()>4096){finish(-1,QStringLiteral("output-too-large"));return;}
    }
}
bool PairCommand::send(unsigned op,quint32 sequence,const QByteArray &payload){
    if(complete_ || peer_<0 || payload.size()>16)return false;
    unsigned char frame[28]={};memcpy(frame,"SBP1",4);frame[4]=static_cast<unsigned char>(op);
    qToBigEndian(sequence,frame+6);qToBigEndian(static_cast<quint16>(payload.size()),frame+10);
    memcpy(frame+12,payload.constData(),static_cast<size_t>(payload.size()));
    const auto n=::send(peer_,frame,static_cast<size_t>(12+payload.size()),MSG_DONTWAIT|MSG_NOSIGNAL);
    explicit_bzero(frame,sizeof frame);return n==12+payload.size();
}
void PairCommand::cancel(){if(!send(18,0,{}))finish(-1,QStringLiteral("channel-closed"));}
void PairCommand::receive(){
    while(!complete_){
        char frame[1025]={};ssize_t n=::recv(peer_,frame,sizeof frame,MSG_DONTWAIT|MSG_TRUNC);
        if(n<0 && (errno==EAGAIN || errno==EINTR))return;
        if(n==0){notifier_->setEnabled(false);return;} // result may already be pending on stdout
        if(n<12 || n>1024 || memcmp(frame,"SBP1",4) || frame[5] || qFromBigEndian<quint16>(frame+10)!=n-12 || ++packets_>64){
            explicit_bzero(frame,sizeof frame);finish(-1,QStringLiteral("protocol-error"));return;
        }
        QByteArray data(frame+12,n-12);
        const bool accepted=packet_(static_cast<unsigned char>(frame[4]),qFromBigEndian<quint32>(frame+6),data);
        data.fill(0);explicit_bzero(frame,sizeof frame);
        if(!accepted){finish(-1,QStringLiteral("protocol-error"));return;}
    }
}
void PairCommand::finish(int code,const QString &error){
    if(complete_)return;
    complete_=true;timer_.stop();QObject::disconnect(&process_,nullptr,this,nullptr);stop();
    auto callback=std::move(finished_);auto payload=std::move(output_);deleteLater();callback(code,payload,error);
}
