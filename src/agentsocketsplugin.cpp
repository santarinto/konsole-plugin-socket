#include "agentsocketsplugin.h"

#include "agentruntime.h"
#include "session/SessionController.h"
#include "terminalDisplay/TerminalDisplay.h"

#include <KPluginFactory>
#include <QAction>
#include <QLoggingCategory>
#include <QMenu>

Q_LOGGING_CATEGORY(agentSocketsLog, "org.kde.konsole.agentsockets")

K_PLUGIN_CLASS_WITH_JSON(AgentSocketsPlugin, "konsole_agentsockets.json")

AgentSocketsPlugin::AgentSocketsPlugin(QObject *parent, const QVariantList &args)
    : Konsole::IKonsolePlugin(parent, args)
{
    setName(QStringLiteral("AgentSockets"));
    qCDebug(agentSocketsLog) << "Agent Sockets plugin loaded";

    QString runtimeRoot;
    QString error;
    if (AgentRuntime::ensureRoot(&runtimeRoot, &error)) {
        AgentRuntime::cleanupStaleEntries(runtimeRoot);
    } else {
        qCDebug(agentSocketsLog) << error;
    }
}

void AgentSocketsPlugin::createWidgetsForMainWindow(Konsole::MainWindow *mainWindow)
{
    Q_UNUSED(mainWindow)
    qCDebug(agentSocketsLog) << "Agent Sockets plugin registered for a main window";
}

void AgentSocketsPlugin::activeViewChanged(Konsole::SessionController *controller, Konsole::MainWindow *mainWindow)
{
    Q_UNUSED(controller)
    Q_UNUSED(mainWindow)
}

void AgentSocketsPlugin::sessionContextMenuAboutToShow(Konsole::SessionController *controller, QMenu *menu)
{
    if (!controller || !controller->view() || !menu) {
        return;
    }

    auto view = controller->view();
    auto *action = view->findChild<QAction *>(QStringLiteral("agent-sockets"), Qt::FindDirectChildrenOnly);
    if (!action) {
        action = new QAction(QStringLiteral("Сокеты агента"), view);
        action->setObjectName(QStringLiteral("agent-sockets"));
        action->setCheckable(true);
    }
    if (!menu->actions().contains(action)) {
        menu->addAction(action);
    }
}

#include "agentsocketsplugin.moc"
