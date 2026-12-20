# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
from __future__ import annotations

import json
from pathlib import Path

from fake_session import FakeSession

from konsole_agent_mcp import cli
from konsole_agent_mcp.protocol import AgentSocketError


def _session(runtime_dir: Path, directory: str, project: str, agent: str, instance: str) -> FakeSession:
    return FakeSession(
        runtime_dir,
        directory,
        meta={
            "instanceId": instance,
            "name": f"{project}-{agent}",
            "cwd": "/home/user/local-checkout",
            "labels": {"project": project, "agent": agent},
        },
    )


def _run(monkeypatch, tmp_path: Path, capsys, argv: list[str]) -> tuple[int, object]:
    monkeypatch.setenv("XDG_RUNTIME_DIR", str(tmp_path))
    code = cli.main(argv)
    captured = capsys.readouterr()
    return code, json.loads(captured.out)


def test_cli_list_filters_labels(monkeypatch, tmp_path: Path, capsys) -> None:
    first = _session(tmp_path, "111-1", "benchmark", "deepseek", "inst-1")
    second = _session(tmp_path, "222-1", "ai-server", "astra", "inst-2")
    try:
        code, result = _run(
            monkeypatch,
            tmp_path,
            capsys,
            ["list", "--project", "ai-server", "--agent", "astra"],
        )
        assert code == 0
        assert len(result) == 1
        entry = result[0]
        assert entry["session"] == "222-1"
        assert entry["name"] == "ai-server-astra"
        assert entry["instanceId"] == "inst-2"
        assert entry["live"] is True
        assert entry["labels"] == {"project": "ai-server", "agent": "astra"}
        assert first.in_frames == [] and second.in_frames == []
    finally:
        first.close()
        second.close()


def test_cli_resolve_returns_unique_live_session(monkeypatch, tmp_path: Path, capsys) -> None:
    session = _session(tmp_path, "111-1", "benchmark", "deepseek", "inst-1")
    try:
        code, result = _run(
            monkeypatch,
            tmp_path,
            capsys,
            ["resolve", "--project", "benchmark", "--agent", "deepseek"],
        )
        assert code == 0
        assert result["session"] == "111-1"
        assert result["name"] == "benchmark-deepseek"
        assert result["instanceId"] == "inst-1"
        assert result["live"] is True
        assert result["labels"] == {"project": "benchmark", "agent": "deepseek"}
    finally:
        session.close()


def test_cli_resolve_shows_ambiguous_candidates(monkeypatch, tmp_path: Path, capsys) -> None:
    first = _session(tmp_path, "111-1", "benchmark", "deepseek", "inst-1")
    second = _session(tmp_path, "222-1", "benchmark", "deepseek", "inst-2")
    try:
        code, result = _run(
            monkeypatch,
            tmp_path,
            capsys,
            ["resolve", "--project", "benchmark", "--agent", "deepseek"],
        )
        assert code == 1
        assert result["error"] == "ambiguous-session"
        assert {candidate["session"] for candidate in result["candidates"]} == {"111-1", "222-1"}
        assert {candidate["instanceId"] for candidate in result["candidates"]} == {"inst-1", "inst-2"}
        assert all(candidate["live"] is True for candidate in result["candidates"])
    finally:
        first.close()
        second.close()


def test_cli_resolve_requires_a_label(monkeypatch, tmp_path: Path, capsys) -> None:
    code, result = _run(monkeypatch, tmp_path, capsys, ["resolve"])
    assert code == 1
    assert result["error"] == "bad-request"


def test_cli_ambiguous_candidates_come_from_resolution(monkeypatch, tmp_path: Path, capsys) -> None:
    candidates = [{"session": "111-1", "instanceId": "inst-1"}]

    def ambiguous_resolve(self, **kwargs):
        raise AgentSocketError("ambiguous-session", "two matches", candidates=candidates)

    def must_not_rescan(self, **kwargs):
        raise AssertionError("CLI must not rescan after ambiguous-session")

    monkeypatch.setattr(cli.AgentSockets, "resolve_labels", ambiguous_resolve)
    monkeypatch.setattr(cli.AgentSockets, "list_sessions", must_not_rescan)
    code, result = _run(monkeypatch, tmp_path, capsys, ["resolve", "--project", "x"])
    assert code == 1
    assert result["error"] == "ambiguous-session"
    assert result["candidates"] == candidates
