// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentupdatecoalescer.h"

void AgentUpdateCoalescer::prime(const AgentProtocol::UpdateState &state)
{
    _pending.reset();
    _deadline.reset();
    _lastSent = state;
    _lastEmittedAt.reset();
}

AgentUpdateCoalescer::Result AgentUpdateCoalescer::schedule(const AgentProtocol::UpdateState &state, qint64 now)
{
    if (_lastSent && *_lastSent == state) {
        _pending.reset();
        _deadline.reset();
        return {};
    }

    _pending = state;
    if (!_lastEmittedAt) {
        return emitPending(now);
    }

    _deadline = *_lastEmittedAt + IntervalMs;
    if (now >= *_deadline) {
        return emitPending(now);
    }
    return {.update = std::nullopt, .deadline = _deadline};
}

AgentUpdateCoalescer::Result AgentUpdateCoalescer::fire(qint64 now)
{
    if (!_pending) {
        return {};
    }
    if (_lastEmittedAt && now < *_lastEmittedAt + IntervalMs) {
        return {.update = std::nullopt, .deadline = *_lastEmittedAt + IntervalMs};
    }

    return emitPending(now);
}

std::optional<qint64> AgentUpdateCoalescer::deadline() const
{
    return _deadline;
}

quint64 AgentUpdateCoalescer::sequence() const
{
    return _nextSeq - 1;
}

quint64 AgentUpdateCoalescer::reserveSequence()
{
    return _nextSeq++;
}

AgentUpdateCoalescer::Result AgentUpdateCoalescer::emitPending(qint64 now)
{
    if (!_pending) {
        return {};
    }
    if (_lastSent && *_lastSent == *_pending) {
        _pending.reset();
        _deadline.reset();
        return {};
    }

    AgentProtocol::UpdateData update{.seq = _nextSeq++, .state = *_pending};
    _lastSent = *_pending;
    _lastEmittedAt = now;
    _pending.reset();
    _deadline.reset();
    return {.update = update, .deadline = std::nullopt};
}
