// SPDX-License-Identifier: MIT
#include "scan_command.h"
#include <QProcessEnvironment>
#include <algorithm>
#include <csignal>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <unistd.h>

ScanCommand::ScanCommand(const QString &program, const QStringList &argv, Finished finished, QObject *parent)
    : QObject(parent), finished_(std::move(finished)) {
    int fds[2];
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, fds) == 0) { peer_ = fds[0]; child_ = fds[1]; }
    process_.setProgram(program); process_.setArguments(argv);
    QProcessEnvironment env;
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8")); env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    process_.setProcessEnvironment(env); process_.setWorkingDirectory(QStringLiteral("/"));
    process_.setStandardInputFile(QProcess::nullDevice()); process_.setStandardErrorFile(QProcess::nullDevice());
    const pid_t parentPid = ::getpid(); const int child = child_, peer = peer_;
    process_.setChildProcessModifier([parentPid, child, peer]() {
        if (child < 0 || ::getppid() != parentPid || ::setpgid(0, 0) || ::prctl(PR_SET_PDEATHSIG, SIGKILL) || ::getppid() != parentPid ||
            ::dup2(child, 3) < 0 || ::fcntl(3, F_SETFD, 0) < 0) _exit(126);
        if (child != 3) ::close(child);
        if (peer != 3) ::close(peer);
    });
    QProcess::UnixProcessParameters params;
    params.flags = QProcess::UnixProcessFlag::CloseFileDescriptors; params.lowestFileDescriptorToClose = 4;
    process_.setUnixProcessParameters(params);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this] { finish(-1, QStringLiteral("timeout")); });
    connect(&process_, &QProcess::started, this, [this] {
        group_ = process_.processId(); if (child_ >= 0) { ::close(child_); child_ = -1; }
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, [this] { drain(); });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(-1, QStringLiteral("start-failed"));
    });
    connect(&process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this](int code, QProcess::ExitStatus status) {
        drain(); if (!complete_) finish(code, status == QProcess::NormalExit ? QString() : QStringLiteral("process-crashed"));
    });
}
void ScanCommand::start() {
    if (peer_ < 0) { finish(-1, QStringLiteral("channel-unavailable")); return; }
    timer_.start(28000); process_.start();
}
ScanCommand::~ScanCommand() { complete_ = true; timer_.stop(); QObject::disconnect(&process_, nullptr, this, nullptr); stop(); }
void ScanCommand::stop() {
    if (peer_ >= 0) { ::close(peer_); peer_ = -1; }
    if (child_ >= 0) { ::close(child_); child_ = -1; }
    const qint64 pid = group_ > 0 ? group_ : process_.processId();
    if (pid > 0 && process_.state() != QProcess::NotRunning) {
        if (::kill(-static_cast<pid_t>(pid), SIGKILL) != 0) process_.kill();
        (void)process_.waitForFinished(1000);
    }
    group_ = 0;
}
void ScanCommand::drain() {
    process_.setReadChannel(QProcess::StandardOutput);
    while (!complete_ && process_.bytesAvailable() > 0) {
        const QByteArray chunk = process_.read(std::min<qint64>(process_.bytesAvailable(), 4097 - output_.size()));
        if (chunk.isEmpty()) { finish(-1, QStringLiteral("output-read-failed")); return; }
        output_.append(chunk);
        if (output_.size() > 4096) { finish(-1, QStringLiteral("output-too-large")); return; }
    }
}
void ScanCommand::cancel() {
    if (complete_ || cancelled_) return;
    cancelled_ = true;
    static const char message[] = "{\"schema\":\"synapse.settings.bluetooth.scan.cancel/v1\"}";
    if (peer_ < 0 || ::send(peer_, message, sizeof message - 1, MSG_DONTWAIT | MSG_NOSIGNAL) != sizeof message - 1) {
        // EOF is also a scoped stop request. Keep waiting for the core's result;
        // a race with its normal exit does not manufacture a cancelled success.
        if (peer_ >= 0) { ::close(peer_); peer_ = -1; }
    }
}
void ScanCommand::finish(int code, const QString &error) {
    if (complete_) return;
    complete_ = true; timer_.stop(); QObject::disconnect(&process_, nullptr, this, nullptr); stop();
    auto callback = std::move(finished_); auto payload = std::move(output_); deleteLater(); callback(code, payload, error);
}
