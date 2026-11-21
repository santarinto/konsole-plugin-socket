#pragma once

#include "agentframequeue.h"

#include <QObject>
#include <QPointer>

class QLocalSocket;

class AgentSocketWriter final : public QObject
{
    Q_OBJECT

public:
    static constexpr qint64 MaxWriteChunk = 64 * 1024;

    explicit AgentSocketWriter(QLocalSocket *socket, QObject *parent = nullptr);

    void offer(const QByteArray &frame);
    void finish(const QByteArray &bye);
    void abort();

    bool acceptsUpdates() const;
    bool hasActive() const;
    bool hasPending() const;
    qsizetype pendingCount() const;
    qint64 bytesToWrite() const;

Q_SIGNALS:
    void closed(AgentSocketWriter *writer);

private:
    void writeNext();
    void onDisconnected();

    QPointer<QLocalSocket> _socket;
    AgentFrameQueue _queue;
    bool _acceptUpdates = true;
    bool _closing = false;
};
