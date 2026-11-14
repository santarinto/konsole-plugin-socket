#pragma once

#include <pluginsystem/IKonsolePlugin.h>

class QMenu;

namespace Konsole
{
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
};
