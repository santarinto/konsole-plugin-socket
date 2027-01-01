#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Live discovery checks for explicit labels in isolated Xvfb QA."""
from __future__ import annotations

import contextlib
import io
import json
import sys
from pathlib import Path

from konsole_agent_mcp import cli
from konsole_agent_mcp.protocol import AgentSocketError, AgentSockets


def check(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def _cli_json(argv: list[str]) -> tuple[int, object]:
    buffer = io.StringIO()
    with contextlib.redirect_stdout(buffer):
        code = cli.main(argv)
    return code, json.loads(buffer.getvalue())


def _forbid_sockets():
    from unittest.mock import patch

    def fail(*_args, **_kwargs):
        raise AssertionError("metadata-only CLI inventory must not open a socket")

    return (
        patch("konsole_agent_mcp.protocol.FrameConnection.connect", fail),
        patch("konsole_agent_mcp.protocol.AgentSockets._probe", staticmethod(fail)),
        patch("konsole_agent_mcp.protocol.socket.socket", fail),
    )


def verify(root: Path, instance_deepseek: str, instance_astra: str) -> None:
    client = AgentSockets(root=root)
    all_sessions = client.list_sessions()
    check(len(all_sessions) == 3, f"expected three labeled tabs: {all_sessions}")

    deepseek = client.list_sessions(agent="deepseek")
    check(len(deepseek) == 2, f"expected two DeepSeek tabs: {deepseek}")
    check({entry["labels"]["project"] for entry in deepseek} == {"benchmark", "ai-server"}, deepseek)
    check(all(entry["live"] is True and entry["instanceId"] for entry in deepseek), deepseek)

    ai = client.list_sessions(project="ai-server", role="deepseek")
    check(len(ai) == 1, f"expected one ai-server DeepSeek tab: {ai}")
    check(ai[0]["instanceId"] == instance_deepseek, ai[0])
    check(ai[0]["live"] is True and bool(ai[0]["name"]), ai[0])

    astra = client.list_sessions(project="ai-server", role="astra")
    check(len(astra) == 1, f"expected one Astra tab: {astra}")
    check(astra[0]["instanceId"] == instance_astra, astra[0])
    check(astra[0]["live"] is True, astra[0])

    # Local cwd/title/human name are not labels: every tab shares the QA cwd,
    # while the explicit project labels are benchmark and ai-server.
    local_name = Path(astra[0]["cwd"]).name
    check(client.list_sessions(project=local_name) == [], f"cwd leaked into labels: {local_name}")
    check(all(entry["labels"].get("project") != local_name for entry in all_sessions), all_sessions)

    try:
        client.resolve_labels(project="ai-server", role="deepseek")
    except AgentSocketError as error:
        raise AssertionError(f"unique label resolution failed: {error}") from error
    check(
        client.resolve_labels(project="ai-server", role="astra").instance_id == instance_astra,
        "Astra label resolution mismatch",
    )

    code, listed = _cli_json(["list", "--project", "ai-server", "--role", "deepseek"])
    check(code == 0 and len(listed) == 1 and listed[0]["instanceId"] == instance_deepseek, (code, listed))
    code, resolved = _cli_json(["resolve", "--project", "ai-server", "--role", "astra"])
    check(
        code == 0
        and resolved["live"] is True
        and resolved["instanceId"] == instance_astra
        and resolved["name"],
        (code, resolved),
    )

    # Metadata-only inventory contract: no socket connections while listing or
    # revalidating, absolute paths, structured animal, explicit labels/unknowns.
    patches = _forbid_sockets()
    for patcher in patches:
        patcher.start()
    try:
        code, inventory = _cli_json(["inventory"])
        check(code == 0, (code, inventory))
        check(inventory.get("inventoryVersion") == 1, inventory)
        check(inventory.get("availabilityBasis") == "metadata-only", inventory)
        check(isinstance(inventory.get("generatedAt"), str) and inventory["generatedAt"].endswith("Z"), inventory)
        entries = inventory.get("sessions", [])
        check(len(entries) == 3, entries)
        instances = {entry["instanceId"] for entry in entries}
        check(None not in instances and len(instances) == 3, entries)
        check({instance_deepseek, instance_astra} <= instances, entries)
        by_instance = {entry["instanceId"]: entry for entry in entries}
        for entry in entries:
            check(isinstance(entry["path"], str) and Path(entry["path"]).is_absolute(), entry)
            check(Path(entry["path"]).parent == root, entry)
            check(entry["identity"] == entry["instanceId"], entry)
            check(entry["status"] == "present" and entry["reason"] is None, entry)
            check(isinstance(entry["animal"], str) and bool(entry["animal"]), entry)
            check(entry["model"] is None, entry)
            check(entry["project"] == entry["labels"].get("project"), entry)
            check(entry["agent"] == entry["labels"].get("agent"), entry)
            check(entry["role"] == entry["labels"].get("role"), entry)
        current = by_instance[instance_deepseek]
        revalidated = client.revalidate_path(current["path"], current["identity"])
        check(revalidated["valid"] is True and revalidated["status"] == "present", revalidated)
        code, cli_revalidated = _cli_json(
            ["revalidate", "--path", current["path"], "--identity", current["identity"]]
        )
        check(code == 0 and cli_revalidated["valid"] is True, (code, cli_revalidated))
    finally:
        for patcher in reversed(patches):
            patcher.stop()
    print("DISCOVERY QA metadata-only inventory/revalidate CLI OK")


def ambiguous(root: Path) -> None:
    client = AgentSockets(root=root)
    listed = client.list_sessions(project="ai-server", role="deepseek")
    check(len(listed) == 2, f"expected explicit duplicate tabs: {listed}")
    check({entry["live"] for entry in listed} == {True}, listed)
    try:
        client.resolve_labels(project="ai-server", role="deepseek")
    except AgentSocketError as error:
        check(error.code == "ambiguous-session", f"unexpected ambiguity error: {error}")
    else:
        raise AssertionError("resolve_labels chose one of two duplicate tabs")
    code, payload = _cli_json(["resolve", "--project", "ai-server", "--role", "deepseek"])
    check(code == 1 and payload.get("error") == "ambiguous-session", (code, payload))
    check(len(payload.get("candidates", [])) == 2, payload)
    check({candidate["live"] for candidate in payload["candidates"]} == {True}, payload)
    print("DISCOVERY QA duplicates are explicit and never auto-selected OK")


def after_reenable(root: Path, old_instance: str, new_instance: str) -> None:
    check(old_instance != new_instance, "re-enable reused the old instanceId")
    client = AgentSockets(root=root)
    listed = client.list_sessions(project="benchmark-v2", agent="deepseek")
    check(len(listed) == 1, f"new labels not visible after re-enable: {listed}")
    entry = listed[0]
    check(entry["instanceId"] == new_instance and entry["live"] is True, entry)
    check(entry["labels"] == {"project": "benchmark-v2", "agent": "deepseek"}, entry)
    check(client.list_sessions(project="benchmark", agent="deepseek") == [], "old label leaked after re-enable")
    check(all(item["instanceId"] != old_instance for item in client.list_sessions()), "old instance still listed")
    print("DISCOVERY QA re-enable gets a new instance with fresh labels OK")


def after_restart(root: Path, old_instance: str, new_instance: str) -> None:
    check(old_instance != new_instance, "restart reused the old instanceId")
    client = AgentSockets(root=root)
    listed = client.list_sessions(project="after-restart", role="astra", agent="astra")
    check(len(listed) == 1 and listed[0]["instanceId"] == new_instance, listed)
    check(listed[0]["live"] is True, listed[0])
    check(client.list_sessions(project="benchmark-v2") == [], "old labels survived restart")
    print("DISCOVERY QA restart uses a fresh instance and fresh labels OK")


def main() -> None:
    if len(sys.argv) < 3:
        raise SystemExit("usage: discovery_check.py verify|ambiguous|after-reenable|after-restart ...")
    mode = sys.argv[1]
    root = Path(sys.argv[2])
    if mode == "verify":
        verify(root, sys.argv[3], sys.argv[4])
    elif mode == "ambiguous":
        ambiguous(root)
    elif mode == "after-reenable":
        after_reenable(root, sys.argv[3], sys.argv[4])
    elif mode == "after-restart":
        after_restart(root, sys.argv[3], sys.argv[4])
    else:
        raise SystemExit(f"unknown mode: {mode}")


if __name__ == "__main__":
    main()
