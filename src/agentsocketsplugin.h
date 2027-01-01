// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <pluginsystem/IKonsolePlugin.h>

#include <QHash>
#include <QList>
#include <QPointer>
#include <QSet>

class QAction;
class QTimer;
class AgentSessionBridge;

namespace Konsole
{
class MainWindow;
class Session;
class SessionController;
class ViewSplitter;
class ViewManager;
}

class AgentSocketsPlugin final : public Konsole::IKonsolePlugin
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.konsole.AgentSockets")

public:
    AgentSocketsPlugin(QObject *parent, const QVariantList &args);
    ~AgentSocketsPlugin() override;

    void createWidgetsForMainWindow(Konsole::MainWindow *mainWindow) override;
    void activeViewChanged(Konsole::SessionController *controller, Konsole::MainWindow *mainWindow) override;
    QList<QAction *> menuBarActions(Konsole::MainWindow *mainWindow) const override;

public Q_SLOTS:
    QString enableSession(int sessionId);

private:
    void registerViewManager(Konsole::ViewManager *manager);
    void scheduleViewManagerUpdate(Konsole::ViewManager *manager);
    void updateViewManager(Konsole::ViewManager *manager);
    void watchSplitter(Konsole::ViewSplitter *container, Konsole::ViewManager *manager);
    void ensureControllerAction(Konsole::SessionController *controller);
    void ensureCopyAction(Konsole::SessionController *controller);
    void ensureRenameAction(Konsole::SessionController *controller);
    // Empty string on success. The failure text is for the caller: the context
    // menu shows it, and enableSession returns it on D-Bus without a dialog.
    QString setBridgeEnabled(Konsole::SessionController *controller, bool enabled);
    void removeBridge(Konsole::Session *session);
    bool animalTabTitlesEnabled() const;
    QString expandedDisplayedTitle(Konsole::Session *session, Konsole::SessionController *controller) const;
    void applyAnimalTabTitle(Konsole::Session *session, Konsole::SessionController *controller);
    void releaseAnimalTitle(Konsole::Session *session, bool restoreFormats, Konsole::SessionController *controller = nullptr);
    void observeAnimalTitleSession(Konsole::Session *session);
    void observeAnimalTitleController(Konsole::SessionController *controller);
    void scheduleAnimalTitleCheck(Konsole::Session *session);
    void checkAnimalTabTitle(Konsole::Session *session);
    Konsole::SessionController *controllerForSession(Konsole::Session *session) const;
    void updateActions(Konsole::Session *session);
    QAction *ensureWindowToggleAction(Konsole::MainWindow *mainWindow);
    Konsole::SessionController *activeController(Konsole::MainWindow *mainWindow) const;
    void updateWindowToggleAction(Konsole::MainWindow *mainWindow) const;
    void updateWindowToggleActions() const;
    void installAgentIconThemePath();
    void refreshAgentIcons();
    void hookAgentIconSession(Konsole::Session *session);
    void handleSessionAttributeChanged(Konsole::Session *session);
    void syncSessionAgentIcon(Konsole::Session *session, const QString &slug);

    QString _runtimeRoot;
    QString _runtimeError;
    QHash<Konsole::ViewManager *, QList<QAction *>> _externalActions;
    QHash<Konsole::Session *, AgentSessionBridge *> _bridges;
    QHash<Konsole::Session *, QList<QPointer<QAction>>> _actions;
    QHash<Konsole::Session *, QList<QPointer<QAction>>> _copyActions;
    QHash<Konsole::Session *, QList<QPointer<QAction>>> _renameActions;
    QHash<Konsole::MainWindow *, QPointer<QAction>> _windowToggleActions;
    QSet<QString> _usedAnimalNames;
    QSet<Konsole::Session *> _observedAnimalSessions;
    QSet<Konsole::Session *> _pendingAnimalTitleChecks;
    QSet<Konsole::SessionController *> _observedAnimalControllers;
    bool _updatingAnimalTitle = false;
    struct AnimalTitle {
        QString animal;
        QString localFormat;
        QString remoteFormat;
    };
    QHash<Konsole::Session *, AnimalTitle> _animalTitles;
    struct AgentIconState {
        QString slug;
        QString iconName;
        QString previousIconName;
    };
    QHash<Konsole::Session *, AgentIconState> _agentIconStates;
    QSet<Konsole::Session *> _agentIconHooked;
    QTimer *_agentIconTimer = nullptr;
    QString _agentIconThemePath;
    bool _settingAgentIcon = false;
};
