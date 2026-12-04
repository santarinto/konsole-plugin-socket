// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "agentprotocol.h"

#include <optional>

class AgentUpdateCoalescer
{
public:
    static constexpr qint64 IntervalMs = 50;

    struct Result {
        std::optional<AgentProtocol::UpdateData> update;
        std::optional<qint64> deadline;
    };

    void prime(const AgentProtocol::UpdateState &state);
    Result schedule(const AgentProtocol::UpdateState &state, qint64 now);
    Result fire(qint64 now);
    std::optional<qint64> deadline() const;
    quint64 sequence() const;
    // Зарезервировать seq для внеочередного кадра (resync после gap):
    // монотонность сохраняется, следующий обычный update получит seq больше.
    quint64 reserveSequence();

private:
    Result emitPending(qint64 now);

    std::optional<AgentProtocol::UpdateState> _pending;
    std::optional<AgentProtocol::UpdateState> _lastSent;
    std::optional<qint64> _lastEmittedAt;
    std::optional<qint64> _deadline;
    quint64 _nextSeq = 1;
};
