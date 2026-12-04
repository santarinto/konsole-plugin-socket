// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "agentframequeue.h"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QQueue>

class QLocalSocket;

class AgentSocketWriter final : public QObject
{
    Q_OBJECT

public:
    static constexpr qint64 MaxWriteChunk = 64 * 1024;
    static constexpr qsizetype MaxReliableFrames = 4096;

    explicit AgentSocketWriter(QLocalSocket *socket, QObject *parent = nullptr);

    void offer(const QByteArray &frame);
    // Edge-события (command) не должны теряться из-за coalescing обновлений.
    void offerReliable(const QByteArray &frame);
    void finish(const QByteArray &bye);
    void abort();

    bool acceptsUpdates() const;
    bool hasActive() const;
    bool hasPending() const;
    qsizetype pendingCount() const;
    qsizetype reliableCount() const;
    qint64 bytesToWrite() const;

Q_SIGNALS:
    void closed(AgentSocketWriter *writer);

private:
    void writeNext();
    void onDisconnected();

    QPointer<QLocalSocket> _socket;
    AgentFrameQueue _queue;
    QQueue<QByteArray> _reliable;
    QByteArray _reliableActive;
    qsizetype _reliableOffset = 0;
    bool _acceptUpdates = true;
    bool _closing = false;};
