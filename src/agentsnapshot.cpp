#include "agentsnapshot.h"

#include "Screen.h"
#include "ScreenWindow.h"
#include "session/Session.h"
#include "terminalDisplay/TerminalDisplay.h"

#include <QJsonArray>

namespace
{
QJsonObject emptySnapshot()
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("snapshot")},
                       {QStringLiteral("columns"), 0},
                       {QStringLiteral("rows"), 0},
                       {QStringLiteral("cursor"), QJsonValue::Null},
                       {QStringLiteral("lines"), QJsonArray{}}};
}
}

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
        return emptySnapshot();
    }

    const auto screenWindow = view->screenWindow();
    auto *screen = screenWindow->screen();
    if (!screen) {
        return emptySnapshot();
    }

    const int columns = screenWindow->windowColumns();
    const int rows = screenWindow->windowLines();
    QJsonObject snapshot{{QStringLiteral("type"), QStringLiteral("snapshot")},
                         {QStringLiteral("columns"), columns},
                         {QStringLiteral("rows"), rows}};

    const int cursorRow = screen->getCursorY() - (screenWindow->currentLine() - screen->getHistLines());
    const int cursorColumn = screen->getCursorX();
    if (cursorRow >= 0 && cursorRow < rows && cursorColumn >= 0 && cursorColumn < columns) {
        snapshot.insert(QStringLiteral("cursor"),
                        QJsonObject{{QStringLiteral("row"), cursorRow}, {QStringLiteral("column"), cursorColumn}});
    } else {
        snapshot.insert(QStringLiteral("cursor"), QJsonValue::Null);
    }

    QJsonArray lines;
    for (int row = 0; row < rows; ++row) {
        const int startIndex = (screenWindow->currentLine() + row) * columns;
        QString line = screen->text(startIndex, startIndex + columns - 1, Konsole::Screen::PlainText);
        if (line.endsWith(QLatin1Char('\n'))) {
            line.chop(1);
        }
        lines.append(line);
    }
    snapshot.insert(QStringLiteral("lines"), lines);
    return snapshot;
}
