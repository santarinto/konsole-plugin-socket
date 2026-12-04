// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentlinetracker.h"

#include <QtGlobal>

void AgentLineTracker::reset(quint64 head, quint64 dropped, quint64 epoch)
{
    _next = head;
    _dropped = dropped;
    _epoch = epoch;
    _armed = true;
    _pendingGap.clear();
}

void AgentLineTracker::setDropped(quint64 dropped)
{
    _dropped = dropped;
}

void AgentLineTracker::invalidate(const QString &reason)
{
    if (_pendingGap.isEmpty()) {
        _pendingGap = reason;
    }
}

AgentLineTracker::Batch AgentLineTracker::advance(quint64 head, quint64 maxBatch)
{
    Batch batch;
    if (!_armed) {
        _armed = true;
        _next = head;
        batch.epoch = _epoch;
        return batch;
    }

    QString reason = _pendingGap;
    if (reason.isEmpty() && head < _next) {
        reason = QStringLiteral("non-append");
    }
    if (reason.isEmpty() && _next < _dropped) {
        reason = QStringLiteral("history-drop");
    }
    if (!reason.isEmpty()) {
        _pendingGap.clear();
        ++_epoch;
        _next = head;
        batch.gap = true;
        batch.gapReason = reason;
        batch.epoch = _epoch;
        return batch;
    }

    batch.epoch = _epoch;
    if (head > _next) {
        batch.first = _next;
        batch.count = qMin(head - _next, maxBatch);
        _next += batch.count;
    }
    return batch;
}
