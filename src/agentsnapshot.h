#pragma once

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
public:
    explicit AgentSnapshot(QObject *parent = nullptr);

    void setSession(Konsole::Session *session);
    QJsonObject snapshot();

private:
    void refreshViews();

    QPointer<Konsole::Session> _session;
    QPointer<Konsole::TerminalDisplay> _lastFocusedView;
    QList<QPointer<Konsole::TerminalDisplay>> _watchedViews;
};
