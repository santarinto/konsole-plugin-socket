#include "agentsocketsplugin.h"

#include <KPluginFactory>
#include <QLoggingCategory>

Q_LOGGING_CATEGORY(agentSocketsLog, "org.kde.konsole.agentsockets")

K_PLUGIN_CLASS_WITH_JSON(AgentSocketsPlugin, "konsole_agentsockets.json")

AgentSocketsPlugin::AgentSocketsPlugin(QObject *parent, const QVariantList &args)
    : Konsole::IKonsolePlugin(parent, args)
{
    setName(QStringLiteral("AgentSockets"));
    qCDebug(agentSocketsLog) << "Agent Sockets plugin loaded";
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

#include "agentsocketsplugin.moc"
