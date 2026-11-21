#pragma once

#include "agentinputhandler.h"
#include "agentsocketwriter.h"
#include "agentsnapshot.h"
#include "agentupdatecoalescer.h"

#include <QElapsedTimer>
#include <QLocalServer>
#include <QPointer>
#include <QString>
#include <QTimer>

namespace Konsole
{
class ScreenWindow;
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
    void acceptPending();
    void acceptInput();
    void updateSource(bool forceEpoch);
    void scheduleUpdate();
    void emitUpdates();
    void handleResult(const AgentUpdateCoalescer::Result &result);
    void publishUpdate(const AgentProtocol::UpdateData &update);
    AgentProtocol::UpdateState currentState();
    QJsonObject currentSnapshot();

    QPointer<Konsole::SessionController> _controller;
    QPointer<Konsole::TerminalDisplay> _view;
    QPointer<Konsole::TerminalDisplay> _sourceView;
    QPointer<Konsole::ScreenWindow> _sourceScreenWindow;
    QString _runtimeRoot;
    QString _directoryPath;
    QLocalServer _inServer;
    QLocalServer _outServer;
    QList<AgentSocketWriter *> _outClients;
    AgentSnapshot _snapshot;
    AgentInputHandler _input;
    AgentUpdateCoalescer _coalescer;
    QTimer _updateTimer;
    QElapsedTimer _clock;
    quint64 _epoch = 0;
    bool _started = false;
};
