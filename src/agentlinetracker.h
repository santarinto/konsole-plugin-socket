// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QString>

#include <cstdint>

// Позиция потока lines в абсолютных индексах строк: absolute = dropped + index,
// где dropped накапливается из Emulation::updateDroppedLines. Чистая логика
// без Konsole: решает, какие завершённые строки опубликовать и когда потеря
// строк требует явного gap.
class AgentLineTracker
{
public:
    struct Batch {
        bool gap = false;
        QString gapReason;
        quint64 epoch = 1;
        quint64 first = 0;
        quint64 count = 0;
    };

    // Новый читатель начинает с текущей головы и не получает старую history.
    void reset(quint64 head, quint64 dropped, quint64 epoch = 1);
    void setDropped(quint64 dropped);
    // Потеря или переупорядочивание: следующий advance ответит gap.
    void invalidate(const QString &reason);

    Batch advance(quint64 head, quint64 maxBatch);

    quint64 next() const
    {
        return _next;
    }
    quint64 epoch() const
    {
        return _epoch;
    }
    bool armed() const
    {
        return _armed;
    }

private:
    quint64 _next = 0;
    quint64 _dropped = 0;
    quint64 _epoch = 1;
    bool _armed = false;
    QString _pendingGap;
};
