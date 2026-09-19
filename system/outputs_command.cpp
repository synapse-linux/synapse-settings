// SPDX-License-Identifier: MIT
#include "outputs_command.h"
#include <QProcessEnvironment>
#include <algorithm>
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>
#include <utility>

OutputsCommand::OutputsCommand(const QString &program, Callback callback, QObject *parent)
    : QObject(parent), callback_(std::move(callback)) {
    QProcessEnvironment environment;
    for (const char *key : {"XDG_RUNTIME_DIR", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"}) {
        const QByteArray value = qgetenv(key);
        // A present but invalid context must not silently select a different display.
        if (qEnvironmentVariableIsSet(key))
            environment.insert(QString::fromLatin1(key), value.size() <= 4095 && !value.contains('\0')
                ? QString::fromUtf8(value) : QStringLiteral("invalid-session-context"));
    }
    environment.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
    process_.setProcessEnvironment(environment);
    process_.setProgram(program);
    process_.setArguments({QStringLiteral("system"), QStringLiteral("display"), QStringLiteral("outputs-inventory"), QStringLiteral("--format"), QStringLiteral("json")});
    process_.setWorkingDirectory(QStringLiteral("/"));
    process_.setProcessChannelMode(QProcess::SeparateChannels);
    process_.setStandardInputFile(QProcess::nullDevice());
    process_.setStandardErrorFile(QProcess::nullDevice());
    QProcess::UnixProcessParameters parameters;
    parameters.flags = QProcess::UnixProcessFlag::CloseFileDescriptors;
    parameters.lowestFileDescriptorToClose = 3;
    process_.setUnixProcessParameters(parameters);
    const pid_t parentPid = getpid();
    process_.setChildProcessModifier([parentPid] {
        if (getppid() != parentPid || setpgid(0, 0) != 0 || prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != parentPid) _exit(126);
    });
    timer_.setSingleShot(true);
    connect(&process_, &QProcess::started, this, [this] { group_ = process_.processId(); });
    connect(&process_, &QProcess::readyReadStandardOutput, this, [this] {
        const QString error = drain(); if (!error.isEmpty()) complete(-1, error);
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) complete(-1, QStringLiteral("start-failed"));
    });
    connect(&process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this](int code, QProcess::ExitStatus status) {
        const QString error = drain();
        complete(code, !error.isEmpty() ? error : status == QProcess::NormalExit ? QString() : QStringLiteral("process-crashed"));
    });
    connect(&timer_, &QTimer::timeout, this, [this] { complete(-1, QStringLiteral("timeout")); });
}
void OutputsCommand::start() { timer_.start(4000); process_.start(); }
OutputsCommand::~OutputsCommand() {
    finished_ = true; timer_.stop(); QObject::disconnect(&process_, nullptr, this, nullptr); killGroup();
}
QString OutputsCommand::drain() {
    process_.setReadChannel(QProcess::StandardOutput);
    while (process_.bytesAvailable() > 0) {
        qsizetype room = 131073 - output_.size();
        if (room <= 0) return QStringLiteral("output-too-large");
        const QByteArray bytes = process_.read(std::min<qint64>(room, process_.bytesAvailable()));
        if (bytes.isEmpty()) return QStringLiteral("output-read-failed");
        output_.append(bytes);
        if (output_.size() > 131072) return QStringLiteral("output-too-large");
    }
    return {};
}
void OutputsCommand::killGroup() {
    qint64 pid = group_ > 0 ? group_ : process_.processId();
    if (pid > 0 && kill(-static_cast<pid_t>(pid), SIGKILL) != 0) process_.kill();
    group_ = 0;
    if (process_.state() != QProcess::NotRunning) (void)process_.waitForFinished(1000);
}
void OutputsCommand::complete(int code, const QString &error) {
    if (finished_) return;
    finished_ = true; timer_.stop(); QObject::disconnect(&process_, nullptr, this, nullptr); killGroup();
    Callback callback = std::move(callback_); QByteArray output = std::move(output_);
    deleteLater(); callback(code, output, error);
}
