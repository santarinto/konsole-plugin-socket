# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Pathological metadata/path and root-open regressions for the inventory contract (KPLS-60)."""

from __future__ import annotations

import errno
import json
import os
from pathlib import Path

import pytest
from fake_session import FakeSession

from konsole_agent_mcp import cli, protocol
from konsole_agent_mcp.protocol import AgentSockets, AgentSocketError


@pytest.fixture
def runtime_dir(tmp_path: Path) -> Path:
    return tmp_path


def _client(runtime_dir: Path) -> AgentSockets:
    return AgentSockets(root=runtime_dir / "konsole-agent")


def _session(runtime_dir: Path, name: str, **meta: object) -> FakeSession:
    values: dict[str, object] = {
        "id": 7,
        "sessionId": 7,
        "instanceId": "inst-ok",
        "name": "work",
        "title": "work : zsh",
        "labels": {"project": "ai-server", "role": "developer", "agent": "deepseek"},
        "cwd": "/tmp/work",
        "konsolePid": os.getpid(),
    }
    values.update(meta)
    return FakeSession(runtime_dir, name, meta=values)


def _forbid_sockets(monkeypatch: pytest.MonkeyPatch) -> None:
    def must_not_connect(*_args: object, **_kwargs: object) -> object:
        raise AssertionError("metadata-only inventory must not open a socket")

    monkeypatch.setattr(protocol.FrameConnection, "connect", must_not_connect)
    monkeypatch.setattr(protocol.AgentSockets, "_probe", staticmethod(must_not_connect))
    monkeypatch.setattr(protocol.socket, "socket", must_not_connect)


@pytest.mark.parametrize("open_errno", [errno.ELOOP, errno.ENOTDIR])
def test_directory_link_errno_classification_eloop_and_enotdir(
    runtime_dir: Path,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    open_errno: int,
) -> None:
    keep = _session(runtime_dir, "keep-a1b2c3d4")
    link = runtime_dir / "konsole-agent" / "link-a1b2c3d4"
    outside = tmp_path / "outside"
    outside.mkdir()
    link.symlink_to(outside, target_is_directory=True)
    real_open = os.open

    def failing_open(path: object, flags: int, *args: object, **kwargs: object) -> int:
        name = os.fspath(path)
        absolute = os.path.abspath(name) if isinstance(name, str) else name
        if (kwargs.get("dir_fd") is not None and name == link.name) or absolute == str(link):
            raise OSError(open_errno, os.strerror(open_errno))
        return real_open(path, flags, *args, **kwargs)

    try:
        with monkeypatch.context() as race:
            _forbid_sockets(race)
            race.setattr(protocol.os, "open", failing_open)
            with pytest.raises(AgentSocketError) as direct:
                protocol._open_directory_nofollow(link, label=link)
            assert direct.value.code == "forbidden"
            assert direct.value.message == f"{link} is a symlink"
            by_name = {
                entry["session"]: entry
                for entry in _client(runtime_dir).inventory()["sessions"]
            }
        reason = by_name["link-a1b2c3d4"]["reason"]
        assert by_name["link-a1b2c3d4"]["status"] == "stale"
        assert reason.endswith(f"{link} is a symlink")
        assert "not a directory" not in reason
    finally:
        keep.close()


def test_inventory_invalid_surrogate_instance_id_and_cli_output_safe(
    runtime_dir: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    session = FakeSession(
        runtime_dir,
        "sur-a1b2c3d4",
        meta={
            "id": 1,
            "sessionId": 1,
            "instanceId": "\ud800",
            "konsolePid": os.getpid(),
            "title": "bad\ud800",
            "labels": {"project": "bad\ud800"},
        },
    )
    try:
        monkeypatch.setenv("XDG_RUNTIME_DIR", str(runtime_dir))
        with monkeypatch.context() as no_sockets:
            _forbid_sockets(no_sockets)
            inventory = _client(runtime_dir).inventory()
            entry = inventory["sessions"][0]
            assert entry["status"] == "stale"
            assert entry["instanceId"] is None
            assert entry["identity"] is None
            assert "instanceId" in entry["reason"]
            serialized = json.dumps(inventory, ensure_ascii=False, allow_nan=False)
            serialized.encode("utf-8")
            assert "\ud800" not in serialized

            code = cli.main(["inventory"])
            out = capsys.readouterr().out
            assert code == 0
            out.encode("utf-8")
            payload = json.loads(out)
            assert payload["sessions"][0]["status"] == "stale"
            path = payload["sessions"][0]["path"]

            result = _client(runtime_dir).revalidate_path(path, "\ud800")
            assert result["valid"] is False
            assert result["identityMatches"] is False
            assert result["status"] == "stale"
            assert result["session"]["identity"] is None
            json.dumps(result, ensure_ascii=False, allow_nan=False).encode("utf-8")

            code = cli.main(["revalidate", "--path", path, "--identity", "\ud800"])
            out = capsys.readouterr().out
            assert code == 1
            out.encode("utf-8")
            payload = json.loads(out)
            assert payload["valid"] is False
    finally:
        session.close()


def test_inventory_corrupt_surrogate_fields_do_not_crash(
    runtime_dir: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    session = FakeSession(
        runtime_dir,
        "fields-a1b2c3d4",
        meta={
            "id": 1,
            "sessionId": 1,
            "instanceId": "inst-valid",
            "konsolePid": os.getpid(),
            "title": "проект\ud800 🚀",
            "name": "имя\ud800",
            "cwd": "/tmp/\ud800",
            "startedAt": "2027-\ud800",
            "labels": {
                "project": "bad\ud800",
                "role": "разработчик",
                "agent": "агент",
            },
            "animal": "fox\ud800",
        },
    )
    try:
        monkeypatch.setenv("XDG_RUNTIME_DIR", str(runtime_dir))
        with monkeypatch.context() as no_sockets:
            _forbid_sockets(no_sockets)
            inventory = _client(runtime_dir).inventory()
            entry = inventory["sessions"][0]
            assert entry["status"] == "present"
            assert entry["labels"] == {"role": "разработчик", "agent": "агент"}
            assert entry["project"] is None
            assert entry["role"] == "разработчик"
            assert entry["animal"] is None
            assert entry["title"] == "проект\ufffd 🚀"
            assert entry["name"] == "имя\ufffd"
            assert entry["cwd"] == "/tmp/\ufffd"
            serialized = json.dumps(inventory, ensure_ascii=False, allow_nan=False)
            serialized.encode("utf-8")
            assert "\ud800" not in serialized

            code = cli.main(["inventory"])
            out = capsys.readouterr().out
            assert code == 0
            out.encode("utf-8")
            payload = json.loads(out)
            assert payload["sessions"][0]["title"] == "проект\ufffd 🚀"
    finally:
        session.close()


def test_unicode_ok(
    runtime_dir: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    session = FakeSession(
        runtime_dir,
        "u-тест",
        meta={
            "id": 1,
            "sessionId": 1,
            "instanceId": "inst-уникод",
            "konsolePid": os.getpid(),
            "title": "fox — проект 🚀",
            "name": "имя",
            "cwd": "/tmp/проект",
            "labels": {
                "project": "проект",
                "role": "разработчик",
                "agent": "агент",
            },
            "animal": "fox",
        },
    )
    try:
        monkeypatch.setenv("XDG_RUNTIME_DIR", str(runtime_dir))
        with monkeypatch.context() as no_sockets:
            _forbid_sockets(no_sockets)
            inventory = _client(runtime_dir).inventory()
            entry = inventory["sessions"][0]
            assert entry["status"] == "present"
            assert entry["session"] == "u-тест"
            assert entry["path"] == str(session.directory.absolute())
            assert entry["instanceId"] == "inst-уникод"
            assert entry["title"] == "fox — проект 🚀"
            assert entry["name"] == "имя"
            assert entry["cwd"] == "/tmp/проект"
            assert entry["labels"] == {
                "project": "проект",
                "role": "разработчик",
                "agent": "агент",
            }
            assert entry["animal"] == "fox"
            json.dumps(inventory, ensure_ascii=False, allow_nan=False).encode("utf-8")

            code = cli.main(["inventory"])
            out = capsys.readouterr().out
            assert code == 0
            out.encode("utf-8")
            assert "проект" in out and "🚀" in out
            payload = json.loads(out)
            assert payload["sessions"][0]["title"] == "fox — проект 🚀"
    finally:
        session.close()


def test_pathological_non_utf8_directory_path_is_safe(
    runtime_dir: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    root = runtime_dir / "konsole-agent"
    root.mkdir(mode=0o700)
    os.chmod(root, 0o700)
    raw_name = b"bad-\xff"
    raw_root = os.fsencode(root)
    os.mkdir(os.path.join(raw_root, raw_name))
    try:
        monkeypatch.setenv("XDG_RUNTIME_DIR", str(runtime_dir))
        with monkeypatch.context() as no_sockets:
            _forbid_sockets(no_sockets)
            inventory = _client(runtime_dir).inventory()
            entry = inventory["sessions"][0]
            assert entry["status"] == "stale"
            assert entry["session"] == "bad-\ufffd"
            assert "valid Unicode" in entry["reason"]
            serialized = json.dumps(inventory, ensure_ascii=False, allow_nan=False)
            serialized.encode("utf-8")
            assert "\udcff" not in serialized

            code = cli.main(["inventory"])
            out = capsys.readouterr().out
            assert code == 0
            out.encode("utf-8")
            payload = json.loads(out)
            assert payload["sessions"][0]["status"] == "stale"
    finally:
        os.rmdir(os.path.join(raw_root, raw_name))


@pytest.mark.parametrize("os_errno", [errno.EACCES, errno.EIO, errno.ENOTDIR])
def test_inventory_propagates_root_open_failures(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch, os_errno: int
) -> None:
    session = _session(runtime_dir, "rootfail-a1b2c3d4")
    real_open = os.open
    root_abs = str(session.root)

    def fail_root_open(path: object, flags: int, *args: object, **kwargs: object) -> int:
        name = os.fspath(path)
        if kwargs.get("dir_fd") is None and os.path.abspath(name) == root_abs:
            error_type = PermissionError if os_errno == errno.EACCES else OSError
            raise error_type(os_errno, os.strerror(os_errno))
        return real_open(path, flags, *args, **kwargs)

    try:
        with monkeypatch.context() as race:
            race.setattr(protocol.os, "open", fail_root_open)
            with pytest.raises(AgentSocketError) as failure:
                _client(runtime_dir).inventory()
        assert failure.value.os_errno == os_errno
    finally:
        session.close()


@pytest.mark.parametrize("os_errno", [errno.EACCES, errno.EIO, errno.ENOTDIR])
def test_revalidate_propagates_root_open_failures(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch, os_errno: int
) -> None:
    session = _session(runtime_dir, "revfail-a1b2c3d4")
    real_open = os.open
    root_abs = str(session.root)

    def fail_root_open(path: object, flags: int, *args: object, **kwargs: object) -> int:
        name = os.fspath(path)
        if kwargs.get("dir_fd") is None and os.path.abspath(name) == root_abs:
            error_type = PermissionError if os_errno == errno.EACCES else OSError
            raise error_type(os_errno, os.strerror(os_errno))
        return real_open(path, flags, *args, **kwargs)

    try:
        with monkeypatch.context() as race:
            race.setattr(protocol.os, "open", fail_root_open)
            with pytest.raises(AgentSocketError) as failure:
                _client(runtime_dir).revalidate_path(str(session.directory), "inst-ok")
        assert failure.value.os_errno == os_errno
    finally:
        session.close()


def test_inventory_missing_root_open_race_is_empty_envelope(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = _session(runtime_dir, "enoent-a1b2c3d4")
    real_open = os.open
    root_abs = str(session.root)

    def fail_root_open(path: object, flags: int, *args: object, **kwargs: object) -> int:
        name = os.fspath(path)
        if kwargs.get("dir_fd") is None and os.path.abspath(name) == root_abs:
            raise FileNotFoundError(errno.ENOENT, os.strerror(errno.ENOENT))
        return real_open(path, flags, *args, **kwargs)

    try:
        with monkeypatch.context() as race:
            race.setattr(protocol.os, "open", fail_root_open)
            inventory = _client(runtime_dir).inventory()
        assert inventory["sessions"] == []
    finally:
        session.close()


def test_revalidate_missing_root_returns_stale(tmp_path: Path) -> None:
    root = tmp_path / "missing" / "konsole-agent"
    result = AgentSockets(root=root).revalidate_path(
        str(root / "sess-a1b2c3d4"), "inst-x"
    )
    assert result["valid"] is False
    assert result["status"] == "stale"
    assert "not accessible" in result["reason"]
