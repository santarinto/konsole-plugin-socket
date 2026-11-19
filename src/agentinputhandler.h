#pragma once

#include <QByteArray>
#include <QJsonValue>
#include <QObject>
#include <QPointer>
#include <QString>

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
    void acceptClient(QLocalSocket *client);
    void stop();

private:
    void readInput();
    void processBuffer();
    void processFrame(const QByteArray &frame);
    void sendKey(const QString &name);
    void sendSnapshot(const QJsonValue &id);
    void sendError(const QByteArray &code, QLocalSocket *client);
    bool hasWriter() const;

    QPointer<Konsole::SessionController> _controller;
    AgentSnapshot &_snapshot;
    QLocalSocket *_writer = nullptr;
    QByteArray _buffer;
    bool _discardUntilNewline = false;
};
