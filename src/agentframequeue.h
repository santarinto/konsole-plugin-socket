// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QByteArray>

class AgentFrameQueue
{
public:
    void offer(QByteArray frame);
    QByteArray activeChunk(qsizetype maximum) const;
    void advance(qsizetype bytes);
    void reset();

    bool hasActive() const;
    bool hasPending() const;
    qsizetype pendingCount() const;
    qsizetype activeBytesRemaining() const;

private:
    QByteArray _active;
    QByteArray _pending;
    qsizetype _offset = 0;
};
