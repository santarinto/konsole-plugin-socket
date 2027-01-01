// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentsocketsplugin.h"

#include "agentdetect.h"
#include "agentprotocol.h"
#include "agentruntime.h"
#include "agentsessionbridge.h"
#include "MainWindow.h"
#include "ViewManager.h"
#include "session/Session.h"
#include "session/SessionController.h"
#include "session/SessionManager.h"
#include "terminalDisplay/TerminalDisplay.h"
#include "widgets/ViewContainer.h"
#include "widgets/ViewSplitter.h"

#include <KActionCollection>
#include <KConfig>
#include <KConfigGroup>
#include <KPluginFactory>
#include <QAction>
#include <QClipboard>
#include <QDBusConnection>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QInputDialog>
#include <QKeySequence>
#include <QLineEdit>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTimer>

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
    if (!QDBusConnection::sessionBus().registerObject(QStringLiteral("/AgentSockets"),
                                                      this,
                                                      QDBusConnection::ExportAllSlots)) {
        qCWarning(agentSocketsLog) << "Failed to register the Agent Sockets D-Bus object";
    }

    installAgentIconThemePath();
    _agentIconTimer = new QTimer(this);
    _agentIconTimer->setInterval(500);
    connect(_agentIconTimer, &QTimer::timeout, this, &AgentSocketsPlugin::refreshAgentIcons);
    _agentIconTimer->start();
    QTimer::singleShot(0, this, &AgentSocketsPlugin::refreshAgentIcons);
}

AgentSocketsPlugin::~AgentSocketsPlugin()
{
    if (_agentIconTimer) {
        _agentIconTimer->stop();
    }
    _settingAgentIcon = true;
    for (auto it = _agentIconStates.begin(); it != _agentIconStates.end(); ++it) {
        if (it.key() && it.key()->iconName() == it.value().iconName) {
            it.key()->setIconName(it.value().previousIconName);
        }
    }
    _agentIconStates.clear();
    if (!_agentIconThemePath.isEmpty()) {
        auto paths = QIcon::themeSearchPaths();
        if (paths.removeAll(_agentIconThemePath) > 0) {
            QIcon::setThemeSearchPaths(paths);
        }
    }
    QDBusConnection::sessionBus().unregisterObject(QStringLiteral("/AgentSockets"));
}

void AgentSocketsPlugin::createWidgetsForMainWindow(Konsole::MainWindow *mainWindow)
{
    qCDebug(agentSocketsLog) << "Agent Sockets plugin registered for a main window";
    if (mainWindow) {
        registerViewManager(mainWindow->viewManager());
    }
}

void AgentSocketsPlugin::activeViewChanged(Konsole::SessionController *controller, Konsole::MainWindow *mainWindow)
{
    if (mainWindow) {
        registerViewManager(mainWindow->viewManager());
        scheduleViewManagerUpdate(mainWindow->viewManager());
        updateWindowToggleAction(mainWindow);
    }
    if (!controller || !controller->session()) {
        return;
    }

    auto *session = controller->session().data();
    if (_bridges.contains(session)) {
        _bridges.value(session)->updateController(controller);
    }
}

QList<QAction *> AgentSocketsPlugin::menuBarActions(Konsole::MainWindow *mainWindow) const
{
    auto *action = const_cast<AgentSocketsPlugin *>(this)->ensureWindowToggleAction(mainWindow);
    return action ? QList<QAction *>{action} : QList<QAction *>{};
}

QAction *AgentSocketsPlugin::ensureWindowToggleAction(Konsole::MainWindow *mainWindow)
{
    if (!mainWindow) {
        return nullptr;
    }
    if (auto *existing = _windowToggleActions.value(mainWindow).data()) {
        return existing;
    }

    auto *collection = mainWindow->actionCollection();
    if (auto *existing = collection->action(QStringLiteral("agent-sockets-toggle"))) {
        _windowToggleActions.insert(mainWindow, existing);
        updateWindowToggleAction(mainWindow);
        return existing;
    }

    auto *action = new QAction(QStringLiteral("Agent sockets"), mainWindow);
    action->setObjectName(QStringLiteral("agent-sockets-toggle"));
    action->setCheckable(true);
    collection->addAction(action->objectName(), action);
    // No default shortcut: the user may assign one in Configure Shortcuts.
    collection->setDefaultShortcut(action, QKeySequence());
    collection->setShortcutsConfigurable(action, true);
    _windowToggleActions.insert(mainWindow, action);

    const QPointer<Konsole::MainWindow> guardedWindow(mainWindow);
    connect(action, &QAction::toggled, this, [this, guardedWindow](bool checked) {
        if (!guardedWindow) {
            return;
        }
        auto *window = guardedWindow.data();
        QPointer<Konsole::SessionController> controller(activeController(window));
        if (!controller) {
            updateWindowToggleAction(window);
            return;
        }
        const QString error = setBridgeEnabled(controller.data(), checked);
        if (!error.isEmpty()) {
            QWidget *parent = controller ? controller->view() : nullptr;
            QMessageBox::warning(parent, QStringLiteral("Agent sockets"), error);
        }
        if (guardedWindow) {
            updateWindowToggleAction(window);
        }
    });
    connect(mainWindow, &QObject::destroyed, this, [this, mainWindow]() {
        _windowToggleActions.remove(mainWindow);
    });

    updateWindowToggleAction(mainWindow);
    return action;
}

void AgentSocketsPlugin::registerViewManager(Konsole::ViewManager *manager)
{
    if (!manager || _externalActions.contains(manager)) {
        return;
    }

    _externalActions.insert(manager, {});
    const QPointer<Konsole::ViewManager> guardedManager(manager);
    connect(manager, &Konsole::ViewManager::contextMenuAdditionalActionsChanged, this,
            [this, guardedManager](const QList<QAction *> &extension) {
                if (!guardedManager) {
                    return;
                }
                auto *manager = guardedManager.data();
                _externalActions[manager] = extension;
                updateViewManager(manager);
            },
            Qt::QueuedConnection);
    connect(manager, &Konsole::ViewManager::viewPropertiesChanged, this, [this, guardedManager]() {
        if (guardedManager) {
            scheduleViewManagerUpdate(guardedManager);
        }
    });
    connect(manager, &QObject::destroyed, this, [this, manager]() {
        _externalActions.remove(manager);
    });
    scheduleViewManagerUpdate(manager);
}

void AgentSocketsPlugin::scheduleViewManagerUpdate(Konsole::ViewManager *manager)
{
    const QPointer<Konsole::ViewManager> guardedManager(manager);
    QTimer::singleShot(0, this, [this, guardedManager]() {
        if (guardedManager) {
            updateViewManager(guardedManager);
        }
    });
}

void AgentSocketsPlugin::updateViewManager(Konsole::ViewManager *manager)
{
    if (!manager) {
        return;
    }

    if (auto *container = manager->activeContainer()) {
        watchSplitter(container->activeViewSplitter(), manager);
    }
    QList<Konsole::SessionController *> controllers;
    if (auto *activeController = manager->activeViewController()) {
        controllers.append(activeController);
    }
    const auto sessions = manager->sessions();
    for (auto *session : sessions) {
        if (!session) {
            continue;
        }
        const auto views = session->views();
        for (auto *view : views) {
            if (!view) {
                continue;
            }
            auto *controller = view->sessionController();
            if (controller && controller->parent() == manager && !controllers.contains(controller)) {
                controllers.append(controller);
            }
        }
    }

    for (auto *controller : controllers) {
        ensureControllerAction(controller);
        ensureCopyAction(controller);
        ensureRenameAction(controller);
        auto *action = controller->findChild<QAction *>(QStringLiteral("agent-sockets"), Qt::FindDirectChildrenOnly);
        auto *copyAction = controller->findChild<QAction *>(QStringLiteral("agent-sockets-copy"), Qt::FindDirectChildrenOnly);
        auto *renameAction = controller->findChild<QAction *>(QStringLiteral("agent-sockets-rename"), Qt::FindDirectChildrenOnly);
        if (!action) {
            continue;
        }
        auto actions = _externalActions.value(manager);
        actions.removeAll(action);
        actions.append(action);
        for (auto *extra : {copyAction, renameAction}) {
            if (extra) {
                actions.removeAll(extra);
                actions.append(extra);
            }
        }
        controller->setContextMenuAdditionalActions(actions);
    }
    if (auto *mainWindow = qobject_cast<Konsole::MainWindow *>(manager->parent())) {
        updateWindowToggleAction(mainWindow);
    }
}

void AgentSocketsPlugin::watchSplitter(Konsole::ViewSplitter *splitter, Konsole::ViewManager *manager)
{
    if (!splitter || !manager) {
        return;
    }

    const QPointer<Konsole::ViewManager> guardedManager(manager);
    disconnect(splitter, &Konsole::ViewSplitter::terminalDisplayDropped, this, nullptr);
    connect(splitter, &Konsole::ViewSplitter::terminalDisplayDropped, this, [this, guardedManager]() {
        if (guardedManager) {
            scheduleViewManagerUpdate(guardedManager);
        }
    });
}

void AgentSocketsPlugin::ensureControllerAction(Konsole::SessionController *controller)
{
    if (!controller || !controller->session() || !controller->view()) {
        return;
    }
    observeAnimalTitleController(controller);
    if (controller->findChild<QAction *>(QStringLiteral("agent-sockets"), Qt::FindDirectChildrenOnly)) {
        return;
    }

    auto *session = controller->session().data();
    const bool firstAction = !_actions.contains(session);
    auto *action = new QAction(QStringLiteral("Agent sockets"), controller);
    action->setObjectName(QStringLiteral("agent-sockets"));
    action->setCheckable(true);
    _actions[session].append(action);
    if (firstAction) {
        connect(session, &QObject::destroyed, this, [this, session]() {
            removeBridge(session);
        });
    }
    const QPointer<Konsole::SessionController> guardedController(controller);
    connect(action, &QAction::toggled, this, [this, guardedController](bool checked) {
        if (!guardedController) {
            return;
        }
        const QString error = setBridgeEnabled(guardedController, checked);
        if (!error.isEmpty() && guardedController) {
            QMessageBox::warning(guardedController->view(), QStringLiteral("Agent sockets"), error);
        }
    });
    connect(action, &QObject::destroyed, this, [this, session, action]() {
        if (_actions.contains(session)) {
            _actions[session].removeAll(action);
        }
    });
    updateActions(session);
}

void AgentSocketsPlugin::ensureCopyAction(Konsole::SessionController *controller)
{
    if (!controller || !controller->session() || !controller->view()) {
        return;
    }
    if (controller->findChild<QAction *>(QStringLiteral("agent-sockets-copy"), Qt::FindDirectChildrenOnly)) {
        return;
    }

    auto *session = controller->session().data();
    const QPointer<Konsole::Session> guardedSession(session);
    auto *action = new QAction(QStringLiteral("Copy socket path"), controller);
    action->setObjectName(QStringLiteral("agent-sockets-copy"));
    action->setVisible(false);
    action->setEnabled(false);
    if (!_copyActions.contains(session)) {
        connect(session, &QObject::destroyed, this, [this, guardedSession]() {
            if (guardedSession) {
                _copyActions.remove(guardedSession.data());
            }
        });
    }
    _copyActions[session].append(action);
    connect(action, &QAction::triggered, this, [this, guardedSession]() {
        if (!guardedSession) {
            return;
        }
        const auto *bridge = _bridges.value(guardedSession.data());
        if (!bridge || !bridge->isStarted() || bridge->directoryPath().isEmpty()) {
            return;
        }
        if (auto *clipboard = QGuiApplication::clipboard()) {
            clipboard->setText(bridge->directoryPath());
        }
    });
    connect(action, &QObject::destroyed, this, [this, guardedSession, action]() {
        if (guardedSession && _copyActions.contains(guardedSession.data())) {
            _copyActions[guardedSession.data()].removeAll(action);
        }
    });
    updateActions(session);
}

void AgentSocketsPlugin::ensureRenameAction(Konsole::SessionController *controller)
{
    if (!controller || !controller->session() || !controller->view()) {
        return;
    }
    if (controller->findChild<QAction *>(QStringLiteral("agent-sockets-rename"), Qt::FindDirectChildrenOnly)) {
        return;
    }

    auto *session = controller->session().data();
    const QPointer<Konsole::Session> guardedSession(session);
    auto *action = new QAction(QStringLiteral("Rename Agent session…"), controller);
    action->setObjectName(QStringLiteral("agent-sockets-rename"));
    action->setVisible(false);
    action->setEnabled(false);
    if (!_renameActions.contains(session)) {
        connect(session, &QObject::destroyed, this, [this, guardedSession]() {
            if (guardedSession) {
                _renameActions.remove(guardedSession.data());
            }
        });
    }
    _renameActions[session].append(action);
    const QPointer<Konsole::SessionController> guardedController(controller);
    connect(action, &QAction::triggered, this, [this, guardedController]() {
        if (!guardedController || !guardedController->session()) {
            return;
        }
        // The dialogs spin a nested event loop: the bridge, the controller or
        // the session may disappear while they are open, so hold them guarded
        // and re-check everything afterwards.
        const QPointer<Konsole::Session> guardedSession(guardedController->session().data());
        const QPointer<AgentSessionBridge> guardedBridge(_bridges.value(guardedSession.data()));
        if (!guardedBridge || !guardedBridge->isStarted()) {
            return;
        }
        bool accepted = false;
        const QString name = QInputDialog::getText(guardedController->view(),
                                                  QStringLiteral("Agent sockets"),
                                                  QStringLiteral("Session name:"),
                                                  QLineEdit::Normal,
                                                  guardedBridge->sessionName(),
                                                  &accepted);
        if (!accepted || !guardedController || !guardedSession || !guardedBridge) {
            return;
        }
        if (_bridges.value(guardedSession.data()) != guardedBridge) {
            return;
        }
        QString error;
        if (!guardedBridge->renameSession(name, &error)) {
            QMessageBox::warning(guardedController->view(), QStringLiteral("Agent sockets"), error);
        }
        if (guardedSession) {
            updateActions(guardedSession.data());
        }
    });
    connect(action, &QObject::destroyed, this, [this, guardedSession, action]() {
        if (guardedSession && _renameActions.contains(guardedSession.data())) {
            _renameActions[guardedSession.data()].removeAll(action);
        }
    });
    updateActions(session);
}

QString AgentSocketsPlugin::enableSession(int sessionId)
{
    auto *session = Konsole::SessionManager::instance()->idToSession(sessionId);
    if (!session) {
        return QStringLiteral("Session %1 does not exist").arg(sessionId);
    }

    Konsole::SessionController *controller = nullptr;
    const auto views = session->views();
    for (auto *view : views) {
        if (!view || !view->sessionController()) {
            continue;
        }
        controller = view->sessionController();
        if (view->hasFocus()) {
            break;
        }
    }
    if (!controller) {
        return QStringLiteral("Session %1 has no ready view").arg(sessionId);
    }

    const QString error = setBridgeEnabled(controller, true);
    if (!error.isEmpty()) {
        return QStringLiteral("Failed to enable Agent sockets for session %1: %2").arg(sessionId).arg(error);
    }
    const auto *bridge = _bridges.value(session);
    if (!bridge || !bridge->isStarted()) {
        return QStringLiteral("Failed to enable Agent sockets for session %1: unknown error").arg(sessionId);
    }
    return {};
}

QString AgentSocketsPlugin::setBridgeEnabled(Konsole::SessionController *controller, bool enabled)
{
    if (!controller || !controller->session()) {
        return QStringLiteral("Session has no ready view");
    }

    auto *session = controller->session().data();
    observeAnimalTitleController(controller);
    if (enabled && !_bridges.contains(session)) {
        if (_runtimeRoot.isEmpty() && !AgentRuntime::ensureRoot(&_runtimeRoot, &_runtimeError)) {
            updateActions(session);
            return _runtimeError;
        }

        auto *bridge = new AgentSessionBridge(controller, _runtimeRoot, this);
        QString error;
        if (!bridge->start(&error)) {
            bridge->deleteLater();
            updateActions(session);
            return error;
        }
        _bridges.insert(session, bridge);
        applyAnimalTabTitle(session, controller);
    } else if (enabled) {
        _bridges.value(session)->updateController(controller);
        applyAnimalTabTitle(session, controller);
    } else if (auto *bridge = _bridges.take(session)) {
        releaseAnimalTitle(session, true, controller);
        bridge->stop();
        bridge->deleteLater();
    }
    updateActions(session);
    return {};
}

bool AgentSocketsPlugin::animalTabTitlesEnabled() const
{
    // Read fresh on every enable: the toggle takes effect for the next
    // session enabled after the config change, no restart needed.
    const KConfig config(QStringLiteral("konsolerc"), KConfig::SimpleConfig);
    return config.group(QStringLiteral("AgentSockets")).readEntry("AnimalTabTitles", true);
}

QString AgentSocketsPlugin::expandedDisplayedTitle(Konsole::Session *session, Konsole::SessionController *controller) const
{
    // Mirror SessionController::snapshot()'s title computation (without the
    // autosaving suffix, which only its private snapshot path can add): the
    // expanded format, a '*' while broadcasting input to the copy-to group,
    // and the session name as fallback.
    QString title = session->getDynamicTitle().simplified();
    if (controller && controller->isCopyInputActive()) {
        title.append(QLatin1Char('*'));
    }
    if (title.isEmpty()) {
        title = session->title(Konsole::Session::NameRole);
    }
    return title;
}

Konsole::SessionController *AgentSocketsPlugin::controllerForSession(Konsole::Session *session) const
{
    if (!session) {
        return nullptr;
    }
    Konsole::SessionController *fallback = nullptr;
    const auto views = session->views();
    for (auto *view : views) {
        if (!view || !view->sessionController()) {
            continue;
        }
        if (view->hasFocus()) {
            return view->sessionController();
        }
        if (!fallback) {
            fallback = view->sessionController();
        }
    }
    return fallback;
}

void AgentSocketsPlugin::observeAnimalTitleSession(Konsole::Session *session)
{
    if (!session || _observedAnimalSessions.contains(session)) {
        return;
    }
    _observedAnimalSessions.insert(session);
    const QPointer<Konsole::Session> guardedSession(session);
    connect(session, &Konsole::Session::sessionAttributeChanged, this, [this, guardedSession]() {
        if (guardedSession) {
            scheduleAnimalTitleCheck(guardedSession.data());
        }
    });
    connect(session, &QObject::destroyed, this, [this, session](QObject *) {
        _observedAnimalSessions.remove(session);
        _pendingAnimalTitleChecks.remove(session);
        releaseAnimalTitle(session, false);
    });
}

void AgentSocketsPlugin::observeAnimalTitleController(Konsole::SessionController *controller)
{
    if (!controller || _observedAnimalControllers.contains(controller)) {
        return;
    }
    _observedAnimalControllers.insert(controller);
    const QPointer<Konsole::SessionController> guardedController(controller);
    connect(controller, &Konsole::SessionController::tabRenamedByUser, this, [this, guardedController](bool) {
        if (guardedController && guardedController->session()) {
            scheduleAnimalTitleCheck(guardedController->session().data());
        }
    });
    connect(controller, &QObject::destroyed, this, [this, controller](QObject *) {
        _observedAnimalControllers.remove(controller);
    });
}

void AgentSocketsPlugin::scheduleAnimalTitleCheck(Konsole::Session *session)
{
    if (!session || _updatingAnimalTitle || !_animalTitles.contains(session)) {
        return;
    }
    if (_pendingAnimalTitleChecks.contains(session)) {
        return;
    }
    _pendingAnimalTitleChecks.insert(session);
    const QPointer<Konsole::Session> guardedSession(session);
    QTimer::singleShot(0, this, [this, guardedSession]() {
        if (!guardedSession) {
            return;
        }
        Konsole::Session *current = guardedSession.data();
        _pendingAnimalTitleChecks.remove(current);
        if (_updatingAnimalTitle) {
            return;
        }
        checkAnimalTabTitle(current);
    });
}

void AgentSocketsPlugin::checkAnimalTabTitle(Konsole::Session *session)
{
    if (!session || _updatingAnimalTitle) {
        return;
    }
    auto it = _animalTitles.constFind(session);
    if (it == _animalTitles.constEnd()) {
        return;
    }
    const AnimalTitle applied = it.value();
    const bool localOurs = session->tabTitleFormat(Konsole::Session::LocalTabTitle)
        == AgentProtocol::animalTitleFormat(applied.localFormat, applied.animal);
    const bool remoteOurs = session->tabTitleFormat(Konsole::Session::RemoteTabTitle)
        == AgentProtocol::animalTitleFormat(applied.remoteFormat, applied.animal);
    if (localOurs && remoteOurs) {
        return;
    }
    releaseAnimalTitle(session, true, controllerForSession(session));
}

void AgentSocketsPlugin::applyAnimalTabTitle(Konsole::Session *session, Konsole::SessionController *controller)
{
    if (!session || !animalTabTitlesEnabled()) {
        return;
    }
    const QScopedValueRollback<bool> updating(_updatingAnimalTitle, true);
    observeAnimalTitleSession(session);
    observeAnimalTitleController(controller);

    if (auto it = _animalTitles.find(session); it != _animalTitles.constEnd()) {
        // Already named by us in this enable lifetime. While both formats are
        // still exactly ours, refresh the displayed title. If the user renamed
        // one format meanwhile (Rename Tab edits local/remote independently),
        // release the allocation, restoring only the format that is still
        // ours, and publish cleared metadata with the manual title preserved.
        const AnimalTitle applied = it.value();
        const bool localOurs = session->tabTitleFormat(Konsole::Session::LocalTabTitle)
            == AgentProtocol::animalTitleFormat(applied.localFormat, applied.animal);
        const bool remoteOurs = session->tabTitleFormat(Konsole::Session::RemoteTabTitle)
            == AgentProtocol::animalTitleFormat(applied.remoteFormat, applied.animal);
        if (localOurs && remoteOurs) {
            if (auto *bridge = _bridges.value(session)) {
                bridge->setAnimalName(applied.animal);
            }
            session->setTitle(Konsole::Session::DisplayedTitleRole, expandedDisplayedTitle(session, controller));
        } else {
            releaseAnimalTitle(session, true, controller);
        }
        return;
    }

    if (session->isTabTitleSetByUser()) {
        return; // renamed manually before enabling: leave it alone
    }
    const QStringList animals = AgentRuntime::animalNames();
    if (!AgentProtocol::matchingAnimalPrefix(session->tabTitleFormat(Konsole::Session::LocalTabTitle), animals).isEmpty()
        || !AgentProtocol::matchingAnimalPrefix(session->tabTitleFormat(Konsole::Session::RemoteTabTitle), animals).isEmpty()) {
        return; // a crafted format already starts with an animal name: do not stack ours on top
    }

    const QString animal = AgentRuntime::nextAnimalName(_usedAnimalNames);
    AnimalTitle state;
    state.animal = animal;
    state.localFormat = session->tabTitleFormat(Konsole::Session::LocalTabTitle);
    state.remoteFormat = session->tabTitleFormat(Konsole::Session::RemoteTabTitle);
    _usedAnimalNames.insert(animal);
    _animalTitles.insert(session, state);
    if (auto *bridge = _bridges.value(session)) {
        bridge->setAnimalName(animal);
    }

    session->setTabTitleFormat(Konsole::Session::LocalTabTitle,
                               AgentProtocol::animalTitleFormat(state.localFormat, animal));
    session->setTabTitleFormat(Konsole::Session::RemoteTabTitle,
                               AgentProtocol::animalTitleFormat(state.remoteFormat, animal));
    session->tabTitleSetByUser(true);
    // snapshot() is a private slot and recomputes the displayed title from the
    // format on the next interaction; set the expanded title now so the tab
    // shows the full name at once instead of the bare animal.
    session->setTitle(Konsole::Session::DisplayedTitleRole, expandedDisplayedTitle(session, controller));
}

void AgentSocketsPlugin::releaseAnimalTitle(Konsole::Session *session, bool restoreFormats, Konsole::SessionController *controller)
{
    auto it = _animalTitles.find(session);
    if (it == _animalTitles.constEnd()) {
        return;
    }
    const AnimalTitle state = it.value();
    _animalTitles.erase(it);
    _usedAnimalNames.remove(state.animal);
    const QScopedValueRollback<bool> updating(_updatingAnimalTitle, true);
    if (restoreFormats) {
        // Give back the formats that are still ours, unless the user renamed
        // them meanwhile (then the current formats are theirs, keep them).
        bool restored = true;
        bool restoredAny = false;
        if (session->tabTitleFormat(Konsole::Session::LocalTabTitle)
            == AgentProtocol::animalTitleFormat(state.localFormat, state.animal)) {
            session->setTabTitleFormat(Konsole::Session::LocalTabTitle, state.localFormat);
            restoredAny = true;
        } else {
            restored = false;
        }
        if (session->tabTitleFormat(Konsole::Session::RemoteTabTitle)
            == AgentProtocol::animalTitleFormat(state.remoteFormat, state.animal)) {
            session->setTabTitleFormat(Konsole::Session::RemoteTabTitle, state.remoteFormat);
            restoredAny = true;
        } else {
            restored = false;
        }
        session->tabTitleSetByUser(!restored);
        // Clearing metadata before setTitle uses the restored/manual formats
        // via getDynamicTitle(), so the manual title is preserved and no
        // animal-titled metadata is published after the allocation release.
        if (auto *bridge = _bridges.value(session)) {
            bridge->setAnimalName(QString());
        }
        if (restoredAny) {
            // Publish the restored title at once instead of leaving the animal
            // prefix visible until the next controller snapshot.
            session->setTitle(Konsole::Session::DisplayedTitleRole, expandedDisplayedTitle(session, controller));
        }
        return;
    }
    if (auto *bridge = _bridges.value(session)) {
        bridge->setAnimalName(QString());
    }
}

void AgentSocketsPlugin::removeBridge(Konsole::Session *session)
{
    releaseAnimalTitle(session, false);
    if (auto *bridge = _bridges.take(session)) {
        bridge->stop();
        bridge->deleteLater();
    }
    _actions.remove(session);
    _copyActions.remove(session);
    _renameActions.remove(session);
    updateWindowToggleActions();
}

void AgentSocketsPlugin::updateActions(Konsole::Session *session)
{
    auto *bridge = _bridges.value(session);
    const bool started = bridge && bridge->isStarted();
    const auto actions = _actions.value(session);
    for (const auto &action : actions) {
        if (!action) {
            continue;
        }
        const QSignalBlocker blocker(action);
        action->setChecked(started);
        action->setText(started ? QStringLiteral("Agent sockets\n%1").arg(bridge->directoryPath()) : QStringLiteral("Agent sockets"));
        action->setToolTip(started ? QStringLiteral("%1\n%2").arg(bridge->sessionName(), bridge->directoryPath()) : QString());
    }
    const auto copyActions = _copyActions.value(session);
    for (const auto &action : copyActions) {
        if (!action) {
            continue;
        }
        action->setVisible(started);
        action->setEnabled(started);
        action->setToolTip(started ? bridge->directoryPath() : QString());
    }
    const auto renameActions = _renameActions.value(session);
    for (const auto &action : renameActions) {
        if (!action) {
            continue;
        }
        action->setVisible(started);
        action->setEnabled(started);
        action->setText(started ? QStringLiteral("Rename Agent session…\n%1").arg(bridge->sessionName())
                               : QStringLiteral("Rename Agent session…"));
    }
    updateWindowToggleActions();
}

Konsole::SessionController *AgentSocketsPlugin::activeController(Konsole::MainWindow *mainWindow) const
{
    if (!mainWindow) {
        return nullptr;
    }
    auto *manager = mainWindow->viewManager();
    if (!manager) {
        return nullptr;
    }
    auto *controller = manager->activeViewController();
    if (!controller || !controller->session()) {
        return nullptr;
    }
    return controller;
}

void AgentSocketsPlugin::updateWindowToggleAction(Konsole::MainWindow *mainWindow) const
{
    if (!mainWindow) {
        return;
    }
    auto *action = _windowToggleActions.value(mainWindow).data();
    if (!action) {
        return;
    }
    auto *controller = activeController(mainWindow);
    auto *session = controller ? controller->session().data() : nullptr;
    const auto *bridge = session ? _bridges.value(session) : nullptr;
    const bool started = bridge && bridge->isStarted();
    const QSignalBlocker blocker(action);
    action->setEnabled(session != nullptr);
    action->setChecked(started);
    if (!session) {
        action->setToolTip(QStringLiteral("No active session"));
    } else if (started) {
        action->setToolTip(QStringLiteral("Agent sockets are enabled for the active session\n%1\n%2")
                               .arg(bridge->sessionName(), bridge->directoryPath()));
    } else {
        action->setToolTip(QStringLiteral("Agent sockets are disabled for the active session"));
    }
}

void AgentSocketsPlugin::updateWindowToggleActions() const
{
    for (auto it = _windowToggleActions.cbegin(); it != _windowToggleActions.cend(); ++it) {
        if (it.key()) {
            updateWindowToggleAction(it.key());
        }
    }
}

void AgentSocketsPlugin::installAgentIconThemePath()
{
    if (_agentIconThemePath.isEmpty()) {
        QString iconRoot = QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                                  QStringLiteral("konsole-plugin-socket/icons"),
                                                  QStandardPaths::LocateDirectory);
        if (iconRoot.isEmpty() || !QFileInfo::exists(iconRoot + QStringLiteral("/hicolor/scalable/apps"))) {
            iconRoot = QDir(QStringLiteral(AGENT_SOCKETS_SOURCE_DIR)).absoluteFilePath(QStringLiteral("icons"));
        }
        if (QFileInfo::exists(iconRoot + QStringLiteral("/hicolor/scalable/apps"))) {
            _agentIconThemePath = QDir::cleanPath(iconRoot);
        }
    }
    if (_agentIconThemePath.isEmpty()) {
        return;
    }
    auto paths = QIcon::themeSearchPaths();
    if (!paths.contains(_agentIconThemePath)) {
        paths.prepend(_agentIconThemePath);
        QIcon::setThemeSearchPaths(paths);
    }
}

void AgentSocketsPlugin::hookAgentIconSession(Konsole::Session *session)
{
    if (!session || _agentIconHooked.contains(session)) {
        return;
    }
    _agentIconHooked.insert(session);
    connect(session, &Konsole::Session::sessionAttributeChanged, this, [this, session]() {
        handleSessionAttributeChanged(session);
    });
    connect(session, &QObject::destroyed, this, [this, session](QObject *) {
        _agentIconStates.remove(session);
        _agentIconHooked.remove(session);
    });
}

void AgentSocketsPlugin::handleSessionAttributeChanged(Konsole::Session *session)
{
    if (_settingAgentIcon || !session) {
        return;
    }
    auto it = _agentIconStates.find(session);
    if (it == _agentIconStates.constEnd()) {
        return;
    }
    if (session->iconName() == it->iconName) {
        return;
    }
    // External icon change (profile apply or OSC 32): remember the new base
    // icon and show the agent icon again immediately.
    it->previousIconName = session->iconName();
    _settingAgentIcon = true;
    session->setIconName(it->iconName);
    _settingAgentIcon = false;
}

void AgentSocketsPlugin::syncSessionAgentIcon(Konsole::Session *session, const QString &slug)
{
    if (!session) {
        return;
    }
    auto it = _agentIconStates.find(session);
    if (slug.isEmpty()) {
        if (it == _agentIconStates.constEnd()) {
            return;
        }
        const QString iconName = it->iconName;
        const QString previous = it->previousIconName;
        _agentIconStates.erase(it);
        if (session->iconName() == iconName) {
            _settingAgentIcon = true;
            session->setIconName(previous);
            _settingAgentIcon = false;
        }
        return;
    }

    const QString iconName = AgentRuntime::agentIconName(slug);
    if (iconName.isEmpty()) {
        return;
    }
    if (it == _agentIconStates.end()) {
        const QString previous = session->iconName();
        _agentIconStates.insert(session, AgentIconState{slug, iconName, previous});
        if (session->iconName() != iconName) {
            _settingAgentIcon = true;
            session->setIconName(iconName);
            _settingAgentIcon = false;
        }
        return;
    }
    if (it->slug != slug || it->iconName != iconName) {
        it->slug = slug;
        it->iconName = iconName;
        if (session->iconName() != iconName) {
            _settingAgentIcon = true;
            session->setIconName(iconName);
            _settingAgentIcon = false;
        }
        return;
    }
    if (session->iconName() != iconName) {
        // A profile apply or OSC 32 replaced the icon between two polls.
        it->previousIconName = session->iconName();
        _settingAgentIcon = true;
        session->setIconName(iconName);
        _settingAgentIcon = false;
    }
}

void AgentSocketsPlugin::refreshAgentIcons()
{
    installAgentIconThemePath();
    auto *manager = Konsole::SessionManager::instance();
    if (!manager) {
        return;
    }
    const auto sessions = manager->sessions();
    if (sessions.isEmpty()) {
        return;
    }
    // Backup for title-format mutations that emit no dedicated signal
    // (for example the D-Bus setTabTitleFormat method): reconcile observed
    // allocations during the existing 500 ms icon poll.
    const auto animalSessions = _animalTitles.keys();
    for (auto *session : animalSessions) {
        if (session) {
            checkAnimalTabTitle(session);
        }
    }
    QHash<Konsole::Session *, qint64> foregroundBySession;
    QList<qint64> foregroundGroups;
    for (auto *session : sessions) {
        if (!session) {
            continue;
        }
        hookAgentIconSession(session);
        const qint64 shellPid = session->processId();
        const qint64 shellGroup = AgentRuntime::processGroupOf(shellPid);
        qint64 foregroundPid = AgentRuntime::foregroundProcessGroupOf(shellPid);
        if (foregroundPid <= 0) {
            foregroundPid = session->foregroundProcessId();
        }
        if (foregroundPid <= 0) {
            syncSessionAgentIcon(session, QString());
            continue;
        }
        if (shellPid > 0 && foregroundPid == shellGroup) {
            // The shell's own group is foreground: either an idle prompt or a
            // foreground agent when job control is off (set +m). Inspect only
            // the shell and its descendants that remain in that group.
            const auto members = AgentRuntime::readGroupMembers(shellPid, shellGroup);
            syncSessionAgentIcon(session, AgentRuntime::detectAgent(members));
            continue;
        }
        foregroundBySession.insert(session, foregroundPid);
        if (!foregroundGroups.contains(foregroundPid)) {
            foregroundGroups.append(foregroundPid);
        }
    }
    if (foregroundGroups.isEmpty()) {
        return;
    }
    const auto table = AgentRuntime::readForegroundProcesses(foregroundGroups);
    for (auto it = foregroundBySession.cbegin(); it != foregroundBySession.cend(); ++it) {
        const auto related = AgentRuntime::relatedProcesses(table, it.value());
        syncSessionAgentIcon(it.key(), AgentRuntime::detectAgent(related));
    }
}

#include "agentsocketsplugin.moc"
