# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Integration check of the MCP server against a live Konsole session.

Run under qa/mcp-xvfb.sh with the plugin loaded and Agent sockets enabled.
"""

from __future__ import annotations

import asyncio
import re
import sys
import time
from pathlib import Path

from konsole_agent_mcp.protocol import AgentSocketError, AgentSockets, FrameConnection


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"MCP integration failed: {message}")


def direct_checks(root: Path) -> None:
    client = AgentSockets(root=root)
    before = {entry.name for entry in root.iterdir()}
    sessions = client.list_sessions()
    session = next(
        (entry for entry in sessions if str(entry.get("sessionId", entry.get("id"))) == "1"),
        None,
    )
    check(session is not None, f"session 1 is not listed: {sessions}")
    check(session["live"] is True, f"session 1 is not live: {session}")
    check(bool(session.get("instanceId")), f"session 1 has no instanceId: {session}")
    check(bool(session.get("startedAt")), f"session 1 has no startedAt: {session}")
    check(bool(session.get("name")), f"session 1 has no name: {session}")
    check(
        re.fullmatch(r"work-[0-9a-f]{8}", session["session"]) is not None,
        f"session 1 directory is not <cwd>-<hash>: {session['session']}",
    )
    check(
        sorted(path.name for path in (root / session["session"]).iterdir()) == ["in", "meta.json", "out"],
        f"session 1 directory does not keep in/out/meta.json: {session['session']}",
    )
    check(session.get("framing") == "ndjson", f"session 1 has no framing: {session}")
    check(bool(session.get("docs", {}).get("quickstart")), f"session 1 has no docs: {session}")
    check(len(session.get("in", {}).get("hints", [])) >= 3, f"session 1 has no hints: {session}")
    check(isinstance(session.get("bracketedPaste"), bool), f"session 1 has no paste state: {session}")
    check(client.resolve(session["name"]).directory == root / session["session"], "name does not resolve to its session")

    screen = client.read_screen("1")
    check(int(screen["columns"] or 0) > 0, f"read_screen returned no size: {screen}")

    marker = f"MCP-DIRECT-{time.time_ns()}"
    result = client.run_command("1", f"echo {marker}", timeout_s=10)
    check(marker in result["output"], f"run_command output misses {marker}: {result}")
    check(result["completion"] in ("event", "silence"), f"unexpected completion: {result}")

    waited_marker = f"MCP-WAIT-{time.time_ns()}"
    client.send_text("1", f"echo {waited_marker}", enter=True)
    waited = client.wait_for("1", pattern=waited_marker, timeout_s=5)
    check(waited["matched"] is True, f"wait_for did not find {waited_marker}: {waited}")

    tail = client.tail_lines("1", n=5)
    check(bool(tail["lines"]), f"tail_lines returned nothing: {tail}")

    client.run_command("1", "seq 1 120; echo MCP_HISTORY_END", timeout_s=10)
    history = client.tail_lines("1", n=100)
    check(history["source"] == "history", f"tail_lines did not use scrollback history: {history}")
    check("31" in history["lines"], f"history tail misses lines above the screen: {history}")
    check("120" in history["lines"], f"history tail misses its end: {history}")
    check(any("MCP_HISTORY_END" in line for line in history["lines"]), f"history marker is missing: {history}")

    try:
        client.send_key("1", "f13")
    except AgentSocketError as error:
        check(error.code == "unknown-key", f"unexpected unknown-key error: {error}")
    else:
        raise SystemExit("MCP integration failed: send_key accepted f13")

    raw = FrameConnection(root / session["session"] / "in").connect()
    try:
        raw.send({"type": "key", "key": "f13"})
        try:
            raw.read_frame(2)
        except AgentSocketError as error:
            check(error.code == "unknown-key", f"plugin did not reject f13: {error}")
        else:
            raise SystemExit("MCP integration failed: plugin accepted f13 on the wire")
    finally:
        raw.close()

    client.send_text("1", "sleep 30", enter=True)
    client.wait_for("1", pattern=r"sleep 30", timeout_s=3)
    time.sleep(0.2)
    client.send_key("1", "ctrl-c")
    after = client.run_command("1", "echo AFTER-CTRL-C", timeout_s=10)
    check("AFTER-CTRL-C" in after["output"], f"ctrl-c did not return the shell: {after}")

    created_marker = f"MCP-CREATE-{time.time_ns()}"
    created = client.create_session("1", "/tmp", f"echo {created_marker}")
    check(created["sessionId"] != 1, f"create_session reused session 1: {created}")
    check(
        re.fullmatch(r"tmp-[0-9a-f]{8}", created["session"]) is not None,
        f"created session directory is not <cwd>-<hash>: {created['session']}",
    )
    check(bool(created["instanceId"]), f"created session has no instanceId: {created}")
    check(created["cwd"] == "/tmp", f"created session has the wrong cwd: {created}")
    check(created["commandSent"] is True, f"created session command was not sent: {created}")
    created_wait = client.wait_for(created["session"], pattern=created_marker, timeout_s=5)
    check(created_wait["matched"] is True, f"created session did not run its command: {created_wait}")
    try:
        client.send_text(created["session"], "exit", enter=True)
    except AgentSocketError as error:
        check(error.code == "closed", f"closing the created session failed: {error}")
    deadline = time.monotonic() + 5
    while (root / created["session"]).exists() and time.monotonic() < deadline:
        time.sleep(0.05)
    check(not (root / created["session"]).exists(), "created session did not close cleanly")

    after_dirs = {entry.name for entry in root.iterdir()}
    check(before == after_dirs, f"the MCP client created or removed sessions: {before} -> {after_dirs}")


async def mcp_checks(root: Path) -> None:
    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client

    parameters = StdioServerParameters(
        command=sys.executable,
        args=["-m", "konsole_agent_mcp.server"],
        env={"XDG_RUNTIME_DIR": str(root.parent)},
    )
    async with stdio_client(parameters) as (read, write):
        async with ClientSession(read, write) as session:
            await session.initialize()
            tools = await session.list_tools()
            names = {tool.name for tool in tools.tools}
            expected = {
                "list_sessions",
                "create_session",
                "read_screen",
                "send_text",
                "send_key",
                "run_command",
                "wait_for",
                "tail_lines",
            }
            check(names == expected, f"unexpected tools: {names}")
            listed = await session.call_tool("list_sessions", {})
            check(not listed.is_error, f"list_sessions failed: {listed.content}")
            screen = await session.call_tool("read_screen", {"session": "1"})
            check(not screen.is_error, f"read_screen failed: {screen.content}")
            marker = f"MCP-STDIO-{time.time_ns()}"
            result = await session.call_tool(
                "run_command",
                {"session": "1", "command": f"echo {marker}", "timeout_s": 10},
            )
            check(not result.is_error, f"run_command failed: {result.content}")
            check(marker in str(result.content), f"MCP run_command output misses {marker}: {result.content}")


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit("usage: integration_xvfb.py <runtime-root>")
    root = Path(sys.argv[1])
    direct_checks(root)
    asyncio.run(mcp_checks(root))
    print("MCP XVFB OK: discovery, create, screen, command, wait, tail, keys and MCP stdio")


if __name__ == "__main__":
    main()
