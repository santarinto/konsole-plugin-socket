// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QString>

#include <cstdint>
#include <optional>

// Чистая машина состояний жизненного цикла команды оболочки: превращает
// подсказки shell integration в события started/finished/silence без доступа
// к Konsole. Один активный commandId на команду; второй источник не создаёт
// дубликат, если команда уже начата другим.
class AgentCommandState
{
public:
    enum Mode {
        None = 0,
        Prompt = 1,
        Input = 2,
        Output = 3,
    };

    struct Event {
        QString source;
        QString event;
        quint64 commandId = 0;
        QString status;
        std::optional<int> exitCode;

        bool valid() const
        {
            return !event.isEmpty();
        }
    };

    // OSC 777 preexec/precmd.
    Event preexec();
    Event precmd();

    // OSC 133: переход режима REPL и признак error на строках вывода.
    Event replMode(int mode, bool errorFlag);

    // Тишина после вывода: не завершает команду.
    Event silence();

    bool active() const
    {
        return _active;
    }
    quint64 currentCommandId() const
    {
        return _active ? _commandId : 0;
    }
    int mode() const
    {
        return _mode;
    }
    void reset()
    {
        _mode = None;
        _active = false;
        _commandId = 0;
        _source.clear();
    }

private:
    Event start(const QString &source);
    Event finish(const QString &source, const QString &status, std::optional<int> exitCode);

    quint64 _nextCommandId = 1;
    quint64 _commandId = 0;
    int _mode = None;
    bool _active = false;
    QString _source;
};
