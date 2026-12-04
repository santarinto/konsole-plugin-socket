// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "agentprotocol.h"

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>

namespace Konsole
{
class Session;
class TerminalDisplay;
}

class AgentSnapshot final : public QObject
{
    Q_OBJECT

public:
    explicit AgentSnapshot(QObject *parent = nullptr);

    void setSession(Konsole::Session *session);
    QJsonObject snapshot();
    AgentProtocol::SnapshotData snapshotData();
    Konsole::TerminalDisplay *sourceView() const;
    void refreshViews();

Q_SIGNALS:
    void sourceChanged();

private:

    QPointer<Konsole::Session> _session;
    QPointer<Konsole::TerminalDisplay> _lastFocusedView;
    QList<QPointer<Konsole::TerminalDisplay>> _watchedViews;
};
