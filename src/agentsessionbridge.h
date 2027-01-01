// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "agentinputhandler.h"
#include "agentsocketwriter.h"
#include "agentsnapshot.h"
#include "agentupdatecoalescer.h"
#include "agentcommandstate.h"
#include "agentlinetracker.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QLocalServer>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>

namespace Konsole
{
class Emulation;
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
    /// Structured animal label allocated by the plugin for this socket lifetime;
    /// an empty string writes JSON null.
    void setAnimalName(const QString &animalName);
    /// Sets a user-chosen name (slugified, made unique among live sessions).
    /// On failure the previous name is kept and ``error`` explains why.
    bool renameSession(const QString &name, QString *error);

    QString directoryPath() const;
    QString sessionName() const;
    bool isStarted() const;

private:
    bool failStart(const QString &message, QString *error);
    bool writeMetadata(QString *error);
    QString sessionNameBase(Konsole::Session *session) const;
    QString chooseSessionName(Konsole::Session *session) const;
    void acceptPending();
    void acceptInput();
    void updateSource(bool forceEpoch);
    void scheduleUpdate();
    void scheduleMetadataUpdate();
    void refreshMetadata();
    void emitUpdates();
    void handleResult(const AgentUpdateCoalescer::Result &result);
    void publishUpdate(const AgentProtocol::UpdateData &update);
    void publishCommand(const AgentCommandState::Event &event);
    void handleOutputChanged();
    void handleOsc777(const QStringList &params);
    bool commandHadError();
    QJsonObject setLinesEnabled(bool enabled);
    void flushLines();
    void invalidateLines(const QString &reason);
    quint64 currentHead() const;
    QString readLineText(quint64 absolute, bool *wrapped);
    QJsonObject historySnapshot(int count);
    QByteArray currentUpdateFrame();
    AgentProtocol::UpdateState currentState();
    QJsonObject currentSnapshot();

    QPointer<Konsole::SessionController> _controller;
    QPointer<Konsole::TerminalDisplay> _view;
    QPointer<Konsole::TerminalDisplay> _sourceView;
    QPointer<Konsole::ScreenWindow> _sourceScreenWindow;
    QPointer<Konsole::Emulation> _emulation;
    QString _runtimeRoot;
    QString _directoryPath;
    QString _instanceId;
    QString _startedAt;
    QString _sessionName;
    QString _animalName;
    QJsonObject _labels;
    QLocalServer _inServer;
    QLocalServer _outServer;
    QList<AgentSocketWriter *> _outClients;
    AgentSnapshot _snapshot;
    AgentInputHandler _input;
    AgentUpdateCoalescer _coalescer;
    QTimer _updateTimer;
    QTimer _metadataTimer;
    QByteArray _lastMetadata;
    QElapsedTimer _clock;
    AgentCommandState _commandState;
    QTimer _silenceTimer;
    int _commandOutputStart = 0;
    struct ReaderState {
        AgentLineTracker tracker;
        bool paused = false;
    };
    QHash<AgentSocketWriter *, ReaderState> _readers;
    QTimer _linesDrainTimer;
    bool _linesEnabled = false;
    quint64 _dropped = 0;
    quint64 _linesEpochBase = 0;
    int _lastHistLines = 0;
    QMetaObject::Connection _sourceSizeConnection;
    quint64 _epoch = 0;
    bool _started = false;
};
