// SPDX-License-Identifier: MIT
#pragma once
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <functional>

// Finite discovery runner. Only JSON cancellation, never credentials or SBP1.
class ScanCommand final : public QObject {
public:
    using Finished = std::function<void(int, const QByteArray &, const QString &)>;
    ScanCommand(const QString &program, const QStringList &argv, Finished finished, QObject *parent);
    ~ScanCommand() override;
    void start();
    void cancel();
private:
    void drain();
    void stop();
    void finish(int code, const QString &error);
    QProcess process_;
    QTimer timer_;
    Finished finished_;
    QByteArray output_;
    int peer_ = -1, child_ = -1;
    qint64 group_ = 0;
    bool complete_ = false, cancelled_ = false;
};
