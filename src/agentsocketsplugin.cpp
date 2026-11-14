#include "agentsocketsplugin.h"

#include "agentruntime.h"
#include "agentsessionbridge.h"
#include "session/Session.h"
#include "session/SessionController.h"
#include "terminalDisplay/TerminalDisplay.h"

#include <KAcceleratorManager>
#include <KPluginFactory>
#include <QAction>
#include <QLoggingCategory>
#include <QMenu>
#include <QMessageBox>
#include <QSignalBlocker>

Q_LOGGING_CATEGORY(agentSocketsLog, "org.kde.konsole.agentsockets")

K_PLUGIN_CLASS_WITH_JSON(AgentSocketsPlugin, "konsole_agentsockets.json")

AgentSocketsPlugin::AgentSocketsPlugin(QObject *parent, const QVariantList &args)
    : Konsole::IKonsolePlugin(parent, args)
{
    setName(QStringLiteral("AgentSockets"));
    qCDebug(agentSocketsLog) << "Agent Sockets plugin loaded";

    if (AgentRuntime::ensureRoot(&_runtimeRoot, &_runtimeError)) {
        AgentRuntime::cleanupStaleEntries(_runtimeRoot);
    } else {
        qCDebug(agentSocketsLog) << _runtimeError;
    }
}

void AgentSocketsPlugin::createWidgetsForMainWindow(Konsole::MainWindow *mainWindow)
{
    Q_UNUSED(mainWindow)
    qCDebug(agentSocketsLog) << "Agent Sockets plugin registered for a main window";
}

void AgentSocketsPlugin::activeViewChanged(Konsole::SessionController *controller, Konsole::MainWindow *mainWindow)
{
    Q_UNUSED(mainWindow)
    if (!controller || !controller->session()) {
        return;
    }

    auto *session = controller->session().data();
    if (_bridges.contains(session)) {
        _bridges.value(session)->updateController(controller);
    }
}

void AgentSocketsPlugin::sessionContextMenuAboutToShow(Konsole::SessionController *controller, QMenu *menu)
{
    if (!controller || !controller->session() || !controller->view() || !menu) {
        return;
    }

    KAcceleratorManager::setNoAccel(menu);

    auto *session = controller->session().data();
    auto view = controller->view();
    auto *action = view->findChild<QAction *>(QStringLiteral("agent-sockets"), Qt::FindDirectChildrenOnly);
    if (!action) {
        const bool firstAction = !_actions.contains(session);
        action = new QAction(QStringLiteral("Сокеты агента"), view);
        action->setObjectName(QStringLiteral("agent-sockets"));
        action->setCheckable(true);
        _actions[session].append(action);
        if (firstAction) {
            connect(session, &QObject::destroyed, this, [this, session]() {
                removeBridge(session);
            });
        }
        connect(action, &QAction::toggled, this, [this, controller](bool checked) {
            setBridgeEnabled(controller, checked);
        });
        connect(action, &QObject::destroyed, this, [this, session, action]() {
            if (_actions.contains(session)) {
                _actions[session].removeAll(action);
            }
        });
    }
    updateActions(session);
    if (!menu->actions().contains(action)) {
        menu->addAction(action);
    }
}

void AgentSocketsPlugin::setBridgeEnabled(Konsole::SessionController *controller, bool enabled)
{
    if (!controller || !controller->session()) {
        return;
    }

    auto *session = controller->session().data();
    if (enabled && !_bridges.contains(session)) {
        if (_runtimeRoot.isEmpty() && !AgentRuntime::ensureRoot(&_runtimeRoot, &_runtimeError)) {
            QMessageBox::warning(controller->view(), QStringLiteral("Сокеты агента"), _runtimeError);
            updateActions(session);
            return;
        }

        auto *bridge = new AgentSessionBridge(controller, _runtimeRoot, this);
        QString error;
        if (!bridge->start(&error)) {
            bridge->deleteLater();
            QMessageBox::warning(controller->view(), QStringLiteral("Сокеты агента"), error);
            updateActions(session);
            return;
        }
        _bridges.insert(session, bridge);
    } else if (enabled) {
        _bridges.value(session)->updateController(controller);
    } else if (auto *bridge = _bridges.take(session)) {
        bridge->stop();
        bridge->deleteLater();
    }
    updateActions(session);
}

void AgentSocketsPlugin::removeBridge(Konsole::Session *session)
{
    if (auto *bridge = _bridges.take(session)) {
        bridge->stop();
        bridge->deleteLater();
    }
    _actions.remove(session);
}

void AgentSocketsPlugin::updateActions(Konsole::Session *session)
{
    auto *bridge = _bridges.value(session);
    const auto actions = _actions.value(session);
    for (const auto &action : actions) {
        if (!action) {
            continue;
        }
        const QSignalBlocker blocker(action);
        const bool started = bridge && bridge->isStarted();
        action->setChecked(started);
        action->setText(started ? QStringLiteral("Сокеты агента\n%1").arg(bridge->directoryPath()) : QStringLiteral("Сокеты агента"));
        action->setToolTip(started ? bridge->directoryPath() : QString());
    }
}

#include "agentsocketsplugin.moc"
