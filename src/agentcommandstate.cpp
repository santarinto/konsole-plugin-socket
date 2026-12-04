// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentcommandstate.h"

AgentCommandState::Event AgentCommandState::start(const QString &source)
{
    if (_active) {
        return {};
    }
    _active = true;
    _commandId = _nextCommandId++;
    _source = source;
    return {source, QStringLiteral("started"), _commandId, QStringLiteral("unknown"), std::nullopt};
}

AgentCommandState::Event AgentCommandState::finish(const QString &source, const QString &status, std::optional<int> exitCode)
{
    if (!_active || _source != source) {
        return {};
    }
    Event event{source, QStringLiteral("finished"), _commandId, status, exitCode};
    _active = false;
    _commandId = 0;
    _source.clear();
    return event;
}

AgentCommandState::Event AgentCommandState::preexec()
{
    return start(QStringLiteral("osc777"));
}

AgentCommandState::Event AgentCommandState::precmd()
{
    // OSC 777 не передаёт код завершения: статус unknown, а не success.
    return finish(QStringLiteral("osc777"), QStringLiteral("unknown"), std::nullopt);
}

AgentCommandState::Event AgentCommandState::replMode(int mode, bool errorFlag)
{
    const bool leavingOutput = _mode == Output && mode != Output;
    const bool enteringOutput = mode == Output && _mode != Output;
    Event event;
    if (leavingOutput) {
        // Точный код через OSC 133 недоступен: есть только error-флаг строк.
        event = finish(QStringLiteral("osc133"), errorFlag ? QStringLiteral("error") : QStringLiteral("unknown"), std::nullopt);
    } else if (enteringOutput) {
        event = start(QStringLiteral("osc133"));
    }
    _mode = mode;
    return event;
}

AgentCommandState::Event AgentCommandState::silence()
{
    return {QStringLiteral("silence"), QStringLiteral("silence"), currentCommandId(), QStringLiteral("unknown"), std::nullopt};
}
