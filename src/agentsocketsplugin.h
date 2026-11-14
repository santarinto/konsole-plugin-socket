#pragma once

#include <pluginsystem/IKonsolePlugin.h>

#include <QHash>
#include <QPointer>

class QAction;
class QMenu;
class AgentSessionBridge;

namespace Konsole
{
class Session;
class SessionController;
}

class AgentSocketsPlugin final : public Konsole::IKonsolePlugin
{
    Q_OBJECT

public:
    AgentSocketsPlugin(QObject *parent, const QVariantList &args);

    void createWidgetsForMainWindow(Konsole::MainWindow *mainWindow) override;
    void activeViewChanged(Konsole::SessionController *controller, Konsole::MainWindow *mainWindow) override;

public Q_SLOTS:
    void sessionContextMenuAboutToShow(Konsole::SessionController *controller, QMenu *menu) override;

private:
    void setBridgeEnabled(Konsole::SessionController *controller, bool enabled);
    void removeBridge(Konsole::Session *session);
    void updateActions(Konsole::Session *session);

    QString _runtimeRoot;
    QString _runtimeError;
    QHash<Konsole::Session *, AgentSessionBridge *> _bridges;
    QHash<Konsole::Session *, QList<QPointer<QAction>>> _actions;
};
