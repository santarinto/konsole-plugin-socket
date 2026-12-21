# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""MCP (stdio) server for Konsole Agent Sockets."""

from __future__ import annotations

from typing import Any

from mcp.server.mcpserver import MCPServer
from mcp.server.mcpserver.exceptions import ToolError

from . import __version__
from .protocol import AgentSocketError, AgentSockets

server = MCPServer(
    "konsole-agent-sockets",
    version=__version__,
    instructions=(
        "Drive Konsole tabs that have Agent sockets enabled. Sessions are discovered "
        "under $XDG_RUNTIME_DIR/konsole-agent. New tabs are created only by an explicit "
        "create_session call and always have Agent sockets enabled."
    ),
)
_client = AgentSockets()


def _call(function: Any, *args: Any, **kwargs: Any) -> Any:
    try:
        return function(*args, **kwargs)
    except AgentSocketError as error:
        raise ToolError(f"{error.code}: {error.message}") from error


@server.tool()
def list_sessions(
    project: str | None = None,
    role: str | None = None,
    agent: str | None = None,
) -> list[dict[str, Any]]:
    """List Konsole sessions with Agent sockets enabled, optionally filtered by explicit labels.

    Each entry carries the discovery directory name, session id, instance id,
    startedAt, the human-readable `name`, explicit `labels` (`project`, `role`,
    `agent` when set), title, cwd, terminal size, windowId, bracketedPaste,
    framing, docs and in.frames/in.hints from meta.json, whether the out socket
    answers (`live`), and a stale marker with a reason for directories whose
    Konsole process or sockets are gone. The directory name is
    `<session-base>-<hash>` (for example `my-project-a1b2c3d4`); `instanceId`
    identifies one enabled-socket lifetime and changes when sockets are enabled
    again or Konsole restarts.

    Optional `project`, `role` and `agent` filters match explicit labels from
    meta.json (exact match, trimmed, all given filters must agree). Filtering
    does not inspect screen text or history (liveness probing still discards
    the initial out snapshot frame, as before); old metadata without labels
    never matches. Duplicate live matches are returned as separate entries -
    nothing is chosen automatically. Sessions whose sockets are disabled are
    never enabled or listed.
    """
    return _call(_client.list_sessions, project=project, role=role, agent=agent)


@server.tool()
def create_session(session: str, cwd: str, command: str = "", profile: str = "") -> dict[str, Any]:
    """Create a Konsole tab in the parent session's window and enable Agent sockets.

    `session` identifies an existing parent session and therefore the Konsole
    process and window. `cwd` must be an absolute existing directory. `profile`
    is optional; an empty value uses Konsole's default profile. The new tab is
    created through Konsole's D-Bus API, so qdbus6 is required.

    Waits until the new session's discovery directory and sockets are ready. If
    `command` is non-empty, submits it as text plus Enter through the new in
    socket; commandSent means input was accepted, not that the command finished.
    Returns sessionId, instanceId, the discovery session/path, name and cwd.
    """
    return _call(_client.create_session, session, cwd, command, profile)


@server.tool()
def read_screen(session: str) -> dict[str, Any]:
    """Read the visible screen of a session as a snapshot.

    `session` is the discovery directory name (for example
    "my-project-a1b2c3d4"), its full path, the session id from meta.json, the
    instanceId, or the human-readable
    name from list_sessions (an ambiguous name is refused with the candidate
    directories). Returns columns, rows, buffer, cursor, seq, epoch, visible
    lines, the current bracketedPaste state (from the out snapshot when the
    plugin sends it, otherwise from meta.json), and the protocol docs/in hints
    read from meta.json. Use bracketedPaste before sending text to a TUI.
    """
    return _call(_client.read_screen, session)


@server.tool()
def send_text(session: str, text: str, enter: bool = False) -> dict[str, Any]:
    """Type text into a session, multiline text included.

    The text goes as one frame. Newlines (LF or CRLF) are kept: when the
    application in the terminal enabled bracketed paste (DECSET 2004) the
    plugin wraps the non-empty text in ESC[200~ ... ESC[201~ (single-line text
    included), so a prompt reaches a TUI input field whole, without
    intermediate submissions, and a following Enter is not swallowed as part
    of the paste. If the application did not enable bracketed paste, the
    text is typed directly and multiline text is refused with
    `paste-unavailable`. A paste terminator inside the text is stripped.

    Other control characters are rejected; send them with send_key. A trailing
    newline is content, not an implicit Enter: pass `enter` to submit. With
    `enter`, a plugin advertising atomic submit (meta hints) receives one text
    frame with submit:true - the plugin inserts the text and presses Enter as
    one unit, the preferred path for TUI chats (OpenCode, Codex, Claude Code);
    older plugins get the fallback of an acknowledged text followed by a
    separate Enter key frame. Newer plugins acknowledge text/key with matching
    ok/id replies; older plugins use the compatible snapshot barrier.
    """
    return _call(_client.send_text, session, text, enter)


@server.tool()
def send_key(session: str, key: str) -> dict[str, Any]:
    """Press one named key in a session.

    Valid keys: enter, tab, escape, backspace, up, down, left, right, home, end,
    pageup, pagedown, ctrl-c, ctrl-d, ctrl-z. Ctrl-c/ctrl-d/ctrl-z are sent only
    when explicitly requested here.
    """
    return _call(_client.send_key, session, key)


@server.tool()
def run_command(session: str, command: str, timeout_s: float = 30.0) -> dict[str, Any]:
    """Run a shell command and return its new output.

    Sends `command` plus Enter (one atomic text frame when the plugin
    advertises submit, otherwise an acknowledged text plus a separate Enter),
    then waits for a shell-integration command finished event (OSC 133/777), a
    silence frame, or the timeout. The result names how completion was detected
    and includes status/exitCode when the terminal supplied them. Output comes
    from the lines stream.
    """
    return _call(_client.run_command, session, command, timeout_s)


@server.tool()
def wait_for(
    session: str,
    pattern: str | None = None,
    silence: bool = False,
    timeout_s: float = 30.0,
    quiet_s: float = 1.0,
) -> dict[str, Any]:
    """Wait until a regular expression appears on screen, or until output is quiet.

    Pass exactly one of `pattern` or `silence`. With `silence`, waits until no
    frame arrives for `quiet_s` seconds. Returns matched/reason/elapsed_s and the
    matching line when there is one.
    """
    return _call(_client.wait_for, session, pattern, silence, timeout_s, quiet_s)


@server.tool()
def tail_lines(session: str, n: int = 20) -> dict[str, Any]:
    """Return the last n lines of a session.

    Newer plugins return up to 2,000 existing completed lines, including
    scrollback, through an in:snapshot history request. With an older plugin the
    client enables the lines stream briefly, collects new completed lines and
    falls back to the visible snapshot when no lines arrive. Output is capped
    and marked as truncated when it exceeds the response limit.
    """
    return _call(_client.tail_lines, session, n)


def main() -> None:
    server.run()


if __name__ == "__main__":
    main()
