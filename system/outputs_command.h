// SPDX-License-Identifier: MIT
#pragma once
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <functional>

// Only the fixed read-only output-inventory command. No argv/environment API in QML.
class OutputsCommand final : public QObject {
public:
    using Callback = std::function<void(int, const QByteArray &, const QString &)>;
    OutputsCommand(const QString &verifiedProgram, Callback callback, QObject *parent);
    ~OutputsCommand() override;
    void start();
private:
    QString drain();
    void killGroup();
    void complete(int code, const QString &error);
    QProcess process_;
    QTimer timer_;
    QByteArray output_;
    qint64 group_ = 0;
    Callback callback_;
    bool finished_ = false;
};
