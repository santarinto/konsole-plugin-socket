#include "agentsessionbridge.h"

#include "session/Session.h"
#include "session/SessionController.h"
#include "terminalDisplay/TerminalDisplay.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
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
    connect(&_inServer, &QLocalServer::newConnection, this, &AgentSessionBridge::acceptInput);
    connect(&_outServer, &QLocalServer::newConnection, this, [this]() {
        acceptPending(&_outServer, _outClients);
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

    _started = true;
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
    if (!_directoryPath.isEmpty()) {
        QFile::remove(_directoryPath + QStringLiteral("/meta.json"));
    }

    const QByteArray bye = QByteArrayLiteral("{\"type\":\"bye\"}\n");
    _input.stop();
    const auto outClients = _outClients;
    for (auto *client : outClients) {
        client->write(bye);
        client->flush();
        client->disconnectFromServer();
    }
    _outClients.clear();
    _inServer.close();
    _outServer.close();
    _started = false;
    if (!_directoryPath.isEmpty()) {
        QDir(_directoryPath).removeRecursively();
        _directoryPath.clear();
    }
}

void AgentSessionBridge::acceptPending(QLocalServer *server, QList<QLocalSocket *> &clients)
{
    QByteArray snapshot;
    while (server->hasPendingConnections()) {
        auto *client = server->nextPendingConnection();
        clients.append(client);
        connect(client, &QLocalSocket::disconnected, this, [this, client, &clients]() {
            clients.removeAll(client);
            client->deleteLater();
        });
        if (snapshot.isEmpty()) {
            snapshot = QJsonDocument(_snapshot.snapshot()).toJson(QJsonDocument::Compact) + '\n';
        }
        client->write(snapshot);
        client->flush();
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
    if (_controller == controller) {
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
    _view = _controller ? _controller->view() : nullptr;
    if (!_controller) {
        return;
    }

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
