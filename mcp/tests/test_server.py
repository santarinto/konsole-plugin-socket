# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
from __future__ import annotations

import asyncio
import sys
from pathlib import Path

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

from fake_session import FakeSession


def test_mcp_stdio_lists_tools_and_reads_screen(tmp_path: Path) -> None:
    session = FakeSession(tmp_path)
    session.update_meta(
        instanceId="inst-1",
        labels={"project": "benchmark", "role": "deepseek", "agent": "deepseek"},
    )
    try:
        asyncio.run(_exercise(tmp_path))
    finally:
        session.close()


async def _exercise(runtime_dir: Path) -> None:
    parameters = StdioServerParameters(
        command=sys.executable,
        args=["-m", "konsole_agent_mcp.server"],
        env={"XDG_RUNTIME_DIR": str(runtime_dir)},
    )
    async with stdio_client(parameters) as (read, write):
        async with ClientSession(read, write) as session:
            await session.initialize()
            tools = await session.list_tools()
            names = {tool.name for tool in tools.tools}
            assert names == {
                "list_sessions",
                "create_session",
                "read_screen",
                "send_text",
                "send_key",
                "run_command",
                "wait_for",
                "tail_lines",
            }
            listed = await session.call_tool("list_sessions", {})
            assert not listed.is_error
            assert "fake shell" in str(listed.content)
            filtered = await session.call_tool(
                "list_sessions",
                {"project": "benchmark", "role": "deepseek", "agent": "deepseek"},
            )
            assert not filtered.is_error
            assert "inst-1" in str(filtered.content)
            assert "benchmark" in str(filtered.content)
            empty = await session.call_tool("list_sessions", {"project": "other"})
            assert not empty.is_error
            assert "fake shell" not in str(empty.content)
            screen = await session.call_tool("read_screen", {"session": "1"})
            assert not screen.is_error
            assert "columns" in str(screen.content)
