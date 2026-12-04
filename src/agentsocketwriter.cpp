#include "agentsocketwriter.h"

#include <QLocalSocket>

AgentSocketWriter::AgentSocketWriter(QLocalSocket *socket, QObject *parent)
    : QObject(parent)
    , _socket(socket)
{
    _socket->setParent(this);
    connect(_socket, &QLocalSocket::bytesWritten, this, [this](qint64) {
        writeNext();
    });
    connect(_socket, &QLocalSocket::disconnected, this, &AgentSocketWriter::onDisconnected);
}

void AgentSocketWriter::offer(const QByteArray &frame)
{
    if (!_acceptUpdates || !_socket) {
        return;
    }
    _queue.offer(frame);
    writeNext();
}

void AgentSocketWriter::offerReliable(const QByteArray &frame)
{
    if (!_acceptUpdates || !_socket) {
        return;
    }
    if (_reliable.size() >= MaxReliableFrames) {
        _reliable.dequeue();
    }
    _reliable.enqueue(frame);
    writeNext();
}

void AgentSocketWriter::finish(const QByteArray &bye)
{
    if (!_acceptUpdates || !_socket) {
        return;
    }
    _acceptUpdates = false;
    _closing = true;
    _queue.offer(bye);
    writeNext();
}

void AgentSocketWriter::abort()
{
    _acceptUpdates = false;
    _queue.reset();
    _reliable.clear();
    _reliableActive.clear();
    _reliableOffset = 0;
    if (_socket) {
        _socket->abort();
    } else {
        deleteLater();
    }
}

bool AgentSocketWriter::acceptsUpdates() const
{
    return _acceptUpdates;
}

bool AgentSocketWriter::hasActive() const
{
    return _queue.hasActive();
}

bool AgentSocketWriter::hasPending() const
{
    return _queue.hasPending();
}

qsizetype AgentSocketWriter::pendingCount() const
{
    return _queue.pendingCount();
}

qsizetype AgentSocketWriter::reliableCount() const
{
    return _reliable.size() + (_reliableActive.isEmpty() ? 0 : 1);
}

qint64 AgentSocketWriter::bytesToWrite() const
{
    return _socket ? _socket->bytesToWrite() : 0;
}

void AgentSocketWriter::writeNext()
{
    if (!_socket) {
        return;
    }

    bool wrote = false;
    while (_socket->isWritable() && _socket->bytesToWrite() == 0) {
        QByteArray chunk;
        if (_queue.hasActive()) {
            chunk = _queue.activeChunk(MaxWriteChunk);
            if (chunk.isEmpty()) {
                break;
            }
            const qint64 written = _socket->write(chunk);
            if (written < 0) {
                _queue.reset();
                _socket->disconnectFromServer();
                return;
            }
            if (written == 0) {
                break;
            }
            _queue.advance(written);
            wrote = true;
            continue;
        }
        if (_reliableActive.isEmpty() && !_reliable.isEmpty()) {
            _reliableActive = _reliable.dequeue();
            _reliableOffset = 0;
        }
        if (_reliableActive.isEmpty()) {
            break;
        }
        chunk = _reliableActive.mid(_reliableOffset, MaxWriteChunk);
        const qint64 written = _socket->write(chunk);
        if (written < 0) {
            _reliable.clear();
            _reliableActive.clear();
            _reliableOffset = 0;
            _socket->disconnectFromServer();
            return;
        }
        if (written == 0) {
            break;
        }
        _reliableOffset += written;
        if (_reliableOffset >= _reliableActive.size()) {
            _reliableActive.clear();
            _reliableOffset = 0;
        }
        wrote = true;
    }
    if (wrote) {
        _socket->flush();
    }

    if (_closing && !_queue.hasActive() && _reliable.isEmpty() && _reliableActive.isEmpty() && _socket->bytesToWrite() == 0) {
        _socket->disconnectFromServer();
    }
}

void AgentSocketWriter::onDisconnected()
{
    _acceptUpdates = false;
    _queue.reset();
    _reliable.clear();
    _reliableActive.clear();
    _reliableOffset = 0;
    Q_EMIT closed(this);
    if (_socket) {
        _socket->deleteLater();
    }
    deleteLater();
}
