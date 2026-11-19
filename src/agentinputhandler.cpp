#include "agentinputhandler.h"

#include "agentsnapshot.h"

#include "Emulation.h"
#include "session/Session.h"
#include "session/SessionController.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QKeyEvent>
#include <QLocalSocket>

namespace
{
constexpr qint64 MAX_FRAME_SIZE = 8 * 1024 * 1024;

bool validText(const QString &text)
{
    for (const auto &character : text) {
        if (character.category() == QChar::Other_Control) {
            return false;
        }
        const ushort code = character.unicode();
        if ((code >= 0x202a && code <= 0x202e) || (code >= 0x2066 && code <= 0x2069)) {
            return false;
        }
    }
    return true;
}
}

AgentInputHandler::AgentInputHandler(AgentSnapshot &snapshot, QObject *parent)
    : QObject(parent)
    , _snapshot(snapshot)
{
}

void AgentInputHandler::setController(Konsole::SessionController *controller)
{
    _controller = controller;
}

bool AgentInputHandler::hasWriter() const
{
    return _writer != nullptr;
}

void AgentInputHandler::acceptClient(QLocalSocket *client)
{
    if (hasWriter()) {
        sendError(QByteArrayLiteral("busy"), client);
        client->disconnectFromServer();
        client->deleteLater();
        return;
    }

    _writer = client;
    _buffer.clear();
    _discardUntilNewline = false;
    connect(client, &QLocalSocket::readyRead, this, &AgentInputHandler::readInput);
    connect(client, &QLocalSocket::disconnected, this, [this, client]() {
        if (_writer == client) {
            _writer = nullptr;
            _buffer.clear();
            _discardUntilNewline = false;
        }
        client->deleteLater();
    });
}

void AgentInputHandler::stop()
{
    if (_writer) {
        const QByteArray bye = QByteArrayLiteral("{\"type\":\"bye\"}\n");
        _writer->write(bye);
        _writer->flush();
        _writer->disconnectFromServer();
        _writer = nullptr;
    }
    _buffer.clear();
    _discardUntilNewline = false;
}

void AgentInputHandler::readInput()
{
    if (!_writer) {
        return;
    }
    _buffer.append(_writer->readAll());
    processBuffer();
}

void AgentInputHandler::processBuffer()
{
    while (_writer) {
        const qint64 newline = _buffer.indexOf('\n');
        if (_discardUntilNewline) {
            if (newline < 0) {
                _buffer.clear();
                return;
            }
            _buffer.remove(0, newline + 1);
            _discardUntilNewline = false;
            continue;
        }
        if (newline < 0) {
            if (_buffer.size() > MAX_FRAME_SIZE) {
                sendError(QByteArrayLiteral("bad-request"), _writer);
                _buffer.clear();
                _discardUntilNewline = true;
            }
            return;
        }
        if (newline > MAX_FRAME_SIZE) {
            sendError(QByteArrayLiteral("bad-request"), _writer);
            _buffer.remove(0, newline + 1);
            continue;
        }

        const QByteArray frame = _buffer.left(newline);
        _buffer.remove(0, newline + 1);
        processFrame(frame);
    }
}

void AgentInputHandler::processFrame(const QByteArray &frame)
{
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(frame, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        sendError(QByteArrayLiteral("bad-request"), _writer);
        return;
    }

    const auto object = document.object();
    const auto typeValue = object.value(QStringLiteral("type"));
    if (!typeValue.isString()) {
        sendError(QByteArrayLiteral("bad-request"), _writer);
        return;
    }
    const QString type = typeValue.toString();
    if (type == QLatin1String("text")) {
        const auto textValue = object.value(QStringLiteral("text"));
        if (!textValue.isString() || !validText(textValue.toString())) {
            sendError(QByteArrayLiteral("bad-request"), _writer);
            return;
        }
        if (_controller && _controller->session() && _controller->session()->emulation()) {
            _controller->session()->emulation()->sendText(textValue.toString());
        }
        return;
    }
    if (type == QLatin1String("key")) {
        sendKey(object.value(QStringLiteral("key")).toString());
        return;
    }
    if (type == QLatin1String("snapshot")) {
        sendSnapshot(object.value(QStringLiteral("id")));
        return;
    }
}

void AgentInputHandler::sendKey(const QString &name)
{
    int qtKey = 0;
    Qt::KeyboardModifiers modifiers = Qt::NoModifier;
    QString text;
    if (name == QLatin1String("enter")) {
        qtKey = Qt::Key_Return;
        text = QStringLiteral("\r");
    } else if (name == QLatin1String("tab")) {
        qtKey = Qt::Key_Tab;
        text = QStringLiteral("\t");
    } else if (name == QLatin1String("escape")) {
        qtKey = Qt::Key_Escape;
        text = QStringLiteral("\x1b");
    } else if (name == QLatin1String("backspace")) {
        qtKey = Qt::Key_Backspace;
        text = QStringLiteral("\x7f");
    } else if (name == QLatin1String("up")) {
        qtKey = Qt::Key_Up;
    } else if (name == QLatin1String("down")) {
        qtKey = Qt::Key_Down;
    } else if (name == QLatin1String("left")) {
        qtKey = Qt::Key_Left;
    } else if (name == QLatin1String("right")) {
        qtKey = Qt::Key_Right;
    } else if (name == QLatin1String("home")) {
        qtKey = Qt::Key_Home;
    } else if (name == QLatin1String("end")) {
        qtKey = Qt::Key_End;
    } else if (name == QLatin1String("pageup")) {
        qtKey = Qt::Key_PageUp;
    } else if (name == QLatin1String("pagedown")) {
        qtKey = Qt::Key_PageDown;
    } else if (name == QLatin1String("ctrl-c")) {
        qtKey = Qt::Key_C;
        modifiers = Qt::ControlModifier;
        text = QString(QChar(0x03));
    } else if (name == QLatin1String("ctrl-d")) {
        qtKey = Qt::Key_D;
        modifiers = Qt::ControlModifier;
        text = QString(QChar(0x04));
    } else if (name == QLatin1String("ctrl-z")) {
        qtKey = Qt::Key_Z;
        modifiers = Qt::ControlModifier;
        text = QString(QChar(0x1a));
    } else {
        sendError(QByteArrayLiteral("unknown-key"), _writer);
        return;
    }

    if (_controller && _controller->session() && _controller->session()->emulation()) {
        QKeyEvent event(QEvent::KeyPress, qtKey, modifiers, text);
        _controller->session()->emulation()->sendKeyEvent(&event);
    }
}

void AgentInputHandler::sendSnapshot(const QJsonValue &id)
{
    if (!_writer) {
        return;
    }

    QJsonObject snapshot = _snapshot.snapshot();
    if (!id.isUndefined()) {
        snapshot.insert(QStringLiteral("id"), id);
    }
    _writer->write(QJsonDocument(snapshot).toJson(QJsonDocument::Compact) + '\n');
    _writer->flush();
}

void AgentInputHandler::sendError(const QByteArray &code, QLocalSocket *client)
{
    if (!client) {
        return;
    }
    const QJsonObject error{{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("code"), QString::fromLatin1(code)}};
    client->write(QJsonDocument(error).toJson(QJsonDocument::Compact) + '\n');
    client->flush();
}
