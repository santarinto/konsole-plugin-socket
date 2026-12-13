// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "agentprotocol.h"

#include <QByteArray>
#include <QJsonValue>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>

class AgentSnapshot;
class QLocalSocket;

namespace Konsole
{
class SessionController;
}

class AgentInputHandler final : public QObject
{
    Q_OBJECT

public:
    explicit AgentInputHandler(AgentSnapshot &snapshot, QObject *parent = nullptr);

    void setController(Konsole::SessionController *controller);
    void setStateProviders(std::function<quint64()> sequence, std::function<quint64()> epoch);
    void setLinesHandler(std::function<QJsonObject(bool)> handler);
    void setHistoryHandler(std::function<QJsonObject(int)> handler);
    void acceptClient(QLocalSocket *client);
    void stop();

private:
    enum class KeyDelivery { Delivered, Unknown, Unavailable };

    void readInput();
    void processFrame(const QByteArray &frame);
    KeyDelivery sendKey(const QString &name);
    void sendSnapshot(const QJsonValue &id, int history);
    void sendOk(const QJsonValue &id);
    void sendError(const QByteArray &code, QLocalSocket *client);
    bool hasWriter() const;

    QPointer<Konsole::SessionController> _controller;
    AgentSnapshot &_snapshot;
    std::function<quint64()> _sequence;
    std::function<quint64()> _epoch;
    std::function<QJsonObject(bool)> _linesHandler;
    std::function<QJsonObject(int)> _historyHandler;
    QLocalSocket *_writer = nullptr;
    AgentProtocol::FrameDecoder _decoder;
};
