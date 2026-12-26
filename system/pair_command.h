// SPDX-License-Identifier: MIT
#pragma once
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <QSocketNotifier>
#include <functional>

// Protected descriptor adapter for SBP1; no device authority or arbitrary command selection.
class PairCommand final : public QObject {
public:
    using Packet = std::function<bool(unsigned, quint32, const QByteArray &)>;
    using Finished = std::function<void(int, const QByteArray &, const QString &)>;
    PairCommand(const QString &program, const QStringList &argv, Packet packet, Finished finished, QObject *parent);
    ~PairCommand() override;
    void start();
    bool send(unsigned op, quint32 sequence, const QByteArray &payload);
    void cancel();
private:
    void receive();
    void drain();
    void finish(int code, const QString &error);
    void stop();
    QProcess process_;
    QTimer timer_;
    QSocketNotifier *notifier_ = nullptr;
    int peer_ = -1, child_ = -1;
    qint64 group_ = 0;
    bool complete_ = false;
    unsigned packets_ = 0;
    QByteArray output_;
    Packet packet_;
    Finished finished_;
};
