// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentframequeue.h"

#include <utility>

void AgentFrameQueue::offer(QByteArray frame)
{
    Q_ASSERT(!frame.isEmpty() && frame.endsWith('\n'));

    if (!hasActive() || _offset == 0) {
        _active = std::move(frame);
        _pending.clear();
        _offset = 0;
        return;
    }

    _pending = std::move(frame);
}

QByteArray AgentFrameQueue::activeChunk(qsizetype maximum) const
{
    if (!hasActive() || maximum <= 0) {
        return {};
    }
    return _active.mid(_offset, maximum);
}

void AgentFrameQueue::advance(qsizetype bytes)
{
    Q_ASSERT(bytes >= 0 && bytes <= activeBytesRemaining());
    if (bytes == 0) {
        return;
    }

    _offset += bytes;
    if (_offset != _active.size()) {
        return;
    }

    _active = std::move(_pending);
    _pending.clear();
    _offset = 0;
}

void AgentFrameQueue::reset()
{
    _active.clear();
    _pending.clear();
    _offset = 0;
}

bool AgentFrameQueue::hasActive() const
{
    return !_active.isEmpty();
}

bool AgentFrameQueue::hasPending() const
{
    return !_pending.isEmpty();
}

qsizetype AgentFrameQueue::pendingCount() const
{
    return hasPending() ? 1 : 0;
}

qsizetype AgentFrameQueue::activeBytesRemaining() const
{
    return _active.size() - _offset;
}
