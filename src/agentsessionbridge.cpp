#include "agentsessionbridge.h"

#include "agentprotocol.h"

#include "ScreenWindow.h"
#include "Screen.h"
#include "Emulation.h"
#include "session/Session.h"
#include "session/SessionController.h"
#include "terminalDisplay/TerminalDisplay.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QSaveFile>

Q_LOGGING_CATEGORY(agentSessionBridgeLog, "org.kde.konsole.agentsockets")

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
    _silenceTimer.setSingleShot(true);
    connect(&_silenceTimer, &QTimer::timeout, this, [this]() {
        publishCommand(_commandState.silence());
    });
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
        *error = QStringLiteral("Сессия ещё не готова");
        return false;
    }

    const QString directoryPath = _runtimeRoot + QStringLiteral("/%1").arg(_controller->session()->sessionId());
    if (!QDir(_runtimeRoot).mkdir(directoryPath)) {
        *error = QStringLiteral("Не удалось создать каталог %1").arg(directoryPath);
        return false;
    }
    _directoryPath = directoryPath;
    if (!QFile::setPermissions(_directoryPath, QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser)) {
        return failStart(QStringLiteral("Не удалось установить права 0700 на %1").arg(_directoryPath), error);
    }

    _inServer.setSocketOptions(QLocalServer::UserAccessOption);
    _outServer.setSocketOptions(QLocalServer::UserAccessOption);
    const QString inPath = _directoryPath + QStringLiteral("/in");
    const QString outPath = _directoryPath + QStringLiteral("/out");
    if (!_inServer.listen(inPath)) {
        return failStart(_inServer.errorString(), error);
    }
    if (!QFile::setPermissions(inPath, QFileDevice::ReadUser | QFileDevice::WriteUser)) {
        return failStart(QStringLiteral("Не удалось установить права 0600 на %1").arg(inPath), error);
    }
    if (!_outServer.listen(outPath)) {
        return failStart(_outServer.errorString(), error);
    }
    if (!QFile::setPermissions(outPath, QFileDevice::ReadUser | QFileDevice::WriteUser)) {
        return failStart(QStringLiteral("Не удалось установить права 0600 на %1").arg(outPath), error);
    }

    const auto initialState = currentState();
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
    _updateTimer.stop();
    _silenceTimer.stop();
    _readers.clear();
    _linesEnabled = false;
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
            AgentLineTracker tracker;
            tracker.reset(currentHead(), _dropped, _linesEpochBase);
            _readers.insert(writer, tracker);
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
            _dropped += quint64(qMax(0, dropped));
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

    if (_sourceView) {
        disconnect(_sourceView, &Konsole::TerminalDisplay::changedContentSizeSignal, this, nullptr);
    }
    if (_sourceScreenWindow) {
        disconnect(_sourceScreenWindow, nullptr, this, nullptr);
    }
    _sourceView = view;
    _sourceScreenWindow = view ? view->screenWindow() : nullptr;

    if (_sourceView) {
        connect(_sourceView, &Konsole::TerminalDisplay::changedContentSizeSignal, this, [this]() {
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
    return AgentProtocol::snapshotObject(snapshot, _coalescer.sequence(), _epoch);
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
    const int startIndex = int(relative) * columns;
    QString line = screen->text(startIndex, startIndex + columns - 1, Konsole::Screen::PlainText);
    if (line.endsWith(QLatin1Char('\n'))) {
        line.chop(1);
    }
    const auto properties = screen->getLineProperties(int(relative), int(relative));
    if (!properties.isEmpty()) {
        *wrapped = properties.constFirst().flags.f.wrapped;
    }
    return line;
}

QByteArray AgentSessionBridge::currentUpdateFrame()
{
    AgentProtocol::UpdateData update;
    update.seq = _coalescer.sequence();
    update.state = currentState();
    return AgentProtocol::encodeFrame(AgentProtocol::updateObject(update));
}

QJsonObject AgentSessionBridge::setLinesEnabled(bool enabled)
{
    _linesEnabled = enabled;
    _readers.clear();
    if (enabled) {
        _linesEpochBase = _linesEpochBase + 1;
        const quint64 head = currentHead();
        for (auto *writer : _outClients) {
            AgentLineTracker tracker;
            tracker.reset(head, _dropped, _linesEpochBase);
            _readers.insert(writer, tracker);
        }
    }
    return {{QStringLiteral("type"), QStringLiteral("lines")},
            {QStringLiteral("enabled"), enabled},
            {QStringLiteral("head"), QJsonValue::fromVariant(currentHead())},
            {QStringLiteral("epoch"), QJsonValue::fromVariant(_linesEpochBase)}};
}

void AgentSessionBridge::invalidateLines(const QString &reason)
{
    for (auto &tracker : _readers) {
        tracker.invalidate(reason);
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
    const quint64 head = currentHead();
    constexpr quint64 maxBatch = 256;
    constexpr qsizetype slowBacklog = 64;
    for (auto it = _readers.begin(); it != _readers.end(); ++it) {
        auto *writer = it.key();
        if (!writer) {
            continue;
        }
        auto &tracker = it.value();
        tracker.setDropped(_dropped);
        const auto batch = tracker.advance(head, maxBatch);
        if (batch.gap) {
            writer->offerReliable(AgentProtocol::encodeFrame(AgentProtocol::gapObject(batch.epoch, batch.gapReason, tracker.next())));
            writer->offerReliable(currentUpdateFrame());
        } else if (batch.count > 0) {
            QList<AgentProtocol::LineData> lines;
            lines.reserve(qsizetype(batch.count));
            for (quint64 index = batch.first; index < batch.first + batch.count; ++index) {
                AgentProtocol::LineData line;
                line.index = index;
                line.text = readLineText(index, &line.wrapped);
                lines.append(line);
            }
            writer->offerReliable(AgentProtocol::encodeFrame(AgentProtocol::linesObject(batch.epoch, lines)));
        }
        if (writer->reliableCount() > slowBacklog) {
            // Медленный клиент: не копим строки молча, а явно теряем и
            // пересинхронизируем его полным update.
            tracker.invalidate(QStringLiteral("slow-client"));
            const auto gap = tracker.advance(head, maxBatch);
            writer->offerReliable(AgentProtocol::encodeFrame(AgentProtocol::gapObject(gap.epoch, gap.gapReason, tracker.next())));
            writer->offerReliable(currentUpdateFrame());
            tracker.reset(head, _dropped, gap.epoch);
        }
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
    metadata.insert(QStringLiteral("title"), session->title(Konsole::Session::DisplayedTitleRole));
    const QString cwd = session->currentWorkingDirectory();
    if (!cwd.isEmpty()) {
        metadata.insert(QStringLiteral("cwd"), cwd);
    }
    metadata.insert(QStringLiteral("columns"), view->columns());
    metadata.insert(QStringLiteral("rows"), view->lines());
    metadata.insert(QStringLiteral("konsolePid"), QCoreApplication::applicationPid());
    const int shellPid = session->processId();
    if (shellPid > 0) {
        metadata.insert(QStringLiteral("shellPid"), shellPid);
    }
    metadata.insert(QStringLiteral("channels"), QJsonArray{QStringLiteral("in"), QStringLiteral("out")});
    metadata.insert(QStringLiteral("reserved"), QJsonArray{QStringLiteral("err")});

    QSaveFile file(_directoryPath + QStringLiteral("/meta.json"));
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)) {
        *error = file.errorString();
        return false;
    }
    const QByteArray json = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
    if (file.write(json) != json.size()) {
        *error = file.errorString();
        return false;
    }
    if (!file.setPermissions(QFileDevice::ReadUser | QFileDevice::WriteUser) || !file.commit()) {
        *error = file.errorString();
        return false;
    }
    return true;
}

QString AgentSessionBridge::directoryPath() const
{
    return _directoryPath;
}

bool AgentSessionBridge::isStarted() const
{
    return _started;
}
