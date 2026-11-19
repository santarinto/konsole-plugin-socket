#include "agentsnapshot.h"

#include "agentprotocol.h"

#include "Screen.h"
#include "ScreenWindow.h"
#include "session/Session.h"
#include "terminalDisplay/TerminalDisplay.h"

AgentSnapshot::AgentSnapshot(QObject *parent)
    : QObject(parent)
{
}

void AgentSnapshot::setSession(Konsole::Session *session)
{
    if (_session == session) {
        return;
    }

    for (const auto &view : _watchedViews) {
        if (view) {
            disconnect(view, nullptr, this, nullptr);
        }
    }
    _watchedViews.clear();
    _lastFocusedView.clear();
    _session = session;
}

void AgentSnapshot::refreshViews()
{
    if (!_session) {
        _lastFocusedView.clear();
        return;
    }

    _watchedViews.removeAll(nullptr);
    const auto views = _session->views();
    if (_lastFocusedView && !views.contains(_lastFocusedView)) {
        _lastFocusedView.clear();
    }

    for (auto *view : views) {
        if (!view || _watchedViews.contains(view)) {
            continue;
        }

        _watchedViews.append(view);
        const QPointer<Konsole::TerminalDisplay> guardedView(view);
        connect(view, &Konsole::TerminalDisplay::compositeFocusChanged, this,
                [this, guardedView](bool focused) {
                    if (focused && guardedView) {
                        _lastFocusedView = guardedView;
                    }
                });
        if (view->hasFocus()) {
            _lastFocusedView = view;
        }
    }
}

QJsonObject AgentSnapshot::snapshot()
{
    refreshViews();

    Konsole::TerminalDisplay *view = _lastFocusedView;
    if (!view && _session) {
        const auto views = _session->views();
        view = views.isEmpty() ? nullptr : views.constFirst();
    }
    if (!view || view->screenWindow().isNull()) {
        return AgentProtocol::snapshotObject({});
    }

    const auto screenWindow = view->screenWindow();
    auto *screen = screenWindow->screen();
    if (!screen) {
        return AgentProtocol::snapshotObject({});
    }

    AgentProtocol::SnapshotData snapshot;
    snapshot.columns = screenWindow->windowColumns();
    snapshot.rows = screenWindow->windowLines();

    const int cursorRow = screen->getCursorY() - (screenWindow->currentLine() - screen->getHistLines());
    const int cursorColumn = screen->getCursorX();
    if (cursorRow >= 0 && cursorRow < snapshot.rows && cursorColumn >= 0 && cursorColumn < snapshot.columns) {
        snapshot.cursor = AgentProtocol::Cursor{cursorRow, cursorColumn};
    }

    for (int row = 0; row < snapshot.rows; ++row) {
        const int startIndex = (screenWindow->currentLine() + row) * snapshot.columns;
        QString line = screen->text(startIndex, startIndex + snapshot.columns - 1, Konsole::Screen::PlainText);
        if (line.endsWith(QLatin1Char('\n'))) {
            line.chop(1);
        }
        snapshot.lines.append(line);
    }
    return AgentProtocol::snapshotObject(snapshot);
}
