// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentinputhandler.h"

#include "agentsnapshot.h"

#include "Emulation.h"
#include "session/Session.h"
#include "session/SessionController.h"

#include <QJsonObject>
#include <QKeyEvent>
#include <QLocalSocket>

#include <utility>

AgentInputHandler::AgentInputHandler(AgentSnapshot &snapshot, QObject *parent)
    : QObject(parent)
    , _snapshot(snapshot)
{
}

void AgentInputHandler::setController(Konsole::SessionController *controller)
{
    _controller = controller;
}

void AgentInputHandler::setStateProviders(std::function<quint64()> sequence, std::function<quint64()> epoch)
{
    _sequence = std::move(sequence);
    _epoch = std::move(epoch);
}

void AgentInputHandler::setLinesHandler(std::function<QJsonObject(bool)> handler)
{
    _linesHandler = std::move(handler);
}

void AgentInputHandler::setHistoryHandler(std::function<QJsonObject(int)> handler)
{
    _historyHandler = std::move(handler);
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
    _decoder.reset();
    connect(client, &QLocalSocket::readyRead, this, &AgentInputHandler::readInput);
    connect(client, &QLocalSocket::disconnected, this, [this, client]() {
        if (_writer == client) {
            _writer = nullptr;
            _decoder.reset();
        }
        client->deleteLater();
    });
}

void AgentInputHandler::stop()
{
    if (_writer) {
        _writer->write(AgentProtocol::byeFrame());
        _writer->flush();
        _writer->disconnectFromServer();
        _writer = nullptr;
    }
    _decoder.reset();
}

void AgentInputHandler::readInput()
{
    if (!_writer) {
        return;
    }
    _decoder.append(_writer->readAll());
    const auto events = _decoder.takeEvents();
    for (const auto &event : events) {
        if (!_writer) {
            return;
        }
        if (event.kind == AgentProtocol::FrameKind::BadRequest) {
            sendError(QByteArrayLiteral("bad-request"), _writer);
        } else {
            processFrame(event.bytes);
        }
    }
}

void AgentInputHandler::processFrame(const QByteArray &frame)
{
    const auto result = AgentProtocol::parseInput(frame);
    if (result.error == AgentProtocol::InputError::BadRequest) {
        sendError(QByteArrayLiteral("bad-request"), _writer);
        return;
    }
    if (result.error == AgentProtocol::InputError::UnknownKey) {
        sendError(QByteArrayLiteral("unknown-key"), _writer);
        return;
    }
    if (result.error == AgentProtocol::InputError::Ignored) {
        return;
    }

    switch (result.message.type) {
    case AgentProtocol::InputType::Text: {
        auto *emulation = _controller && _controller->session() ? _controller->session()->emulation() : nullptr;
        if (!emulation) {
            // Same contract as a key frame: never drop a frame with id silently.
            sendError(QByteArrayLiteral("not-ready"), _writer);
            return;
        }
        const auto prepared = AgentProtocol::prepareText(result.message.value,
                                                         emulation->programBracketedPasteMode(),
                                                         result.message.submit);
        if (prepared.delivery == AgentProtocol::TextDelivery::Rejected) {
            sendError(QByteArrayLiteral("paste-unavailable"), _writer);
            return;
        }
        emulation->sendText(prepared.value);
        sendOk(result.message.id);
        return;
    }
    case AgentProtocol::InputType::Key:
        switch (sendKey(result.message.value)) {
        case KeyDelivery::Delivered:
            sendOk(result.message.id);
            break;
        case KeyDelivery::Unknown:
            sendError(QByteArrayLiteral("unknown-key"), _writer);
            break;
        case KeyDelivery::Unavailable:
            // The frame was valid, but the last view is gone and nothing was
            // typed. ok would tell the client the key reached the terminal.
            sendError(QByteArrayLiteral("not-ready"), _writer);
            break;
        }
        return;
    case AgentProtocol::InputType::Snapshot:
        sendSnapshot(result.message.id, result.message.history);
        return;
    case AgentProtocol::InputType::Lines:
        if (_linesHandler && _writer) {
            _writer->write(AgentProtocol::encodeFrame(_linesHandler(result.message.enabled)));
            _writer->flush();
        }
        return;
    }
}

AgentInputHandler::KeyDelivery AgentInputHandler::sendKey(const QString &name)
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
        return KeyDelivery::Unknown;
    }

    auto *emulation = _controller && _controller->session() ? _controller->session()->emulation() : nullptr;
    if (!emulation) {
        return KeyDelivery::Unavailable;
    }
    QKeyEvent event(QEvent::KeyPress, qtKey, modifiers, text);
    emulation->sendKeyEvent(&event);
    return KeyDelivery::Delivered;
}

void AgentInputHandler::sendSnapshot(const QJsonValue &id, int history)
{
    if (!_writer) {
        return;
    }

    QJsonObject snapshot = _snapshot.snapshot();
    if (_sequence && _epoch) {
        snapshot.insert(QStringLiteral("seq"), QJsonValue::fromVariant(_sequence()));
        snapshot.insert(QStringLiteral("epoch"), QJsonValue::fromVariant(_epoch()));
    }
    auto *session = _controller ? _controller->session().data() : nullptr;
    const auto *emulation = session ? session->emulation() : nullptr;
    snapshot.insert(QStringLiteral("bracketedPaste"), emulation && emulation->programBracketedPasteMode());
    snapshot.insert(QStringLiteral("buffer"),
                    session && !session->isPrimaryScreen() ? QStringLiteral("alternate") : QStringLiteral("primary"));
    if (history > 0 && _historyHandler) {
        snapshot.insert(QStringLiteral("history"), _historyHandler(history));
    }
    if (!id.isUndefined()) {
        snapshot.insert(QStringLiteral("id"), id);
    }
    _writer->write(AgentProtocol::encodeFrame(snapshot));
    _writer->flush();
}

void AgentInputHandler::sendOk(const QJsonValue &id)
{
    if (_writer && !id.isUndefined()) {
        _writer->write(AgentProtocol::okFrame(id));
        _writer->flush();
    }
}

void AgentInputHandler::sendError(const QByteArray &code, QLocalSocket *client)
{
    if (!client) {
        return;
    }
    client->write(AgentProtocol::errorFrame(code));
    client->flush();
}
