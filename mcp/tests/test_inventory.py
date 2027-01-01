# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Read-only metadata-only inventory contract for external consumers (KPLS-60)."""

from __future__ import annotations

import json
import os
import re
import stat
from pathlib import Path

import pytest
from fake_session import FakeSession

from konsole_agent_mcp import cli, protocol
from konsole_agent_mcp.protocol import (
    AgentSockets,
    AgentSocketError,
    INVENTORY_AVAILABILITY_BASIS,
    INVENTORY_VERSION,
    MAX_META_BYTES,
)

GENERATED_AT_RE = re.compile(r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z$")
RECORD_KEYS = {
    "session",
    "path",
    "id",
    "sessionId",
    "instanceId",
    "identity",
    "startedAt",
    "name",
    "title",
    "animal",
    "project",
    "role",
    "agent",
    "model",
    "labels",
    "cwd",
    "columns",
    "rows",
    "shellPid",
    "konsolePid",
    "windowId",
    "bracketedPaste",
    "status",
    "reason",
}


@pytest.fixture
def runtime_dir(tmp_path: Path) -> Path:
    return tmp_path


def _client(runtime_dir: Path) -> AgentSockets:
    return AgentSockets(root=runtime_dir / "konsole-agent")


def _session(runtime_dir: Path, name: str, **meta: object) -> FakeSession:
    values = {
        "id": 7,
        "sessionId": 7,
        "instanceId": "inst-fox",
        "startedAt": "2027-01-01T10:00:00.000Z",
        "name": "work",
        "title": "fox — work : zsh",
        "animal": "fox",
        "labels": {"project": "ai-server", "role": "developer", "agent": "deepseek"},
        "cwd": "/tmp/work",
        "windowId": 3,
        "bracketedPaste": False,
    }
    values.update(meta)
    return FakeSession(runtime_dir, name, meta=values)


def _forbid_sockets(monkeypatch: pytest.MonkeyPatch) -> None:
    def must_not_connect(*_args: object, **_kwargs: object) -> object:
        raise AssertionError("metadata-only inventory must not open a socket")

    monkeypatch.setattr(protocol.FrameConnection, "connect", must_not_connect)
    monkeypatch.setattr(protocol.AgentSockets, "_probe", staticmethod(must_not_connect))
    monkeypatch.setattr(protocol.socket, "socket", must_not_connect)


def _assert_envelope(envelope: dict[str, object]) -> None:
    assert set(envelope) == {
        "inventoryVersion",
        "generatedAt",
        "availabilityBasis",
        "sessions",
    }
    assert envelope["inventoryVersion"] == INVENTORY_VERSION == 1
    assert envelope["availabilityBasis"] == INVENTORY_AVAILABILITY_BASIS == "metadata-only"
    assert isinstance(envelope["generatedAt"], str)
    assert GENERATED_AT_RE.match(envelope["generatedAt"])
    assert isinstance(envelope["sessions"], list)
    for record in envelope["sessions"]:
        assert set(record) == RECORD_KEYS


def test_inventory_animal_on_contract_and_no_socket_connections(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = _session(runtime_dir, "work-a1b2c3d4")
    try:
        _forbid_sockets(monkeypatch)
        inventory = _client(runtime_dir).inventory()
        _assert_envelope(inventory)
        json.dumps(inventory, allow_nan=False)
        entry = inventory["sessions"][0]
        assert entry["session"] == "work-a1b2c3d4"
        assert entry["path"] == str(session.directory.absolute())
        assert entry["instanceId"] == "inst-fox"
        assert entry["identity"] == "inst-fox"
        assert entry["sessionId"] == 7
        assert entry["id"] == 7
        assert entry["startedAt"] == "2027-01-01T10:00:00.000Z"
        assert entry["name"] == "work"
        assert entry["title"] == "fox — work : zsh"
        assert entry["animal"] == "fox"
        assert entry["project"] == "ai-server"
        assert entry["role"] == "developer"
        assert entry["agent"] == "deepseek"
        assert entry["model"] is None
        assert entry["labels"] == {
            "project": "ai-server",
            "role": "developer",
            "agent": "deepseek",
        }
        assert entry["cwd"] == "/tmp/work"
        assert entry["windowId"] == 3
        assert entry["bracketedPaste"] is False
        assert entry["status"] == "present"
        assert entry["reason"] is None
        assert session.in_frames == []
    finally:
        session.close()


def test_inventory_animal_off_manual_rename_and_legacy_unknowns(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    off = _session(runtime_dir, "off-a1b2c3d4", animal=None, title="work : zsh")
    manual = _session(
        runtime_dir,
        "manual-a1b2c3d4",
        animal=None,
        title="custom user label",
        labels={},
        instanceId="inst-manual",
    )
    normalized = _session(
        runtime_dir,
        "normalized-a1b2c3d4",
        animal="  owl  ",
        instanceId="inst-owl",
    )
    bad_animal = _session(
        runtime_dir,
        "bad-animal-a1b2c3d4",
        animal=123,
        title="123 — not an animal field",
        instanceId="inst-bad-animal",
    )
    legacy = FakeSession(
        runtime_dir,
        "legacy-a1b2c3d4",
        meta={
            "id": 2,
            "konsolePid": os.getpid(),
            "title": "fox — inherited-looking legacy title",
            "cwd": "/tmp",
        },
    )
    try:
        _forbid_sockets(monkeypatch)
        by_name = {
            entry["session"]: entry
            for entry in _client(runtime_dir).inventory()["sessions"]
        }
        assert set(by_name) == {
            "off-a1b2c3d4",
            "manual-a1b2c3d4",
            "normalized-a1b2c3d4",
            "bad-animal-a1b2c3d4",
            "legacy-a1b2c3d4",
        }
        assert by_name["off-a1b2c3d4"]["animal"] is None
        assert by_name["manual-a1b2c3d4"]["animal"] is None
        assert by_name["normalized-a1b2c3d4"]["animal"] == "owl"
        assert by_name["bad-animal-a1b2c3d4"]["animal"] is None
        assert by_name["manual-a1b2c3d4"]["project"] is None
        assert by_name["manual-a1b2c3d4"]["agent"] is None
        assert by_name["manual-a1b2c3d4"]["role"] is None
        assert by_name["manual-a1b2c3d4"]["model"] is None
        # Legacy metadata has no animal field; never infer one from the title.
        legacy_entry = by_name["legacy-a1b2c3d4"]
        assert legacy_entry["animal"] is None
        assert legacy_entry["instanceId"] is None
        assert legacy_entry["identity"] == f"legacy-pid:{os.getpid()}"
        assert legacy_entry["project"] is None
        assert legacy_entry["agent"] is None
        assert legacy_entry["role"] is None
        assert legacy_entry["model"] is None
        assert legacy_entry["labels"] == {}
        assert legacy_entry["status"] == "present"
        assert legacy_entry["reason"] is None
        assert all(
            not item.in_frames for item in (off, manual, normalized, bad_animal, legacy)
        )
    finally:
        off.close()
        manual.close()
        normalized.close()
        bad_animal.close()
        legacy.close()


def test_inventory_invalid_missing_oversized_metadata_and_permissions(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    invalid = _session(runtime_dir, "invalid-a1b2c3d4")
    oversized = _session(runtime_dir, "oversized-a1b2c3d4")
    missing = FakeSession(runtime_dir, "missing-a1b2c3d4")
    permission = _session(runtime_dir, "permission-a1b2c3d4")
    try:
        invalid.update_meta()
        (invalid.directory / "meta.json").write_text("{not json")
        oversized_path = oversized.directory / "meta.json"
        oversized_path.write_text('{"padding":"' + ("a" * MAX_META_BYTES) + '"}')
        missing_meta = missing.directory / "meta.json"
        missing_meta.unlink()
        permission_meta = permission.directory / "meta.json"
        os.chmod(permission_meta, 0o000)

        _forbid_sockets(monkeypatch)
        by_name = {
            entry["session"]: entry
            for entry in _client(runtime_dir).inventory()["sessions"]
        }
        assert by_name["invalid-a1b2c3d4"]["status"] == "stale"
        assert "valid JSON" in by_name["invalid-a1b2c3d4"]["reason"]
        assert by_name["oversized-a1b2c3d4"]["status"] == "stale"
        assert "metadata limit" in by_name["oversized-a1b2c3d4"]["reason"]
        assert by_name["missing-a1b2c3d4"]["status"] == "stale"
        assert "meta.json" in by_name["missing-a1b2c3d4"]["reason"]
        if os.geteuid() != 0:
            assert by_name["permission-a1b2c3d4"]["status"] == "stale"
            assert "accessible" in by_name["permission-a1b2c3d4"]["reason"]
        for name in ("invalid-a1b2c3d4", "oversized-a1b2c3d4", "missing-a1b2c3d4"):
            assert by_name[name]["status"] == "stale"
            assert by_name[name]["animal"] is None
            assert by_name[name]["project"] is None
            assert by_name[name]["agent"] is None
            assert by_name[name]["model"] is None
        json.dumps(by_name, allow_nan=False)
    finally:
        try:
            os.chmod(permission.directory / "meta.json", 0o600)
        except OSError:
            pass
        for item in (invalid, oversized, missing, permission):
            item.close()


def test_inventory_symlink_and_permission_entries_are_stale(
    runtime_dir: Path, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    real = _session(runtime_dir, "real-a1b2c3d4")
    outside = tmp_path / "outside"
    outside.mkdir()
    (outside / "placeholder").write_text("x")
    link_dir = runtime_dir / "konsole-agent" / "link-a1b2c3d4"
    link_dir.symlink_to(outside, target_is_directory=True)
    meta_link = _session(runtime_dir, "metalink-a1b2c3d4")
    target_meta = tmp_path / "other-meta.json"
    target_meta.write_text((meta_link.directory / "meta.json").read_text())
    (meta_link.directory / "meta.json").unlink()
    (meta_link.directory / "meta.json").symlink_to(target_meta)
    try:
        _forbid_sockets(monkeypatch)
        by_name = {
            entry["session"]: entry
            for entry in _client(runtime_dir).inventory()["sessions"]
        }
        assert by_name["real-a1b2c3d4"]["status"] == "present"
        assert by_name["link-a1b2c3d4"]["status"] == "stale"
        assert by_name["link-a1b2c3d4"]["reason"].endswith(f"{link_dir} is a symlink")
        assert by_name["link-a1b2c3d4"]["path"] == str(link_dir.absolute())
        assert by_name["metalink-a1b2c3d4"]["status"] == "stale"
        assert by_name["metalink-a1b2c3d4"]["reason"].endswith("meta.json is a symlink")
    finally:
        link_dir.unlink(missing_ok=True)
        real.close()
        meta_link.close()


def test_inventory_wrong_type_and_wrong_owner_are_rejected(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = _session(runtime_dir, "work-a1b2c3d4")
    regular = runtime_dir / "konsole-agent" / "regular-a1b2c3d4"
    regular.write_text("not a directory")
    try:
        _forbid_sockets(monkeypatch)
        client = _client(runtime_dir)
        by_name = {entry["session"]: entry for entry in client.inventory()["sessions"]}
        assert by_name["work-a1b2c3d4"]["status"] == "present"
        assert by_name["regular-a1b2c3d4"]["status"] == "stale"
        assert "not a directory" in by_name["regular-a1b2c3d4"]["reason"]
        assert by_name["regular-a1b2c3d4"]["path"] == str(regular.absolute())

        # Simulate another uid owning the session directory/root.
        real_uid = os.getuid()
        with monkeypatch.context() as wrong_owner:
            wrong_owner.setattr(protocol.os, "getuid", lambda: real_uid + 1)
            with pytest.raises(AgentSocketError) as root_error:
                client.inventory()
            assert root_error.value.code == "forbidden"
            assert "belongs to uid" in root_error.value.message
            record = client._metadata_only_record(session.directory)
            assert record["status"] == "stale"
            assert "belongs to uid" in record["reason"]
    finally:
        regular.unlink(missing_ok=True)
        session.close()


def test_inventory_absent_root_is_an_empty_envelope(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    root = tmp_path / "absent" / "konsole-agent"
    _forbid_sockets(monkeypatch)
    inventory = AgentSockets(root=root).inventory()
    _assert_envelope(inventory)
    assert inventory["sessions"] == []
    assert not root.exists()
    assert not root.parent.exists()


def test_inventory_detects_metadata_change_during_read(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = _session(runtime_dir, "work-a1b2c3d4")
    real_read_meta_at = protocol._read_meta_at
    calls = 0

    def changing_read(directory_fd: int, directory: Path) -> dict[str, object]:
        nonlocal calls
        calls += 1
        meta = real_read_meta_at(directory_fd, directory)
        if calls == 2:
            return {**meta, "instanceId": "inst-reused"}
        return meta

    try:
        _forbid_sockets(monkeypatch)
        monkeypatch.setattr(protocol, "_read_meta_at", changing_read)
        entry = _client(runtime_dir).inventory()["sessions"][0]
        assert calls == 2
        assert entry["status"] == "stale"
        assert "changed while inventory was read" in entry["reason"]
        assert entry["identity"] == "inst-fox"
    finally:
        session.close()


def test_inventory_legacy_null_identity_and_malformed_instance_ids_are_rejected(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    live_pid = os.getpid()
    absent = FakeSession(
        runtime_dir,
        "absent-a1b2c3d4",
        meta={"id": 1, "konsolePid": live_pid, "title": "legacy"},
    )
    explicit_null = _session(
        runtime_dir,
        "null-a1b2c3d4",
        instanceId=None,
        konsolePid=live_pid,
    )
    malformed_values: dict[str, object] = {
        "dict": {"bad": "shape"},
        "list": ["bad"],
        "int": 42,
        "bool": True,
        "empty": "",
        "spaces": "   ",
        "padded": " inst-padded ",
        "control": "inst\nbad",
        "bidi": "inst\u202ebad",
        "long": "x" * (protocol.MAX_INSTANCE_ID_LENGTH + 1),
    }
    malformed = {
        f"{key}-a1b2c3d4": _session(
            runtime_dir,
            f"{key}-a1b2c3d4",
            instanceId=value,
            konsolePid=live_pid,
        )
        for key, value in malformed_values.items()
    }
    try:
        client = _client(runtime_dir)
        with monkeypatch.context() as no_sockets:
            _forbid_sockets(no_sockets)
            by_name = {
                entry["session"]: entry
                for entry in client.inventory()["sessions"]
            }
            assert set(by_name) == {
                "absent-a1b2c3d4",
                "null-a1b2c3d4",
                *malformed,
            }
            for name in ("absent-a1b2c3d4", "null-a1b2c3d4"):
                entry = by_name[name]
                assert entry["status"] == "present"
                assert entry["instanceId"] is None
                assert entry["identity"] == f"legacy-pid:{live_pid}"
                assert entry["reason"] is None
                result = client.revalidate_path(entry["path"], entry["identity"])
                assert result["valid"] is True
                assert result["identityMatches"] is True
                assert result["session"]["identity"] == f"legacy-pid:{live_pid}"

            for name in malformed:
                entry = by_name[name]
                assert entry["status"] == "stale", (name, entry)
                assert entry["instanceId"] is None
                assert entry["identity"] is None
                assert "instanceId" in entry["reason"]
                assert isinstance(entry["path"], str) and Path(entry["path"]).is_absolute()
            bad = by_name["dict-a1b2c3d4"]
            for expected in ("{'bad': 'shape'}", f"legacy-pid:{live_pid}", "inst-x"):
                result = client.revalidate_path(bad["path"], expected)
                assert result["valid"] is False
                assert result["identityMatches"] is False
                assert result["status"] == "stale"
                assert result["session"]["instanceId"] is None
                assert result["session"]["identity"] is None
                assert "instanceId" in result["reason"]
            with pytest.raises(AgentSocketError) as error:
                client.revalidate_path(bad["path"], "")
            assert error.value.code == "bad-request"
            with pytest.raises(AgentSocketError) as resolve_error:
                client.resolve("{'bad': 'shape'}")
            assert resolve_error.value.code == "not-found"

        # Interactive listing must reject the malformed shapes too, not
        # stringify them into an identity.
        listed = {entry["session"]: entry for entry in client.list_sessions()}
        for name in malformed:
            assert listed[name]["stale"] is True
            assert "instanceId" in listed[name]["reason"]
        assert listed["absent-a1b2c3d4"]["live"] is True
        assert listed["absent-a1b2c3d4"]["instanceId"] is None
        assert listed["absent-a1b2c3d4"]["identity"] == f"legacy-pid:{live_pid}"
        assert listed["null-a1b2c3d4"]["live"] is True
        assert listed["null-a1b2c3d4"]["instanceId"] is None
        assert listed["null-a1b2c3d4"]["identity"] == f"legacy-pid:{live_pid}"
    finally:
        absent.close()
        explicit_null.close()
        for item in malformed.values():
            item.close()


def test_read_meta_rejects_fifo_swap_without_blocking(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    if not hasattr(os, "O_NONBLOCK"):
        pytest.skip("O_NONBLOCK is POSIX-specific")
    session = _session(runtime_dir, "fifo-a1b2c3d4")
    meta_path = session.directory / "meta.json"
    real_open = os.open
    swapped = False

    def open_after_fifo_swap(path: object, flags: int, *args: object, **kwargs: object) -> int:
        nonlocal swapped
        if (
            not swapped
            and os.fspath(path) == "meta.json"
            and kwargs.get("dir_fd") is not None
        ):
            swapped = True
            assert flags & os.O_NONBLOCK, flags
            os.unlink(meta_path)
            os.mkfifo(meta_path, 0o600)
        return real_open(path, flags, *args, **kwargs)

    try:
        with monkeypatch.context() as race:
            race.setattr(protocol.os, "open", open_after_fifo_swap)
            with pytest.raises(AgentSocketError) as error:
                protocol._read_meta(session.directory)
        assert swapped
        assert error.value.code == "protocol"
        assert "not a regular file" in error.value.message
    finally:
        session.close()


def test_read_meta_checks_owner_of_opened_file(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = _session(runtime_dir, "owner-a1b2c3d4")
    real_fstat = os.fstat
    foreign_uid = os.getuid() + 1

    class ForeignStat:
        def __init__(self, info: os.stat_result) -> None:
            self.st_mode = info.st_mode
            self.st_size = info.st_size
            self.st_uid = foreign_uid

    def foreign_fstat(descriptor: int) -> os.stat_result | ForeignStat:
        info = real_fstat(descriptor)
        if stat.S_ISREG(info.st_mode):
            return ForeignStat(info)
        return info

    try:
        with monkeypatch.context() as race:
            race.setattr(protocol.os, "fstat", foreign_fstat)
            with pytest.raises(AgentSocketError) as error:
                protocol._read_meta(session.directory)
        assert error.value.code == "forbidden"
        assert "belongs to uid" in error.value.message
    finally:
        session.close()


@pytest.mark.parametrize("stage", ["meta", "socket"])
def test_inventory_child_directory_replaced_by_outside_symlink_is_stale(
    runtime_dir: Path,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    stage: str,
) -> None:
    session = _session(runtime_dir, "swap-a1b2c3d4")
    outside = tmp_path / "outside"
    outside.mkdir()
    outside_meta = {
        "id": 99,
        "sessionId": 99,
        "instanceId": "outside-instance",
        "konsolePid": os.getpid(),
        "title": "outside",
    }
    (outside / "meta.json").write_text(json.dumps(outside_meta))
    os.chmod(outside / "meta.json", 0o600)
    moved = session.directory.with_name("swap-moved")
    swapped = False

    def swap() -> None:
        nonlocal swapped
        if not swapped:
            swapped = True
            session.directory.rename(moved)
            session.directory.symlink_to(outside, target_is_directory=True)

    try:
        _forbid_sockets(monkeypatch)
        if stage == "meta":
            original_read = protocol._read_meta_at

            def read_after_swap(directory_fd: int, directory: Path) -> dict[str, object]:
                swap()
                return original_read(directory_fd, directory)

            monkeypatch.setattr(protocol, "_read_meta_at", read_after_swap)
        else:
            original_socket = protocol._socket_ok_at

            def socket_after_swap(directory_fd: int, channel: str) -> bool:
                swap()
                return original_socket(directory_fd, channel)

            monkeypatch.setattr(protocol, "_socket_ok_at", socket_after_swap)
        record = _client(runtime_dir).inventory()["sessions"][0]
        assert swapped
        assert record["status"] == "stale"
        assert "session directory changed" in record["reason"]
        assert record["identity"] != "outside-instance"
        assert record["session"] == "swap-a1b2c3d4"
        assert session.in_frames == []
    finally:
        if session.directory.is_symlink():
            session.directory.unlink()
        if moved.exists():
            moved.rename(session.directory)
        session.close()


def test_inventory_root_replaced_by_symlink_during_read_is_stale(
    runtime_dir: Path,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    session = _session(runtime_dir, "rootswap-a1b2c3d4")
    outside = tmp_path / "outside-root"
    outside.mkdir()
    moved = session.root.with_name("konsole-agent-moved")
    swapped = False
    original_read = protocol._read_meta_at

    def read_after_root_swap(directory_fd: int, directory: Path) -> dict[str, object]:
        nonlocal swapped
        if not swapped:
            swapped = True
            session.root.rename(moved)
            session.root.symlink_to(outside, target_is_directory=True)
        return original_read(directory_fd, directory)

    try:
        _forbid_sockets(monkeypatch)
        monkeypatch.setattr(protocol, "_read_meta_at", read_after_root_swap)
        record = _client(runtime_dir).inventory()["sessions"][0]
        assert swapped
        assert record["status"] == "stale"
        assert "runtime root changed" in record["reason"]
    finally:
        if session.root.is_symlink():
            session.root.unlink()
        if moved.exists():
            moved.rename(session.root)
        session.close()


def test_inventory_rejects_symlink_root_without_following(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = _session(runtime_dir, "rs-a1b2c3d4")
    real_root = runtime_dir / "real-konsole-agent"
    try:
        session.root.rename(real_root)
        session.root.symlink_to(real_root, target_is_directory=True)
        _forbid_sockets(monkeypatch)
        with pytest.raises(AgentSocketError) as error:
            _client(runtime_dir).inventory()
        assert error.value.code == "forbidden"
        assert "symlink" in error.value.message
    finally:
        if session.root.is_symlink():
            session.root.unlink()
        if real_root.exists():
            real_root.rename(session.root)
        session.close()


def test_revalidate_path_rejects_child_symlink_swap(
    runtime_dir: Path,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    session = _session(runtime_dir, "rs2-a1b2c3d4")
    outside = tmp_path / "outside-revalidate"
    outside.mkdir()
    moved = session.directory.with_name("revalidate-swap-moved")
    swapped = False
    original_socket = protocol._socket_ok_at

    def socket_after_swap(directory_fd: int, channel: str) -> bool:
        nonlocal swapped
        if not swapped:
            swapped = True
            session.directory.rename(moved)
            session.directory.symlink_to(outside, target_is_directory=True)
        return original_socket(directory_fd, channel)

    try:
        _forbid_sockets(monkeypatch)
        monkeypatch.setattr(protocol, "_socket_ok_at", socket_after_swap)
        result = _client(runtime_dir).revalidate_path(
            str(session.directory), "inst-fox"
        )
        assert swapped
        assert result["valid"] is False
        assert result["status"] == "stale"
        assert "session directory changed" in result["reason"]
        assert result["session"]["identity"] == "inst-fox"
    finally:
        if session.directory.is_symlink():
            session.directory.unlink()
        if moved.exists():
            moved.rename(session.directory)
        session.close()


def test_resolve_validates_instance_id_on_all_lookup_paths(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    malformed = FakeSession(
        runtime_dir,
        "bad-a1b2c3d4",
        meta={
            "id": "bad-id",
            "sessionId": 7,
            "instanceId": {"bad": "shape"},
            "name": "bad-name",
            "konsolePid": os.getpid(),
        },
    )
    legacy = FakeSession(
        runtime_dir,
        "legacy-a1b2c3d4",
        meta={
            "id": 8,
            "sessionId": 8,
            "instanceId": None,
            "name": "legacy-name",
            "konsolePid": os.getpid(),
        },
    )
    client = _client(runtime_dir)
    try:
        _forbid_sockets(monkeypatch)
        for lookup in ("bad-a1b2c3d4", str(malformed.directory)):
            with pytest.raises(AgentSocketError) as error:
                client.resolve(lookup)
            assert error.value.code == "protocol", lookup
            assert "instanceId" in error.value.message
        for lookup in ("bad-id", "bad-name", "{'bad': 'shape'}"):
            with pytest.raises(AgentSocketError) as error:
                client.resolve(lookup)
            assert error.value.code == "not-found", lookup
        direct = protocol.Session(
            name="bad-a1b2c3d4",
            directory=malformed.directory,
            meta={"instanceId": {"bad": "shape"}, "konsolePid": os.getpid()},
        )
        with pytest.raises(AgentSocketError) as identity_error:
            _ = direct.identity
        assert identity_error.value.code == "protocol"
        with pytest.raises(AgentSocketError) as instance_error:
            _ = direct.instance_id
        assert instance_error.value.code == "protocol"

        # Explicit null/absent instanceId remains legacy metadata.
        resolved_dir = client.resolve("legacy-a1b2c3d4")
        assert resolved_dir.instance_id is None
        assert resolved_dir.identity == f"legacy-pid:{os.getpid()}"
        resolved_path = client.resolve(str(legacy.directory))
        assert resolved_path.identity == f"legacy-pid:{os.getpid()}"
        resolved_name = client.resolve("legacy-name")
        assert resolved_name.name == "legacy-a1b2c3d4"
    finally:
        malformed.close()
        legacy.close()


def test_inventory_dead_pid_missing_socket_and_reused_identity_revalidation(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    dead = _session(runtime_dir, "dead-a1b2c3d4", konsolePid=2**31 - 1)
    missing_socket = _session(runtime_dir, "socket-a1b2c3d4")
    reused = _session(runtime_dir, "reuse-a1b2c3d4", instanceId="inst-old")
    try:
        (missing_socket.directory / "out").unlink()
        _forbid_sockets(monkeypatch)
        client = _client(runtime_dir)
        by_name = {entry["session"]: entry for entry in client.inventory()["sessions"]}
        assert by_name["dead-a1b2c3d4"]["status"] == "stale"
        assert "process is not running" in by_name["dead-a1b2c3d4"]["reason"]
        assert by_name["socket-a1b2c3d4"]["status"] == "stale"
        assert "out socket is missing" in by_name["socket-a1b2c3d4"]["reason"]

        old = by_name["reuse-a1b2c3d4"]
        assert old["status"] == "present" and old["identity"] == "inst-old"
        valid = client.revalidate_path(old["path"], old["identity"])
        assert valid["inventoryVersion"] == 1
        assert valid["availabilityBasis"] == "metadata-only"
        assert GENERATED_AT_RE.match(valid["generatedAt"])
        assert valid["valid"] is True
        assert valid["identityMatches"] is True
        assert valid["status"] == "present"
        assert valid["reason"] is None
        assert valid["session"]["identity"] == "inst-old"

        reused.update_meta(instanceId="inst-new")
        replaced = client.revalidate_path(old["path"], "inst-old")
        assert replaced["valid"] is False
        assert replaced["identityMatches"] is False
        assert replaced["status"] == "stale"
        assert "inst-old" in replaced["reason"] and "inst-new" in replaced["reason"]
        assert replaced["session"]["identity"] == "inst-new"
        current = client.revalidate_path(old["path"], "inst-new")
        assert current["valid"] is True and current["session"]["identity"] == "inst-new"

        missing = client.revalidate_path(str(runtime_dir / "konsole-agent" / "gone-a1b2c3d4"), "inst-x")
        assert missing["valid"] is False and missing["status"] == "stale"
        with pytest.raises(AgentSocketError) as error:
            client.revalidate_path(str(Path("/tmp/outside-revalidate")), "x")
        assert error.value.code == "forbidden"
        for bad_path in (
            "relative-session",
            old["path"] + "/",
            str(runtime_dir / "konsole-agent" / ".." / "konsole-agent" / "reuse-a1b2c3d4"),
            str(runtime_dir / "konsole-agent" / ".hidden"),
        ):
            with pytest.raises(AgentSocketError) as bad:
                client.revalidate_path(bad_path, "inst-old")
            assert bad.value.code == "forbidden", bad_path
        with pytest.raises(AgentSocketError) as empty_identity:
            client.revalidate_path(old["path"], "")
        assert empty_identity.value.code == "bad-request"
    finally:
        dead.close()
        missing_socket.close()
        reused.close()


def test_cli_inventory_revalidate_and_list_compatibility(
    runtime_dir: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    session = _session(runtime_dir, "work-a1b2c3d4")
    try:
        monkeypatch.setenv("XDG_RUNTIME_DIR", str(runtime_dir))
        with monkeypatch.context() as no_sockets:
            _forbid_sockets(no_sockets)

            code = cli.main(["inventory"])
            plain = capsys.readouterr().out
            inventory = json.loads(plain)
            assert code == 0
            assert inventory["inventoryVersion"] == 1
            assert inventory["availabilityBasis"] == "metadata-only"
            entry = inventory["sessions"][0]
            assert entry["animal"] == "fox"
            assert entry["path"] == str(session.directory.absolute())
            assert entry["project"] == "ai-server" and entry["agent"] == "deepseek"

            code = cli.main(
                ["revalidate", "--path", entry["path"], "--identity", entry["identity"]]
            )
            result = json.loads(capsys.readouterr().out)
            assert code == 0 and result["valid"] is True

            session.update_meta(instanceId="inst-replaced")
            code = cli.main(
                ["revalidate", "--path", entry["path"], "--identity", "inst-fox"]
            )
            result = json.loads(capsys.readouterr().out)
            assert code == 1 and result["valid"] is False and result["status"] == "stale"

        # Existing list output stays additive: old fields remain, path/animal are added.
        code = cli.main(["list"])
        listed = json.loads(capsys.readouterr().out)
        assert code == 0
        assert listed[0]["session"] == "work-a1b2c3d4"
        assert listed[0]["live"] is True
        assert listed[0]["path"] == str(session.directory.absolute())
        assert listed[0]["animal"] == "fox"
        code = cli.main(["resolve", "--project", "ai-server", "--role", "developer"])
        resolved = json.loads(capsys.readouterr().out)
        assert code == 0
        assert resolved["animal"] == "fox"
        assert {
            "session",
            "stale",
            "labels",
            "id",
            "sessionId",
            "instanceId",
            "startedAt",
            "name",
            "identity",
            "title",
            "cwd",
            "columns",
            "rows",
            "shellPid",
            "konsolePid",
            "windowId",
            "bracketedPaste",
            "framing",
            "docs",
            "in",
            "live",
        } <= set(listed[0])
    finally:
        session.close()


def test_committed_inventory_example_matches_contract() -> None:
    example_path = (
        Path(__file__).resolve().parents[2] / "docs" / "examples" / "session-inventory.json"
    )
    example = json.loads(example_path.read_text())
    _assert_envelope(example)
    assert [entry["status"] for entry in example["sessions"]] == ["present", "stale"]
    assert all(entry["model"] is None for entry in example["sessions"])
    assert example["sessions"][0]["animal"] == "fox"
    assert example["sessions"][0]["reason"] is None
    assert "not running" in example["sessions"][1]["reason"]
    assert example["sessions"][1]["animal"] is None
