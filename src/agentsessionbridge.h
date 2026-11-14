#pragma once

#include <QLocalServer>
#include <QPointer>
#include <QString>

namespace Konsole
{
class Session;
class SessionController;
class TerminalDisplay;
}

class QLocalSocket;

class AgentSessionBridge final : public QObject
{
    Q_OBJECT

public:
    explicit AgentSessionBridge(Konsole::SessionController *controller, const QString &runtimeRoot, QObject *parent = nullptr);
    ~AgentSessionBridge() override;

    bool start(QString *error);
    void stop();
    void updateController(Konsole::SessionController *controller);
    void updateMetadata();

    QString directoryPath() const;
    bool isStarted() const;

private:
    bool failStart(const QString &message, QString *error);
    bool writeMetadata(QString *error);
    void acceptPending(QLocalServer *server, QList<QLocalSocket *> &clients);

    QPointer<Konsole::SessionController> _controller;
    QString _runtimeRoot;
    QString _directoryPath;
    QLocalServer _inServer;
    QLocalServer _outServer;
    QList<QLocalSocket *> _inClients;
    QList<QLocalSocket *> _outClients;
    bool _started = false;
};
