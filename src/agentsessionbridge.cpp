// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentsessionbridge.h"

#include "agentprotocol.h"
#include "agentruntime.h"

#include "ScreenWindow.h"
#include "Screen.h"
#include "Emulation.h"
#include "ViewManager.h"
#include "session/Session.h"
#include "session/SessionController.h"
#include "terminalDisplay/TerminalDisplay.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QStandardPaths>

#include <limits>

Q_LOGGING_CATEGORY(agentSessionBridgeLog, "org.kde.konsole.agentsockets")

namespace
{
QString documentationPath(const QString &installedName, const QString &sourceName)
{
    const QString installed = QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                                     QStringLiteral("doc/konsole-plugin-socket/") + installedName);
    if (!installed.isEmpty()) {
        return installed;
    }
    return QDir(QStringLiteral(AGENT_SOCKETS_SOURCE_DIR)).absoluteFilePath(sourceName);
}
}

AgentSessionBridge::AgentSessionBridge(Konsole::SessionController *controller, const QString &runtimeRoot, QObject *parent)
    : QObject(parent)
    , _runtimeRoot(runtimeRoot)
    , _inServer(this)
    , _outServer(this)
    , _snapshot(this)
    , _input(_snapshot, this)
{
    _clock.start();
    _updateTimer.setSingleShot(true);
    connect(&_updateTimer, &QTimer::timeout, this, &AgentSessionBridge::emitUpdates);
    _metadataTimer.setSingleShot(true);
    connect(&_metadataTimer, &QTimer::timeout, this, &AgentSessionBridge::refreshMetadata);
    _silenceTimer.setSingleShot(true);
    connect(&_silenceTimer, &QTimer::timeout, this, [this]() {
        publishCommand(_commandState.silence());
    });
    _linesDrainTimer.setSingleShot(true);
    connect(&_linesDrainTimer, &QTimer::timeout, this, &AgentSessionBridge::flushLines);
    connect(&_inServer, &QLocalServer::newConnection, this, &AgentSessionBridge::acceptInput);
    connect(&_outServer, &QLocalServer::newConnection, this, &AgentSessionBridge::acceptPending);
    connect(&_snapshot, &AgentSnapshot::sourceChanged, this, [this]() {
        updateSource(false);
        scheduleUpdate();
    });
    _input.setStateProviders([this]() {
        return _coalescer.sequence();
    }, [this]() {
        return _epoch;
    });
    _input.setLinesHandler([this](bool enabled) {
        return setLinesEnabled(enabled);
    });
    _input.setHistoryHandler([this](int count) {
        return historySnapshot(count);
    });
    updateController(controller);
}

AgentSessionBridge::~AgentSessionBridge()
{
    stop();
}

bool AgentSessionBridge::start(QString *error)
{
    if (_started) {
        return true;
    }
    if (!_controller || !_controller->session() || !_controller->view()) {
        *error = QStringLiteral("The session is not ready yet");
        return false;
    }

    // The hash is generated per enabled-socket lifetime; clients resuming a
    // remembered path still verify instanceId in meta.json.
    _instanceId = AgentRuntime::createInstanceId();
    _startedAt = AgentRuntime::currentStartedAt();
    _animalName.clear();
    const QString directoryBase = AgentRuntime::sessionDirectoryBase(sessionNameBase(_controller->session()), _runtimeRoot);
    if (directoryBase.isEmpty()) {
        *error = QStringLiteral("Runtime path %1 is too long for a Unix socket").arg(_runtimeRoot);
        return false;
    }
    QString directoryPath;
    QString candidate;
    for (int attempt = 0; attempt < 16; ++attempt) {
        candidate = _runtimeRoot + QLatin1Char('/')
            + AgentRuntime::sessionDirectoryName(directoryBase, AgentRuntime::createDirectoryHash());
        if (QDir(_runtimeRoot).mkdir(candidate)) {
            directoryPath = candidate;
            break;
        }
        if (!QFileInfo::exists(candidate)) {
            break;
        }
    }
    if (directoryPath.isEmpty()) {
        *error = QStringLiteral("Failed to create directory %1").arg(candidate);
        return false;
    }
    _directoryPath = directoryPath;
    if (!QFile::setPermissions(_directoryPath, QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser)) {
        return failStart(QStringLiteral("Failed to set permissions 0700 on %1").arg(_directoryPath), error);
    }

    _inServer.setSocketOptions(QLocalServer::NoOptions);
    _outServer.setSocketOptions(QLocalServer::NoOptions);
    const QString inPath = _directoryPath + QStringLiteral("/in");
    const QString outPath = _directoryPath + QStringLiteral("/out");
    if (!_inServer.listen(inPath)) {
        return failStart(_inServer.errorString(), error);
    }
    if (!QFile::setPermissions(inPath, QFileDevice::ReadUser | QFileDevice::WriteUser)) {
        return failStart(QStringLiteral("Failed to set permissions 0600 on %1").arg(inPath), error);
    }
    if (!_outServer.listen(outPath)) {
        return failStart(_outServer.errorString(), error);
    }
    if (!QFile::setPermissions(outPath, QFileDevice::ReadUser | QFileDevice::WriteUser)) {
        return failStart(QStringLiteral("Failed to set permissions 0600 on %1").arg(outPath), error);
    }

    const auto initialState = currentState();
    _sessionName = chooseSessionName(_controller->session());
    _labels = AgentRuntime::labelsFromEnvironment(
        _controller->session() ? _controller->session()->environment() : QStringList(),
        {
            {QStringLiteral("KONSOLE_AGENT_PROJECT"), qEnvironmentVariable("KONSOLE_AGENT_PROJECT")},
            {QStringLiteral("KONSOLE_AGENT_ROLE"), qEnvironmentVariable("KONSOLE_AGENT_ROLE")},
            {QStringLiteral("KONSOLE_AGENT_AGENT"), qEnvironmentVariable("KONSOLE_AGENT_AGENT")},
        });
    _started = true;
    _coalescer.prime(initialState);
    if (!writeMetadata(error)) {
        stop();
        return false;
    }
    return true;
}

bool AgentSessionBridge::failStart(const QString &message, QString *error)
{
    stop();
    *error = message;
    return false;
}

void AgentSessionBridge::stop()
{
    _started = false;
    _animalName.clear();
    _updateTimer.stop();
    _metadataTimer.stop();
    _lastMetadata.clear();
    _silenceTimer.stop();
    _readers.clear();
    _linesEnabled = false;
    _linesDrainTimer.stop();
    if (!_directoryPath.isEmpty()) {
        QFile::remove(_directoryPath + QStringLiteral("/meta.json"));
    }

    _input.stop();
    const auto outClients = _outClients;
    for (auto *client : outClients) {
        client->finish(AgentProtocol::byeFrame());
    }
    _outClients.clear();
    _inServer.close();
    _outServer.close();
    if (!_directoryPath.isEmpty()) {
        QDir(_directoryPath).removeRecursively();
        _directoryPath.clear();
    }
}

void AgentSessionBridge::acceptPending()
{
    while (_outServer.hasPendingConnections()) {
        const QByteArray initial = AgentProtocol::encodeFrame(currentSnapshot());
        auto *writer = new AgentSocketWriter(_outServer.nextPendingConnection(), this);
        _outClients.append(writer);
        if (_linesEnabled) {
            ReaderState reader;
            reader.tracker.reset(currentHead(), _dropped, _linesEpochBase);
            _readers.insert(writer, reader);
        }
        connect(writer, &AgentSocketWriter::closed, this, [this, writer]() {
            _outClients.removeAll(writer);
            _readers.remove(writer);
        });
        writer->offer(initial);
    }
}

void AgentSessionBridge::acceptInput()
{
    while (_inServer.hasPendingConnections()) {
        _input.acceptClient(_inServer.nextPendingConnection());
    }
}

void AgentSessionBridge::updateController(Konsole::SessionController *controller)
{
    _snapshot.setSession(controller ? controller->session().data() : nullptr);
    _input.setController(controller);
    const QPointer<Konsole::TerminalDisplay> nextView = controller ? controller->view() : nullptr;
    const bool sourceReset = _controller != controller || _view != nextView;
    if (!sourceReset) {
        updateSource(false);
        updateMetadata();
        return;
    }

    if (_controller) {
        disconnect(_controller, nullptr, this, nullptr);
    }
    if (_view) {
        disconnect(_view, nullptr, this, nullptr);
    }
    _controller = controller;
    _view = nextView;
    updateSource(true);
    if (_emulation) {
        disconnect(_emulation, nullptr, this, nullptr);
        _emulation = nullptr;
    }
    if (!_controller) {
        _silenceTimer.stop();
        _commandState.reset();
        return;
    }
    scheduleUpdate();

    _emulation = _controller->session()->emulation();
    if (_emulation) {
        connect(_emulation, &Konsole::Emulation::osc777Received, this, &AgentSessionBridge::handleOsc777);
        connect(_emulation, &Konsole::Emulation::updateDroppedLines, this, [this](int dropped) {
            const int delta = qMax(0, dropped);
            if (delta == 0) {
                return;
            }
            auto *screen = _sourceScreenWindow ? _sourceScreenWindow->screen() : nullptr;
            const int history = screen ? screen->getHistLines() : 0;
            const int shrunk = qMax(0, _lastHistLines - history);
            // reset (RIS) сообщает о dump экрана, не удаляя history: прирост
            // dropped не равен убыли history. Обычный front-drop равен.
            invalidateLines(delta == shrunk ? QStringLiteral("history-drop") : QStringLiteral("reset"));
            _dropped += quint64(delta);
            _lastHistLines = history;
        });
    }
    // Порядок Mode обязан совпадать с REPL_* из Screen.h.
    static_assert(AgentCommandState::None == REPL_None && AgentCommandState::Prompt == REPL_PROMPT
                      && AgentCommandState::Input == REPL_INPUT && AgentCommandState::Output == REPL_OUTPUT,
                  "AgentCommandState::Mode must mirror Screen REPL modes");

    connect(_controller, &Konsole::SessionController::rawTitleChanged, this, &AgentSessionBridge::updateMetadata);
    connect(_controller, &Konsole::SessionController::titleChanged, this, &AgentSessionBridge::updateMetadata);
    connect(_controller, &Konsole::SessionController::currentDirectoryChanged, this, &AgentSessionBridge::updateMetadata);
    const QPointer<Konsole::Session> session = _controller->session();
    auto *expiredController = _controller.data();
    connect(_controller, &QObject::destroyed, this, [this, session, expiredController]() {
        if (!session) {
            updateController(nullptr);
            return;
        }
        Konsole::SessionController *fallback = nullptr;
        const auto views = session->views();
        for (auto *view : views) {
            if (!view) {
                continue;
            }
            auto *candidate = view->sessionController();
            if (!candidate || candidate == expiredController) {
                continue;
            }
            if (view->hasFocus()) {
                fallback = candidate;
                break;
            }
            if (!fallback) {
                fallback = candidate;
            }
        }
        updateController(fallback);
    });
    if (_view) {
        connect(_view, &Konsole::TerminalDisplay::changedContentSizeSignal, this, &AgentSessionBridge::updateMetadata);
    }
}

void AgentSessionBridge::updateSource(bool forceEpoch)
{
    auto *view = _snapshot.sourceView();
    if (forceEpoch || view != _sourceView) {
        ++_epoch;
        invalidateLines(QStringLiteral("source-change"));
    }

    if (_sourceSizeConnection) {
        disconnect(_sourceSizeConnection);
        _sourceSizeConnection = {};
    }
    if (_sourceScreenWindow) {
        disconnect(_sourceScreenWindow, nullptr, this, nullptr);
    }
    _sourceView = view;
    _sourceScreenWindow = view ? view->screenWindow() : nullptr;

    if (_sourceView) {
        _sourceSizeConnection = connect(_sourceView, &Konsole::TerminalDisplay::changedContentSizeSignal, this, [this]() {
            invalidateLines(QStringLiteral("resize"));
            flushLines();
            scheduleUpdate();
        });
    }
    if (!_sourceScreenWindow) {
        return;
    }
    connect(_sourceScreenWindow, &Konsole::ScreenWindow::outputChanged, this, &AgentSessionBridge::scheduleUpdate);
    connect(_sourceScreenWindow, &Konsole::ScreenWindow::outputChanged, this, &AgentSessionBridge::handleOutputChanged);
    connect(_sourceScreenWindow, &Konsole::ScreenWindow::outputChanged, this, &AgentSessionBridge::scheduleMetadataUpdate);
    connect(_sourceScreenWindow, &Konsole::ScreenWindow::scrolled, this, &AgentSessionBridge::scheduleUpdate);
    connect(_sourceScreenWindow, &Konsole::ScreenWindow::screenAboutToChange, this, [this]() {
        ++_epoch;
        invalidateLines(QStringLiteral("screen-change"));
        QTimer::singleShot(0, this, &AgentSessionBridge::scheduleUpdate);
    });
    if (_linesEnabled) {
        flushLines();
    }
}

AgentProtocol::UpdateState AgentSessionBridge::currentState()
{
    AgentProtocol::UpdateState state;
    state.snapshot = _snapshot.snapshotData();
    state.epoch = _epoch;
    if (_controller && _controller->session() && !_controller->session()->isPrimaryScreen()) {
        state.buffer = AgentProtocol::Buffer::Alternate;
    }
    return state;
}

QJsonObject AgentSessionBridge::currentSnapshot()
{
    const auto snapshot = _snapshot.snapshotData();
    auto object = AgentProtocol::snapshotObject(snapshot, _coalescer.sequence(), _epoch);
    // meta.json lags this by up to 500 ms. A new out reader, including MCP
    // read_screen, must see the paste mode that a text frame would use now.
    const auto *session = _controller ? _controller->session().data() : nullptr;
    const auto *emulation = session ? session->emulation() : nullptr;
    object.insert(QStringLiteral("bracketedPaste"), emulation && emulation->programBracketedPasteMode());
    return object;
}

void AgentSessionBridge::scheduleUpdate()
{
    if (!_started) {
        return;
    }
    handleResult(_coalescer.schedule(currentState(), _clock.elapsed()));
}

void AgentSessionBridge::emitUpdates()
{
    handleResult(_coalescer.fire(_clock.elapsed()));
}

void AgentSessionBridge::scheduleMetadataUpdate()
{
    if (_started && !_metadataTimer.isActive()) {
        _metadataTimer.start(500);
    }
}

void AgentSessionBridge::refreshMetadata()
{
    if (!_started || !_controller || !_controller->session()) {
        return;
    }
    updateMetadata();
}

void AgentSessionBridge::handleResult(const AgentUpdateCoalescer::Result &result)
{
    if (result.update) {
        publishUpdate(*result.update);
    }
    if (result.deadline) {
        const qint64 remaining = qMax<qint64>(0, *result.deadline - _clock.elapsed());
        _updateTimer.start(static_cast<int>(remaining));
    } else {
        _updateTimer.stop();
    }
}

void AgentSessionBridge::publishUpdate(const AgentProtocol::UpdateData &update)
{
    const QByteArray frame = AgentProtocol::encodeFrame(AgentProtocol::updateObject(update));
    const auto outClients = _outClients;
    for (auto *client : outClients) {
        client->offer(frame);
    }
}

void AgentSessionBridge::publishCommand(const AgentCommandState::Event &event)
{
    if (!event.valid() || _outClients.isEmpty()) {
        return;
    }
    const QByteArray frame = AgentProtocol::encodeFrame(
        AgentProtocol::commandObject(event.source, event.event, event.commandId, event.status, event.exitCode));
    const auto outClients = _outClients;
    for (auto *client : outClients) {
        client->offerReliable(frame);
    }
}

void AgentSessionBridge::handleOsc777(const QStringList &params)
{
    if (!_started || params.isEmpty()) {
        return;
    }
    // OSC 777 приходит от программы в терминале и является недоверенной
    // подсказкой shell integration, а не точным состоянием процесса.
    if (params.first() == QLatin1String("preexec")) {
        publishCommand(_commandState.preexec());
    } else if (params.first() == QLatin1String("precmd")) {
        publishCommand(_commandState.precmd());
    }
}

void AgentSessionBridge::handleOutputChanged()
{
    if (!_started || !_sourceScreenWindow || !_controller || !_controller->session()) {
        return;
    }
    // Alternate screen (vim/less/htop) имеет собственный replMode: не
    // трактуем его переходы как завершение команды primary-экрана.
    if (!_controller->session()->isPrimaryScreen()) {
        return;
    }
    auto *screen = _sourceScreenWindow->screen();
    if (!screen) {
        return;
    }

    const int mode = screen->replMode();
    bool errorFlag = false;
    if (_commandState.mode() == AgentCommandState::Output && mode != AgentCommandState::Output) {
        errorFlag = commandHadError();
    }
    if (mode == AgentCommandState::Output && _commandState.mode() != AgentCommandState::Output) {
        _commandOutputStart = screen->getHistLines() + screen->replModeStart().first;
    }
    publishCommand(_commandState.replMode(mode, errorFlag));
    flushLines();

    // Собственный silence-таймер: не трогает пользовательские monitor
    // prompt/silence и не создаёт desktop notifications. Тишина относится
    // только к активной команде.
    if (_commandState.active()) {
        _silenceTimer.start(2000);
    } else {
        _silenceTimer.stop();
    }
}

bool AgentSessionBridge::commandHadError()
{
    auto *screen = _sourceScreenWindow ? _sourceScreenWindow->screen() : nullptr;
    if (!screen) {
        return false;
    }
    const int lastLine = screen->getHistLines() + screen->getLines() - 1;
    const int start = qBound(0, _commandOutputStart, lastLine);
    const int end = qBound(start, screen->getHistLines() + screen->getCursorY(), lastLine);
    const auto properties = screen->getLineProperties(start, end);
    for (const auto &property : properties) {
        if (property.flags.f.error) {
            return true;
        }
    }
    return false;
}

quint64 AgentSessionBridge::currentHead() const
{
    auto *screen = _sourceScreenWindow ? _sourceScreenWindow->screen() : nullptr;
    if (!screen) {
        return _dropped;
    }
    return _dropped + quint64(screen->getHistLines() + screen->getCursorY());
}

QString AgentSessionBridge::readLineText(quint64 absolute, bool *wrapped)
{
    *wrapped = false;
    auto *screen = _sourceScreenWindow ? _sourceScreenWindow->screen() : nullptr;
    if (!screen || absolute < _dropped) {
        return {};
    }
    const quint64 relative = absolute - _dropped;
    if (relative >= quint64(screen->getHistLines() + screen->getLines())) {
        return {};
    }
    const int columns = _sourceScreenWindow->windowColumns();
    const qint64 startIndex = qint64(relative) * columns;
    if (startIndex > std::numeric_limits<int>::max() - columns) {
        return {};
    }
    QString line = screen->text(int(startIndex), int(startIndex) + columns - 1, Konsole::Screen::PlainText);
    if (line.endsWith(QLatin1Char('\n'))) {
        line.chop(1);
    }
    const auto properties = screen->getLineProperties(int(relative), int(relative));
    if (!properties.isEmpty()) {
        *wrapped = properties.constFirst().flags.f.wrapped;
    }
    return line;
}

QJsonObject AgentSessionBridge::historySnapshot(int count)
{
    const quint64 head = currentHead();
    const quint64 available = head > _dropped ? head - _dropped : 0;
    const quint64 selected = qMin(available, quint64(qMax(0, count)));
    const quint64 first = head - selected;
    QList<AgentProtocol::LineData> lines;
    lines.reserve(qsizetype(selected));
    for (quint64 index = first; index < head; ++index) {
        AgentProtocol::LineData line;
        line.index = index;
        line.text = readLineText(index, &line.wrapped);
        lines.append(line);
    }
    return AgentProtocol::historyObject(_dropped, head, lines);
}

QByteArray AgentSessionBridge::currentUpdateFrame()
{
    AgentProtocol::UpdateData update;
    // Новый seq: resync после gap не должен быть отброшен дедупликацией клиента.
    update.seq = _coalescer.reserveSequence();
    update.state = currentState();
    return AgentProtocol::encodeFrame(AgentProtocol::updateObject(update));
}

QJsonObject AgentSessionBridge::setLinesEnabled(bool enabled)
{
    _linesEnabled = enabled;
    _readers.clear();
    _linesDrainTimer.stop();
    if (enabled) {
        _linesEpochBase = _linesEpochBase + 1;
        auto *screen = _sourceScreenWindow ? _sourceScreenWindow->screen() : nullptr;
        _lastHistLines = screen ? screen->getHistLines() : 0;
        const quint64 head = currentHead();
        for (auto *writer : _outClients) {
            ReaderState reader;
            reader.tracker.reset(head, _dropped, _linesEpochBase);
            _readers.insert(writer, reader);
        }
    }
    return {{QStringLiteral("type"), QStringLiteral("lines")},
            {QStringLiteral("enabled"), enabled},
            {QStringLiteral("head"), QJsonValue::fromVariant(currentHead())},
            {QStringLiteral("epoch"), QJsonValue::fromVariant(_linesEpochBase)}};
}

void AgentSessionBridge::invalidateLines(const QString &reason)
{
    for (auto &reader : _readers) {
        reader.tracker.invalidate(reason);
    }
}

void AgentSessionBridge::flushLines()
{
    if (!_linesEnabled || !_started || !_sourceScreenWindow || !_controller || !_controller->session()) {
        return;
    }
    if (!_controller->session()->isPrimaryScreen()) {
        return;
    }
    auto *screen = _sourceScreenWindow->screen();
    if (!screen) {
        return;
    }
    _lastHistLines = screen->getHistLines();
    const quint64 head = currentHead();
    constexpr quint64 maxBatch = 256;
    constexpr int drainBudget = 512;
    constexpr qsizetype slowBacklog = 8;
    constexpr qsizetype resumeBacklog = 2;

    QByteArray resyncFrame;
    const auto resync = [&]() -> const QByteArray & {
        if (resyncFrame.isEmpty()) {
            resyncFrame = currentUpdateFrame();
        }
        return resyncFrame;
    };

    bool more = false;
    const auto writers = _readers.keys();
    for (auto *writer : writers) {
        auto iterator = _readers.find(writer);
        if (iterator == _readers.end() || !writer) {
            continue;
        }
        auto &reader = iterator.value();
        reader.tracker.setDropped(_dropped);
        if (reader.paused) {
            if (writer->reliableCount() > resumeBacklog) {
                continue;
            }
            reader.paused = false;
            reader.tracker.reset(head, _dropped, reader.tracker.epoch() + 1);
        }

        int sent = 0;
        while (sent < drainBudget) {
            const auto batch = reader.tracker.advance(head, maxBatch);
            if (batch.gap) {
                writer->offerReliable(AgentProtocol::encodeFrame(AgentProtocol::gapObject(batch.epoch, batch.gapReason, reader.tracker.next())));
                writer->offerReliable(resync());
                break;
            }
            if (batch.count == 0) {
                break;
            }
            QList<AgentProtocol::LineData> lines;
            lines.reserve(qsizetype(batch.count));
            for (quint64 index = batch.first; index < batch.first + batch.count; ++index) {
                AgentProtocol::LineData line;
                line.index = index;
                line.text = readLineText(index, &line.wrapped);
                lines.append(line);
            }
            writer->offerReliable(AgentProtocol::encodeFrame(AgentProtocol::linesObject(batch.epoch, lines)));
            sent += int(batch.count);
        }
        if (reader.tracker.next() < head) {
            more = true;
        }
        if (writer->reliableCount() > slowBacklog) {
            // Медленный клиент: останавливаем производство и пересинхронизируем
            // его gap + полным update. Очередь не растёт дальше порога.
            reader.tracker.invalidate(QStringLiteral("slow-client"));
            const auto gap = reader.tracker.advance(head, maxBatch);
            writer->offerReliable(AgentProtocol::encodeFrame(AgentProtocol::gapObject(gap.epoch, gap.gapReason, reader.tracker.next())));
            writer->offerReliable(resync());
            reader.tracker.reset(head, _dropped, gap.epoch);
            reader.paused = true;
        }
    }
    if (more) {
        _linesDrainTimer.start(0);
    }
}

void AgentSessionBridge::updateMetadata()
{
    if (!_started) {
        return;
    }
    QString error;
    if (!writeMetadata(&error)) {
        qCWarning(agentSessionBridgeLog) << error;
        scheduleMetadataUpdate();
    }
}

void AgentSessionBridge::setAnimalName(const QString &animalName)
{
    const QString normalized = animalName.trimmed();
    if (_animalName == normalized) {
        return;
    }
    // Keep the intended plugin state even if this write fails: the animal
    // allocation already changed. A later metadata write or the retry timer
    // publishes the retained value once the filesystem recovers.
    _animalName = normalized;
    if (!_started) {
        return;
    }
    QString error;
    if (!writeMetadata(&error)) {
        qCWarning(agentSessionBridgeLog) << error;
        scheduleMetadataUpdate();
    }
}

bool AgentSessionBridge::writeMetadata(QString *error)
{
    if (!_started || !_controller || !_controller->session() || !_controller->view()) {
        return true;
    }

    auto session = _controller->session();
    auto view = _controller->view();
    QJsonObject metadata;
    metadata.insert(QStringLiteral("version"), 1);
    metadata.insert(QStringLiteral("id"), session->sessionId());
    metadata.insert(QStringLiteral("sessionId"), session->sessionId());
    metadata.insert(QStringLiteral("instanceId"), _instanceId);
    metadata.insert(QStringLiteral("startedAt"), _startedAt);
    metadata.insert(QStringLiteral("name"), _sessionName);
    metadata.insert(QStringLiteral("animal"),
                    _animalName.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(_animalName));
    if (!_labels.isEmpty()) {
        metadata.insert(QStringLiteral("labels"), _labels);
    }
    QString title = session->getDynamicTitle().simplified();
    if (title.isEmpty()) {
        title = session->title(Konsole::Session::NameRole);
    }
    metadata.insert(QStringLiteral("title"), title);
    const QString cwd = session->currentWorkingDirectory();
    if (!cwd.isEmpty()) {
        metadata.insert(QStringLiteral("cwd"), cwd);
    }
    metadata.insert(QStringLiteral("bracketedPaste"), session->emulation() && session->emulation()->programBracketedPasteMode());
    metadata.insert(QStringLiteral("columns"), view->columns());
    metadata.insert(QStringLiteral("rows"), view->lines());
    metadata.insert(QStringLiteral("konsolePid"), QCoreApplication::applicationPid());
    if (auto *manager = qobject_cast<Konsole::ViewManager *>(_controller->parent())) {
        metadata.insert(QStringLiteral("windowId"), manager->managerId());
    }
    const int shellPid = session->processId();
    if (shellPid > 0) {
        metadata.insert(QStringLiteral("shellPid"), shellPid);
    }
    metadata.insert(QStringLiteral("channels"), QJsonArray{QStringLiteral("in"), QStringLiteral("out")});
    metadata.insert(QStringLiteral("reserved"), QJsonArray{QStringLiteral("err")});
    metadata.insert(QStringLiteral("framing"), QStringLiteral("ndjson"));
    metadata.insert(QStringLiteral("docs"),
                    QJsonObject{
                        {QStringLiteral("readme"), documentationPath(QStringLiteral("README.md"), QStringLiteral("README.md"))},
                        {QStringLiteral("quickstart"),
                         documentationPath(QStringLiteral("docs/agent-quickstart.md"), QStringLiteral("docs/agent-quickstart.md"))},
                        {QStringLiteral("url"),
                         QStringLiteral("https://github.com/santarinto/konsole-plugin-socket/blob/main/README.md")},
                        {QStringLiteral("quickstartUrl"),
                         QStringLiteral("https://github.com/santarinto/konsole-plugin-socket/blob/main/docs/agent-quickstart.md")},
                    });
    metadata.insert(QStringLiteral("in"),
                    QJsonObject{
                        {QStringLiteral("frames"),
                         QJsonArray{QStringLiteral("text"), QStringLiteral("key"), QStringLiteral("snapshot"), QStringLiteral("lines")}},
                        {QStringLiteral("hints"),
                         QJsonArray{
                             QStringLiteral("Without {submit:true}, send Enter as a separate key frame; text never submits implicitly."),
                             QStringLiteral("A text frame with {submit:true} inserts the text and presses Enter as one atomic unit."),
                             QStringLiteral("Send text in one frame; when snapshot.bracketedPaste is true it is delivered as one bracketed paste."),
                             QStringLiteral("text/key succeed silently without id; with id the reply is {type:ok,id}."),
                             QStringLiteral("Errors arrive as {type:error,code} on the in channel."),
                         }},
                    });

    const QByteArray json = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
    const QString metadataPath = _directoryPath + QStringLiteral("/meta.json");
    if (json == _lastMetadata && QFileInfo::exists(metadataPath)) {
        return true;
    }
    QSaveFile file(metadataPath);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)) {
        *error = file.errorString();
        return false;
    }
    if (file.write(json) != json.size()) {
        *error = file.errorString();
        return false;
    }
    if (!file.setPermissions(QFileDevice::ReadUser | QFileDevice::WriteUser) || !file.commit()) {
        *error = file.errorString();
        return false;
    }
    _lastMetadata = json;
    return true;
}

QString AgentSessionBridge::sessionNameBase(Konsole::Session *session) const
{
    // The override comes from the session environment (Konsole profile or the
    // environment Konsole was started with). An export inside the tab's shell
    // is not visible here: the shell runs after Konsole built this list.
    QString override;
    if (session) {
        const QString prefix = QStringLiteral("KONSOLE_AGENT_SESSION_NAME=");
        for (const QString &entry : session->environment()) {
            if (entry.startsWith(prefix)) {
                override = entry.mid(prefix.size());
                break;
            }
        }
    }
    if (override.isEmpty()) {
        override = qEnvironmentVariable("KONSOLE_AGENT_SESSION_NAME");
    }

    QString base = AgentRuntime::slugify(override);
    if (base.isEmpty() && session) {
        base = AgentRuntime::preferredSessionName(session->currentWorkingDirectory(),
                                                   session->title(Konsole::Session::DisplayedTitleRole));
    }
    if (base.isEmpty() || AgentRuntime::isReservedSessionName(base)) {
        base = QStringLiteral("session");
    }
    return base;
}

QString AgentSessionBridge::chooseSessionName(Konsole::Session *session) const
{
    return AgentRuntime::uniqueSessionName(_runtimeRoot, sessionNameBase(session), QFileInfo(_directoryPath).fileName());
}

bool AgentSessionBridge::renameSession(const QString &name, QString *error)
{
    if (!_started) {
        *error = QStringLiteral("The session is not enabled.");
        return false;
    }
    const QString base = AgentRuntime::slugify(name);
    if (base.isEmpty()) {
        *error = QStringLiteral("The name must contain at least one letter or digit, and must not be \".\" or \"..\".");
        return false;
    }
    if (AgentRuntime::isReservedSessionName(base)) {
        *error = QStringLiteral("\"%1\" looks like a session or instance id; pick a different name.").arg(base);
        return false;
    }
    const QString previous = _sessionName;
    _sessionName = AgentRuntime::uniqueSessionName(_runtimeRoot, base, QFileInfo(_directoryPath).fileName());
    if (!writeMetadata(error)) {
        _sessionName = previous;
        return false;
    }
    return true;
}

QString AgentSessionBridge::directoryPath() const
{
    return _directoryPath;
}

QString AgentSessionBridge::sessionName() const
{
    return _sessionName;
}

bool AgentSessionBridge::isStarted() const
{
    return _started;
}
