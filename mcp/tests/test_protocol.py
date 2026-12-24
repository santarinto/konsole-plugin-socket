# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
from __future__ import annotations

import json
import os
import shutil
import socket
import subprocess
import threading
import time
from pathlib import Path
from typing import Any

import pytest

from konsole_agent_mcp.protocol import (
    MAX_RESPONSE_CHARS,
    AgentSocketError,
    AgentSockets,
    FrameConnection,
)

from fake_session import FakeSession, snapshot_frame


@pytest.fixture
def runtime_dir(tmp_path: Path) -> Path:
    return tmp_path


@pytest.fixture
def fake(runtime_dir: Path):
    session = FakeSession(runtime_dir)
    yield session
    session.close()


@pytest.fixture
def client(runtime_dir: Path) -> AgentSockets:
    return AgentSockets(root=runtime_dir / "konsole-agent")


def test_list_sessions_live_and_stale(client: AgentSockets, fake: FakeSession, runtime_dir: Path) -> None:
    stale = runtime_dir / "konsole-agent" / "2"
    stale.mkdir()
    dead = FakeSession(runtime_dir, "3", meta={"konsolePid": 2**31 - 1})
    try:
        sessions = client.list_sessions()
        by_name = {entry["session"]: entry for entry in sessions}
        assert by_name["1"]["live"] is True
        assert by_name["1"]["stale"] is False
        assert by_name["1"]["title"] == "fake shell"
        assert by_name["1"]["columns"] == 80
        assert by_name["2"]["stale"] is True
        assert "meta.json" in by_name["2"]["reason"]
        assert by_name["3"]["stale"] is True
        assert "Konsole process" in by_name["3"]["reason"]
    finally:
        dead.close()


def test_read_screen(client: AgentSockets, fake: FakeSession) -> None:
    fake.snapshot = snapshot_frame(["one", "two"], columns=20, rows=2, buffer="primary")
    result = client.read_screen("1")
    assert result["columns"] == 20
    assert result["rows"] == 2
    assert result["lines"] == ["one", "two"]
    assert result["cursor"] == {"row": 1, "column": 0}


def test_read_screen_prefers_snapshot_bracketed_paste(client: AgentSockets, fake: FakeSession) -> None:
    fake.update_meta(bracketedPaste=True)
    fake.snapshot = snapshot_frame(["$ "], rows=1, bracketedPaste=False)
    assert client.read_screen("1")["bracketedPaste"] is False


def test_read_screen_truncates(client: AgentSockets, fake: FakeSession) -> None:
    fake.snapshot = snapshot_frame(["x" * (MAX_RESPONSE_CHARS + 50)], rows=1)
    result = client.read_screen("1")
    assert result["truncated"] is True
    assert "truncated" in result["lines"][-1]


def enable_ok(fake: FakeSession) -> None:
    fake.ack = True
    fake.update_meta(**{"in": {"hints": ["with id the reply is {type:ok,id}"]}})


def enable_submit(fake: FakeSession, *, ack: bool = True) -> None:
    fake.ack = ack
    hints = ["A text frame with {submit:true} inserts the text and presses Enter as one atomic unit."]
    if ack:
        hints.append("with id the reply is {type:ok,id}")
    fake.update_meta(**{"in": {"hints": hints}})


def test_send_text_and_key_use_ok(client: AgentSockets, fake: FakeSession) -> None:
    enable_ok(fake)
    client.send_text("1", "hello", enter=True)
    client.send_key("1", "escape")
    assert fake.wait_in(lambda frames: len(frames) >= 3)
    assert [frame["type"] for frame in fake.in_frames] == ["text", "key", "key"]
    assert all(isinstance(frame.get("id"), str) for frame in fake.in_frames)
    assert not any(frame["type"] == "snapshot" for frame in fake.in_frames)


def test_protocol_metadata_is_exposed(client: AgentSockets, fake: FakeSession) -> None:
    hints = ["Send Enter separately", "with id the reply is {type:ok,id}"]
    docs = {"readme": "/tmp/README.md", "url": "https://example.test/README.md"}
    fake.update_meta(framing="ndjson", docs=docs, bracketedPaste=True, **{"in": {"hints": hints}})
    listed = {entry["session"]: entry for entry in client.list_sessions()}["1"]
    assert listed["framing"] == "ndjson"
    assert listed["docs"] == docs
    assert listed["in"]["hints"] == hints
    assert listed["bracketedPaste"] is True
    screen = client.read_screen("1")
    assert screen["framing"] == "ndjson"
    assert screen["docs"] == docs
    assert screen["in"]["hints"] == hints
    assert screen["bracketedPaste"] is True


def test_send_text_multiline_is_one_frame(client: AgentSockets, fake: FakeSession) -> None:
    result = client.send_text("1", "echo one\necho two")
    assert result["enter"] is False
    assert result["multiline"] is True
    assert result["lines"] == 2
    assert fake.wait_in(lambda frames: any(frame.get("type") == "snapshot" for frame in frames))
    texts = [frame for frame in fake.in_frames if frame.get("type") == "text"]
    assert texts == [{"type": "text", "text": "echo one\necho two"}]


def test_send_text_crlf_normalized(client: AgentSockets, fake: FakeSession) -> None:
    client.send_text("1", "a\r\nb\rc")
    assert fake.wait_in(lambda frames: any(frame.get("type") == "snapshot" for frame in frames))
    texts = [frame for frame in fake.in_frames if frame.get("type") == "text"]
    assert texts == [{"type": "text", "text": "a\nb\nc"}]


def test_send_text_trailing_newline_is_content(client: AgentSockets, fake: FakeSession) -> None:
    result = client.send_text("1", "a\nb\n", enter=False)
    assert result["enter"] is False
    assert fake.wait_in(lambda frames: any(frame.get("type") == "snapshot" for frame in frames))
    texts = [frame for frame in fake.in_frames if frame.get("type") == "text"]
    assert texts == [{"type": "text", "text": "a\nb\n"}]


def test_send_text_enter_falls_back_without_submit_support(client: AgentSockets, fake: FakeSession) -> None:
    # The default fake advertises neither ok nor {submit:true}: an old plugin
    # keeps the two-frame path, text first and Enter only after the barrier.
    result = client.send_text("1", "a\nb", enter=True)
    assert result["enter"] is True
    assert fake.wait_in(lambda frames: len(frames) >= 3)
    assert fake.in_frames[0] == {"type": "text", "text": "a\nb"}
    # The snapshot round-trip comes between the text and Enter.
    assert fake.in_frames[1]["type"] == "snapshot"
    assert fake.in_frames[1]["id"].startswith("ack-")
    assert fake.in_frames[2] == {"type": "key", "key": "enter"}


def test_send_text_enter_is_atomic_with_ok(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake)
    result = client.send_text("1", "a\nb", enter=True)
    assert result["enter"] is True
    assert fake.wait_in(lambda frames: len(frames) >= 1)
    assert len(fake.in_frames) == 1
    frame = fake.in_frames[0]
    assert frame["type"] == "text"
    assert frame["text"] == "a\nb"
    assert frame["submit"] is True
    assert isinstance(frame.get("id"), str)


def test_send_text_enter_atomic_barrier_without_ok(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake, ack=False)
    client.send_text("1", "hello", enter=True)
    assert fake.wait_in(lambda frames: len(frames) >= 2)
    assert fake.in_frames[0] == {"type": "text", "text": "hello", "submit": True}
    assert fake.in_frames[1]["type"] == "snapshot"
    assert not any(frame.get("type") == "key" for frame in fake.in_frames)


def test_send_text_enter_only_atomic(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake)
    client.send_text("1", "", enter=True)
    assert fake.wait_in(lambda frames: len(frames) >= 1)
    assert len(fake.in_frames) == 1
    frame = fake.in_frames[0]
    assert frame["type"] == "text"
    assert frame["text"] == ""
    assert frame["submit"] is True


def test_send_text_enter_only_atomic_barrier_without_ok(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake, ack=False)
    client.send_text("1", "", enter=True)
    assert fake.wait_in(lambda frames: len(frames) >= 2)
    assert fake.in_frames[0] == {"type": "text", "text": "", "submit": True}
    assert fake.in_frames[1]["type"] == "snapshot"
    assert not any(frame.get("type") == "key" for frame in fake.in_frames)


def test_send_text_atomic_barrier_refusal_sends_no_enter(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake, ack=False)
    fake.frame_errors["text"] = "paste-unavailable"
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "line one\nline two", enter=True)
    assert error.value.code == "paste-unavailable"
    assert fake.wait_in(lambda frames: len(frames) >= 2)
    assert [frame.get("type") for frame in fake.in_frames] == ["text", "snapshot"]
    assert fake.in_frames[0].get("submit") is True
    assert not any(frame.get("key") == "enter" for frame in fake.in_frames)


def test_send_text_without_enter_never_sends_submit(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake, ack=False)
    client.send_text("1", "hello", enter=False)
    assert fake.wait_in(lambda frames: len(frames) >= 2)
    texts = [frame for frame in fake.in_frames if frame.get("type") == "text"]
    assert texts == [{"type": "text", "text": "hello"}]
    assert "submit" not in texts[0]


def test_send_text_atomic_refusal_sends_no_enter(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake)
    fake.frame_errors["text"] = "paste-unavailable"
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "line one\nline two", enter=True)
    assert error.value.code == "paste-unavailable"
    assert fake.wait_in(lambda frames: len(frames) >= 1)
    assert [frame.get("type") for frame in fake.in_frames] == ["text"]
    assert fake.in_frames[0].get("submit") is True


def test_send_text_enter_only_keeps_old_behavior(client: AgentSockets, fake: FakeSession) -> None:
    client.send_text("1", "", enter=True)
    assert fake.wait_in(lambda frames: len(frames) >= 1)
    assert fake.in_frames == [{"type": "key", "key": "enter"}]


def test_send_text_does_not_press_enter_after_refusal(client: AgentSockets, fake: FakeSession) -> None:
    fake.error_frames.append("paste-unavailable")
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "line one\nline two", enter=True)
    assert error.value.code == "paste-unavailable"
    # The snapshot round-trip was sent, but the error came first and Enter never did.
    assert fake.wait_in(lambda frames: any(frame.get("type") == "snapshot" for frame in frames))
    assert [frame.get("type") for frame in fake.in_frames] == ["text", "snapshot"]
    assert not any(frame.get("key") == "enter" for frame in fake.in_frames)


def test_send_text_reports_late_refusal_without_enter(client: AgentSockets, fake: FakeSession) -> None:
    # The refusal arrives after the old 0.15 s grace: without the acknowledgement
    # barrier send_text(enter=False) would have returned success.
    fake.frame_errors["text"] = "paste-unavailable"
    fake.frame_delays["text"] = 0.3
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "hello")
    assert error.value.code == "paste-unavailable"


def test_send_text_allows_paste_terminator(client: AgentSockets, fake: FakeSession) -> None:
    # The client only validates: the terminator is not a control-character
    # error, and the plugin strips it before delivery (covered by the C++ tests).
    client.send_text("1", "safe\x1b[201~evil")
    assert fake.wait_in(lambda frames: any(frame.get("type") == "snapshot" for frame in frames))
    texts = [frame for frame in fake.in_frames if frame.get("type") == "text"]
    assert texts == [{"type": "text", "text": "safe\x1b[201~evil"}]


def test_send_text_validation_strips_nested_terminator(client: AgentSockets, fake: FakeSession) -> None:
    # Removing the inner terminator joins its neighbours into a new one; the
    # plugin accepts this text as "ab", so the MCP check must accept it too.
    client.send_text("1", "a\x1b[20\x1b[201~1~b")
    assert fake.wait_in(lambda frames: any(frame.get("type") == "snapshot" for frame in frames))
    # The transmitted text is unchanged.
    texts = [frame for frame in fake.in_frames if frame.get("type") == "text"]
    assert texts == [{"type": "text", "text": "a\x1b[20\x1b[201~1~b"}]


def test_send_text_validation_still_rejects_other_controls(client: AgentSockets, fake: FakeSession) -> None:
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "a\x1b[20\x1b[201~1~\tb")
    assert error.value.code == "bad-request"
    assert fake.in_frames == []


def test_send_text_rejects_control_characters(client: AgentSockets, fake: FakeSession) -> None:
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "a\tb")
    assert error.value.code == "bad-request"
    assert fake.in_frames == []


def test_send_key_known_and_unknown(client: AgentSockets, fake: FakeSession) -> None:
    client.send_key("1", "ctrl-c")
    assert fake.wait_in(lambda frames: frames == [{"type": "key", "key": "ctrl-c"}])
    with pytest.raises(AgentSocketError) as error:
        client.send_key("1", "f13")
    assert error.value.code == "unknown-key"


def test_busy_in_socket(runtime_dir: Path) -> None:
    session = FakeSession(runtime_dir, busy=True)
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        with pytest.raises(AgentSocketError) as error:
            client.send_text("1", "hello")
        assert error.value.code == "busy"
    finally:
        session.close()


def _serve_then_signal(
    path: Path,
    payload: bytes | None,
    listening: threading.Event,
    closed: threading.Event,
) -> None:
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    server.bind(str(path))
    server.listen(1)
    server.settimeout(2)
    listening.set()
    try:
        connection, _ = server.accept()
        try:
            if payload is not None:
                connection.sendall(payload)
        finally:
            connection.close()
            closed.set()
    finally:
        server.close()


def test_failed_write_reports_pending_busy(tmp_path: Path) -> None:
    # The plugin writes busy and closes without reading. The client's write
    # then fails with EPIPE while that frame is already queued. It must surface
    # busy, not closed, or the retry guard never runs.
    path = tmp_path / "in"
    listening = threading.Event()
    closed = threading.Event()
    thread = threading.Thread(
        target=_serve_then_signal,
        args=(path, b'{"type":"error","code":"busy"}\n', listening, closed),
    )
    thread.start()
    assert listening.wait(2)
    connection = FrameConnection(path)
    try:
        connection.connect()
        assert closed.wait(2)
        with pytest.raises(AgentSocketError) as error:
            connection.send({"type": "text", "text": "hello"})
        assert error.value.code == "busy"
    finally:
        connection.close()
        thread.join(timeout=2)


def test_failed_write_without_busy_stays_closed(tmp_path: Path) -> None:
    path = tmp_path / "in"
    listening = threading.Event()
    closed = threading.Event()
    thread = threading.Thread(target=_serve_then_signal, args=(path, None, listening, closed))
    thread.start()
    assert listening.wait(2)
    connection = FrameConnection(path)
    try:
        connection.connect()
        assert closed.wait(2)
        with pytest.raises(AgentSocketError) as error:
            connection.send({"type": "text", "text": "hello"})
        assert error.value.code == "closed"
    finally:
        connection.close()
        thread.join(timeout=2)


def test_closed_write_is_not_retried(client: AgentSockets, fake: FakeSession, monkeypatch: pytest.MonkeyPatch) -> None:
    calls = 0

    def fail_closed(self, frame):
        nonlocal calls
        calls += 1
        raise AgentSocketError("closed", "peer closed the socket")

    monkeypatch.setattr(FrameConnection, "send", fail_closed)
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "hello")
    assert error.value.code == "closed"
    assert calls == 1


def test_transient_busy_is_retried(client: AgentSockets, fake: FakeSession) -> None:
    fake.busy_errors = 2
    result = client.send_text("1", "hello")
    assert result["session"] == "1"
    assert [frame["type"] for frame in fake.in_frames] == ["text", "snapshot"]


def test_bad_request_from_plugin(client: AgentSockets, fake: FakeSession) -> None:
    fake.error_frames.append("bad-request")
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "hello")
    assert error.value.code == "bad-request"


def test_paste_unavailable_from_plugin(client: AgentSockets, fake: FakeSession) -> None:
    fake.error_frames.append("paste-unavailable")
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "line one\nline two")
    assert error.value.code == "paste-unavailable"
    assert "bracketed paste" in error.value.message


def _start_feed(function):
    errors: list[BaseException] = []

    def run() -> None:
        try:
            function()
        except BaseException as error:  # noqa: BLE001 - re-raised in the test thread
            errors.append(error)

    thread = threading.Thread(target=run)
    thread.start()
    return thread, errors


def _join_feed(thread: threading.Thread, errors: list[BaseException]) -> None:
    thread.join(timeout=5)
    if errors:
        raise errors[0]


def test_run_command_event(client: AgentSockets, fake: FakeSession) -> None:
    def feed() -> None:
        assert fake.wait_in(lambda frames: any(frame.get("type") == "text" for frame in frames))
        fake.push_out(
            {
                "type": "lines",
                "epoch": 1,
                "lines": [{"index": 100, "text": "hello", "wrapped": False}],
            }
        )
        fake.push_out(
            {
                "type": "command",
                "source": "osc133",
                "event": "finished",
                "commandId": 7,
                "status": "unknown",
                "exitCode": None,
            }
        )

    thread, errors = _start_feed(feed)
    result = client.run_command("1", "echo hello", timeout_s=5)
    _join_feed(thread, errors)
    assert result["completion"] == "event"
    assert result["output"] == "hello"
    assert result["commandId"] == 7
    assert any(frame.get("type") == "lines" for frame in fake.in_frames)


def test_run_command_uses_ok(client: AgentSockets, fake: FakeSession) -> None:
    enable_ok(fake)

    def feed() -> None:
        assert fake.wait_in(lambda frames: any(frame.get("type") == "key" for frame in frames))
        fake.push_out(
            {
                "type": "command",
                "source": "osc133",
                "event": "finished",
                "commandId": 8,
                "status": "unknown",
                "exitCode": None,
            }
        )

    thread, errors = _start_feed(feed)
    result = client.run_command("1", "echo hello", timeout_s=5)
    _join_feed(thread, errors)
    assert result["completion"] == "event"
    assert fake.wait_in(lambda frames: len(frames) >= 4 and frames[-1] == {"type": "lines", "enabled": False})
    kinds = [frame["type"] for frame in fake.in_frames]
    assert kinds == ["lines", "text", "key", "lines"]
    assert "id" in fake.in_frames[1] and "id" in fake.in_frames[2]


def test_run_command_uses_atomic_submit(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake)

    def feed() -> None:
        assert fake.wait_in(lambda frames: any(frame.get("submit") for frame in frames))
        fake.push_out(
            {
                "type": "command",
                "source": "osc133",
                "event": "finished",
                "commandId": 8,
                "status": "unknown",
                "exitCode": None,
            }
        )

    thread, errors = _start_feed(feed)
    result = client.run_command("1", "echo hello", timeout_s=5)
    _join_feed(thread, errors)
    assert result["completion"] == "event"
    assert fake.wait_in(lambda frames: len(frames) >= 3 and frames[-1] == {"type": "lines", "enabled": False})
    kinds = [frame["type"] for frame in fake.in_frames]
    assert kinds == ["lines", "text", "lines"]
    text_frame = fake.in_frames[1]
    assert text_frame["text"] == "echo hello"
    assert text_frame["submit"] is True
    assert isinstance(text_frame.get("id"), str)


def test_run_command_uses_atomic_submit_without_ok(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake, ack=False)

    def feed() -> None:
        assert fake.wait_in(lambda frames: any(frame.get("submit") for frame in frames))
        fake.push_out(
            {
                "type": "command",
                "source": "osc133",
                "event": "finished",
                "commandId": 8,
                "status": "unknown",
                "exitCode": None,
            }
        )

    thread, errors = _start_feed(feed)
    result = client.run_command("1", "echo hello", timeout_s=5)
    _join_feed(thread, errors)
    assert result["completion"] == "event"
    assert fake.wait_in(lambda frames: len(frames) >= 3 and frames[-1] == {"type": "lines", "enabled": False})
    kinds = [frame["type"] for frame in fake.in_frames]
    assert kinds == ["lines", "text", "snapshot", "lines"]
    text_frame = fake.in_frames[1]
    assert text_frame == {"type": "text", "text": "echo hello", "submit": True}


def test_run_command_atomic_expired_deadline_sends_nothing(client: AgentSockets, fake: FakeSession) -> None:
    # The lines reply is delayed past the caller deadline (0.2s); the atomic
    # branch must then refuse before sending, not submit and time out after.
    enable_submit(fake)
    fake.frame_delays["lines"] = 0.4
    with pytest.raises(AgentSocketError) as error:
        client.run_command("1", "echo hello", timeout_s=0.2)
    assert error.value.code == "timeout"
    assert "deadline expired" in error.value.message
    assert fake.wait_in(lambda frames: len(frames) >= 2)
    assert not any(frame.get("type") == "text" for frame in fake.in_frames)
    assert not any(frame.get("key") == "enter" for frame in fake.in_frames)


def test_run_command_atomic_refusal_sends_no_enter(client: AgentSockets, fake: FakeSession) -> None:
    enable_submit(fake)
    fake.frame_errors["text"] = "paste-unavailable"
    with pytest.raises(AgentSocketError) as error:
        client.run_command("1", "line one\nline two", timeout_s=5)
    assert error.value.code == "paste-unavailable"
    assert fake.wait_in(lambda frames: any(frame.get("type") == "text" for frame in frames))
    assert fake.in_frames[1].get("submit") is True
    assert not any(frame.get("key") == "enter" for frame in fake.in_frames)


def test_run_command_ignores_stale_silence(client: AgentSockets, fake: FakeSession) -> None:
    def feed() -> None:
        assert fake.wait_in(lambda frames: any(frame.get("type") == "text" for frame in frames))
        fake.push_out(
            {"type": "command", "source": "silence", "event": "silence", "commandId": 0, "status": "unknown", "exitCode": None}
        )
        fake.push_out(
            {
                "type": "command",
                "source": "osc133",
                "event": "finished",
                "commandId": 8,
                "status": "unknown",
                "exitCode": None,
            }
        )

    thread, errors = _start_feed(feed)
    result = client.run_command("1", "true", timeout_s=5)
    _join_feed(thread, errors)
    assert result["completion"] == "event"
    assert result["commandId"] == 8


def test_run_command_normalizes_crlf(client: AgentSockets, fake: FakeSession) -> None:
    def feed() -> None:
        assert fake.wait_in(lambda frames: any(frame.get("type") == "text" for frame in frames))
        fake.push_out(
            {
                "type": "command",
                "source": "osc133",
                "event": "finished",
                "commandId": 9,
                "status": "unknown",
                "exitCode": None,
            }
        )

    thread, errors = _start_feed(feed)
    client.run_command("1", "echo ok\r\n", timeout_s=5)
    _join_feed(thread, errors)
    texts = [frame for frame in fake.in_frames if frame.get("type") == "text"]
    assert texts == [{"type": "text", "text": "echo ok"}]


def test_run_command_does_not_press_enter_after_refusal(client: AgentSockets, fake: FakeSession) -> None:
    # The lines request must succeed; the refusal comes on the text frame.
    fake.frame_errors["text"] = "paste-unavailable"
    with pytest.raises(AgentSocketError) as error:
        client.run_command("1", "line one\nline two", timeout_s=5)
    assert error.value.code == "paste-unavailable"
    assert fake.wait_in(lambda frames: any(frame.get("type") == "snapshot" for frame in frames))
    kinds = [frame.get("type") for frame in fake.in_frames]
    assert kinds[:3] == ["lines", "text", "snapshot"], kinds
    assert not any(frame.get("key") == "enter" for frame in fake.in_frames)


def test_run_command_respects_timeout_with_silent_peer(client: AgentSockets, fake: FakeSession) -> None:
    fake.silent.add("snapshot")
    started = time.monotonic()
    with pytest.raises(AgentSocketError) as error:
        client.run_command("1", "echo one", timeout_s=1)
    elapsed = time.monotonic() - started
    assert error.value.code == "timeout"
    assert "did not confirm the text" in error.value.message
    assert elapsed < 2.5, elapsed
    assert not any(frame.get("key") == "enter" for frame in fake.in_frames)


def test_send_text_respects_ack_timeout_with_silent_peer(
    client: AgentSockets, fake: FakeSession, monkeypatch: pytest.MonkeyPatch
) -> None:
    import konsole_agent_mcp.protocol as protocol_module

    monkeypatch.setattr(protocol_module, "ACK_TIMEOUT", 0.2)
    fake.silent.add("snapshot")
    started = time.monotonic()
    with pytest.raises(AgentSocketError) as error:
        client.send_text("1", "hello", enter=True)
    elapsed = time.monotonic() - started
    assert error.value.code == "timeout"
    assert elapsed < 1.5, elapsed
    assert not any(frame.get("key") == "enter" for frame in fake.in_frames)


def test_run_command_silence(client: AgentSockets, fake: FakeSession) -> None:
    started = time.monotonic()
    result = client.run_command("1", "true", timeout_s=5)
    assert result["completion"] == "silence"
    assert result["silence_source"] == "local"
    assert time.monotonic() - started < 5


def test_wait_for_pattern(client: AgentSockets, fake: FakeSession) -> None:
    def feed() -> None:
        time.sleep(0.1)
        fake.push_out({"type": "update", "columns": 80, "rows": 2, "lines": ["ready> "], "cursor": None})

    thread, errors = _start_feed(feed)
    result = client.wait_for("1", pattern=r"ready>", timeout_s=3)
    _join_feed(thread, errors)
    assert result["matched"] is True
    assert result["line"] == "ready> "


def test_wait_for_silence(client: AgentSockets, fake: FakeSession) -> None:
    result = client.wait_for("1", silence=True, timeout_s=2, quiet_s=0.2)
    assert result["matched"] is True
    assert result["reason"] == "silence"


def test_wait_for_requires_one_mode(client: AgentSockets, fake: FakeSession) -> None:
    with pytest.raises(AgentSocketError):
        client.wait_for("1")
    with pytest.raises(AgentSocketError):
        client.wait_for("1", pattern="x", silence=True)


def test_tail_lines_history(client: AgentSockets, fake: FakeSession) -> None:
    fake.history = {
        "dropped": 0,
        "next": 150,
        "lines": [
            {"index": index, "text": f"line {index}", "wrapped": False}
            for index in range(150)
        ],
    }
    result = client.tail_lines("1", n=100)
    assert result["source"] == "history"
    assert result["count"] == 100
    assert result["lines"][0] == "line 50"
    assert result["lines"][-1] == "line 149"
    assert result["next"] == 150
    assert fake.in_frames == [
        {"type": "snapshot", "id": fake.in_frames[0]["id"], "history": 100}
    ]
    assert fake.in_frames[0]["id"].startswith("tail-")


def test_tail_lines(client: AgentSockets, fake: FakeSession) -> None:
    fake.snapshot = snapshot_frame(["old", "visible"], rows=2)

    def feed() -> None:
        assert fake.wait_in(lambda frames: any(frame.get("type") == "lines" for frame in frames))
        fake.push_out(
            {
                "type": "lines",
                "epoch": 1,
                "lines": [
                    {"index": 100, "text": "fresh one", "wrapped": False},
                    {"index": 101, "text": "fresh one", "wrapped": False},
                    {"index": 102, "text": "fresh two", "wrapped": False},
                ],
            }
        )

    thread, errors = _start_feed(feed)
    result = client.tail_lines("1", n=3, grace_s=1)
    _join_feed(thread, errors)
    assert result["lines"] == ["fresh one", "fresh one", "fresh two"]
    assert result["source"] == "lines"


def test_create_session(client: AgentSockets, fake: FakeSession, runtime_dir: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    created = None
    calls = []
    sent = []

    def dbus(service, path, method, *args):
        nonlocal created
        calls.append((service, path, method, args))
        if method.endswith("newSession"):
            assert args == ("", "/tmp")
            return "2"
        if method.endswith("enableSession"):
            created = FakeSession(
                runtime_dir,
                "tmp-a1b2c3d4",
                meta={"id": 2, "sessionId": 2, "instanceId": "new-instance", "cwd": "/tmp"},
            )
            return ""
        raise AssertionError(method)

    monkeypatch.setattr(client, "_dbus_call", dbus)
    monkeypatch.setattr(client, "send_text", lambda session, text, enter: sent.append((session, text, enter)))
    try:
        result = client.create_session("1", "/tmp", "echo created")
        assert result == {
            "session": "tmp-a1b2c3d4",
            "sessionId": 2,
            "instanceId": "new-instance",
            "path": str(runtime_dir / "konsole-agent" / "tmp-a1b2c3d4"),
            "name": None,
            "cwd": "/tmp",
            "commandSent": True,
        }
        assert sent == [("tmp-a1b2c3d4", "echo created", True)]
        assert calls[0] == (
            f"org.kde.konsole-{os.getpid()}",
            "/Windows/1",
            "org.kde.konsole.Window.newSession",
            ("", "/tmp"),
        )
    finally:
        if created is not None:
            created.close()


def test_create_session_tracks_identity_without_command(
    client: AgentSockets, fake: FakeSession, runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    created = None

    def dbus(service, path, method, *args):
        nonlocal created
        if method.endswith("newSession"):
            return "2"
        if method.endswith("enableSession"):
            created = FakeSession(
                runtime_dir,
                "tmp-a1b2c3d4",
                meta={"id": 2, "sessionId": 2, "instanceId": "new-instance", "cwd": "/tmp"},
            )
            return ""
        raise AssertionError(method)

    monkeypatch.setattr(client, "_dbus_call", dbus)
    monkeypatch.setattr(client, "send_text", lambda *args, **kwargs: pytest.fail("send_text called without a command"))
    try:
        result = client.create_session("1", "/tmp")
        assert result["session"] == "tmp-a1b2c3d4"
        assert result["commandSent"] is False
        assert created is not None
        created.close()
        shutil.rmtree(created.directory)
        created = None
        with pytest.raises(AgentSocketError) as error:
            client.resolve(result["session"])
        assert error.value.code == "session-changed"
    finally:
        if created is not None:
            created.close()


def test_create_session_finds_legacy_directory(
    client: AgentSockets, fake: FakeSession, runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    created = None

    def dbus(service, path, method, *args):
        nonlocal created
        if method.endswith("newSession"):
            return "2"
        if method.endswith("enableSession"):
            created = FakeSession(
                runtime_dir,
                f"{os.getpid()}-2",
                meta={"id": 2, "sessionId": 2, "instanceId": "legacy-instance", "cwd": "/tmp"},
            )
            return ""
        raise AssertionError(method)

    monkeypatch.setattr(client, "_dbus_call", dbus)
    try:
        result = client.create_session("1", "/tmp")
        assert result["session"] == f"{os.getpid()}-2"
        assert result["instanceId"] == "legacy-instance"
    finally:
        if created is not None:
            created.close()


def test_create_session_rejects_missing_window_id(
    client: AgentSockets, fake: FakeSession, monkeypatch: pytest.MonkeyPatch
) -> None:
    fake._metadata.pop("windowId")
    fake.write_meta()

    def dbus(*_args):
        raise AssertionError("D-Bus must not be called without a window id")

    monkeypatch.setattr(client, "_dbus_call", dbus)
    listed = {entry["session"]: entry for entry in client.list_sessions()}["1"]
    assert listed["windowId"] == 0
    with pytest.raises(AgentSocketError) as error:
        client.create_session("1", "/tmp")
    assert error.value.code == "protocol"
    assert "windowId" in error.value.message

    fake.update_meta(windowId="not-a-window")
    with pytest.raises(AgentSocketError) as malformed:
        client.create_session("1", "/tmp")
    assert malformed.value.code == "protocol"


def test_create_session_rejects_relative_cwd(client: AgentSockets, fake: FakeSession) -> None:
    with pytest.raises(AgentSocketError) as error:
        client.create_session("1", "relative")
    assert error.value.code == "bad-request"
    assert "absolute" in error.value.message


def test_create_session_reports_enable_failure(
    client: AgentSockets, fake: FakeSession, monkeypatch: pytest.MonkeyPatch
) -> None:
    def dbus(service, path, method, *args):
        return "2" if method.endswith("newSession") else "view is not ready"

    monkeypatch.setattr(client, "_dbus_call", dbus)
    with pytest.raises(AgentSocketError) as error:
        client.create_session("1", "/tmp")
    assert error.value.code == "create-failed"
    assert "session 2 was created" in error.value.message
    assert "view is not ready" in error.value.message


def test_dbus_unavailable(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr("konsole_agent_mcp.protocol.shutil.which", lambda name: None)
    with pytest.raises(AgentSocketError) as error:
        AgentSockets._dbus_call("service", "/Windows/1", "method")
    assert error.value.code == "dbus-unavailable"
    assert "qdbus6" in error.value.message


def _capture_dbus_env(monkeypatch: pytest.MonkeyPatch) -> dict:
    captured: dict = {}

    def fake_run(argv, **kwargs):
        captured["argv"] = argv
        captured["env"] = kwargs.get("env")
        return subprocess.CompletedProcess(argv, 0, stdout="2\n", stderr="")

    monkeypatch.setattr("konsole_agent_mcp.protocol.shutil.which", lambda name: "/usr/bin/qdbus6")
    monkeypatch.setattr("konsole_agent_mcp.protocol.subprocess.run", fake_run)
    return captured


def test_dbus_call_defaults_session_bus_address(monkeypatch: pytest.MonkeyPatch) -> None:
    # KPLS-59: an MCP client that launches the server without
    # DBUS_SESSION_BUS_ADDRESS (scrubbed env) must still reach the user bus.
    monkeypatch.delenv("DBUS_SESSION_BUS_ADDRESS", raising=False)
    monkeypatch.setenv("XDG_RUNTIME_DIR", "/run/user/4242")
    captured = _capture_dbus_env(monkeypatch)
    assert AgentSockets._dbus_call("service", "/Windows/1", "method") == "2"
    assert captured["env"]["DBUS_SESSION_BUS_ADDRESS"] == "unix:path=/run/user/4242/bus"


def test_dbus_call_defaults_bus_from_uid_without_runtime_dir(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.delenv("DBUS_SESSION_BUS_ADDRESS", raising=False)
    monkeypatch.delenv("XDG_RUNTIME_DIR", raising=False)
    captured = _capture_dbus_env(monkeypatch)
    AgentSockets._dbus_call("service", "/Windows/1", "method")
    assert captured["env"]["DBUS_SESSION_BUS_ADDRESS"] == f"unix:path=/run/user/{os.getuid()}/bus"


def test_dbus_call_preserves_explicit_session_bus_address(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/tmp/dbus-test,guid=abc")
    monkeypatch.setenv("XDG_RUNTIME_DIR", "/run/user/4242")
    captured = _capture_dbus_env(monkeypatch)
    AgentSockets._dbus_call("service", "/Windows/1", "method")
    assert captured["env"]["DBUS_SESSION_BUS_ADDRESS"] == "unix:path=/tmp/dbus-test,guid=abc"


def test_resolve_by_id_and_path(client: AgentSockets, fake: FakeSession) -> None:
    assert client.resolve("session-1").name == "1"
    assert client.resolve(str(fake.directory)).name == "1"


def test_symlink_session_is_forbidden(client: AgentSockets, fake: FakeSession, tmp_path: Path) -> None:
    outside = tmp_path / "outside"
    outside.mkdir()
    link = fake.root / "evil"
    link.symlink_to(outside)
    with pytest.raises(AgentSocketError) as error:
        client.resolve("evil")
    assert error.value.code == "forbidden"


def test_path_outside_root_is_forbidden(client: AgentSockets, fake: FakeSession, tmp_path: Path) -> None:
    outside = tmp_path / "elsewhere"
    outside.mkdir()
    with pytest.raises(AgentSocketError) as error:
        client.resolve(str(outside))
    assert error.value.code == "forbidden"


def test_invalid_meta_is_stale(client: AgentSockets, fake: FakeSession) -> None:
    (fake.directory / "meta.json").write_text("{not json")
    sessions = client.list_sessions()
    by_name = {entry["session"]: entry for entry in sessions}
    assert by_name["1"]["stale"] is True
    assert "valid JSON" in by_name["1"]["reason"]


def test_read_meta_normalizes_disappearing_file(
    fake: FakeSession, monkeypatch: pytest.MonkeyPatch
) -> None:
    from konsole_agent_mcp import protocol

    (fake.directory / "meta.json").unlink()
    monkeypatch.setattr(protocol, "_check_owner", lambda path: None)
    with pytest.raises(AgentSocketError) as error:
        protocol._read_meta(fake.directory)
    assert error.value.code == "not-found"


def test_discovery_skips_entries_with_transient_oserror(
    client: AgentSockets, fake: FakeSession, runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    from konsole_agent_mcp import protocol

    ghost = FakeSession(
        runtime_dir,
        "ghost-a1b2c3d4",
        meta={"id": 99, "sessionId": 99, "instanceId": "ghost", "konsolePid": os.getpid()},
    )
    target = FakeSession(
        runtime_dir,
        "target-a1b2c3d4",
        meta={"id": 2, "sessionId": 2, "instanceId": "target", "konsolePid": os.getpid()},
    )
    original_read_meta = protocol._read_meta

    def read_meta(directory: Path) -> dict[str, Any]:
        if directory.name == ghost.directory.name:
            raise FileNotFoundError(str(directory))
        return original_read_meta(directory)

    monkeypatch.setattr(protocol, "_read_meta", read_meta)
    try:
        assert client.resolve("2").name == "target-a1b2c3d4"
        found = client._find_live_session(os.getpid(), 2)
        assert found is not None and found.name == "target-a1b2c3d4"
    finally:
        ghost.close()
        target.close()


def test_list_sessions_reports_instance_fields(client: AgentSockets, fake: FakeSession) -> None:
    fake.update_meta(
        sessionId=7,
        instanceId="instance-a",
        startedAt="2026-12-04T12:00:00.000Z",
    )
    entry = {item["session"]: item for item in client.list_sessions()}["1"]
    assert entry["sessionId"] == 7
    assert entry["instanceId"] == "instance-a"
    assert entry["startedAt"] == "2026-12-04T12:00:00.000Z"
    assert entry["identity"] == "instance-a"


def test_resolve_by_instance_id(client: AgentSockets, fake: FakeSession) -> None:
    fake.update_meta(instanceId="instance-a")
    assert client.resolve("instance-a").name == "1"


def test_resolve_ambiguous_session_id(runtime_dir: Path) -> None:
    first = FakeSession(runtime_dir, "111-1", meta={"id": "1"})
    second = FakeSession(runtime_dir, "222-1", meta={"id": "1"})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        with pytest.raises(AgentSocketError) as error:
            client.resolve("1")
        assert error.value.code == "ambiguous-session"
        assert "111-1" in error.value.message
        assert "222-1" in error.value.message
    finally:
        first.close()
        second.close()


def test_resolve_detects_replaced_instance(runtime_dir: Path) -> None:
    session = FakeSession(runtime_dir, "1234-1", meta={"id": "same", "instanceId": "a"})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        assert client.resolve("same").name == "1234-1"
        session.update_meta(instanceId="b")
        with pytest.raises(AgentSocketError) as error:
            client.resolve("same")
        assert error.value.code == "session-changed"
        assert "1234-1" in error.value.message
        assert "instance a" in error.value.message
        assert "instance b" in error.value.message
    finally:
        session.close()


def test_resolve_detects_new_directory_for_same_id(runtime_dir: Path) -> None:
    import shutil

    first = FakeSession(runtime_dir, "111-1", meta={"id": "same", "instanceId": "a"})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    assert client.resolve("same").name == "111-1"
    first.close()
    shutil.rmtree(first.directory)
    second = FakeSession(runtime_dir, "222-1", meta={"id": "same", "instanceId": "b"})
    try:
        with pytest.raises(AgentSocketError) as error:
            client.resolve("same")
        assert error.value.code == "session-changed"
        assert "111-1" in error.value.message
        assert "222-1" in error.value.message
    finally:
        second.close()


def test_resolve_detects_legacy_pid_change(runtime_dir: Path) -> None:
    session = FakeSession(runtime_dir, "1", meta={"id": "legacy"})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        assert client.resolve("legacy").name == "1"
        session.update_meta(konsolePid=os.getpid() + 1)
        with pytest.raises(AgentSocketError) as error:
            client.resolve("legacy")
        assert error.value.code == "session-changed"
        assert "legacy-pid:" in error.value.message
    finally:
        session.close()


def test_resolve_path_after_removal_reports_session_changed(runtime_dir: Path) -> None:
    import shutil

    session = FakeSession(runtime_dir, "1234-1", meta={"id": "same", "instanceId": "a"})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    path = str(session.directory)
    assert client.resolve(path).name == "1234-1"
    session.close()
    shutil.rmtree(session.directory)
    with pytest.raises(AgentSocketError) as error:
        client.resolve(path)
    assert error.value.code == "session-changed"
    assert "1234-1" in error.value.message


def test_list_sessions_reports_name(client: AgentSockets, fake: FakeSession) -> None:
    fake.update_meta(name="my-project")
    entry = {item["session"]: item for item in client.list_sessions()}["1"]
    assert entry["name"] == "my-project"


def test_resolve_by_name(client: AgentSockets, fake: FakeSession) -> None:
    fake.update_meta(name="my-project")
    assert client.resolve("my-project").name == "1"


def test_resolve_readable_directory_by_every_handle(runtime_dir: Path) -> None:
    directory = "my-project-a1b2c3d4"
    session = FakeSession(
        runtime_dir,
        directory,
        meta={
            "id": "session-7",
            "sessionId": 7,
            "instanceId": "instance-7",
            "name": "my-project",
            "konsolePid": os.getpid(),
        },
    )
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        for handle in (directory, str(session.directory), "7", "instance-7", "my-project"):
            assert client.resolve(handle).name == directory
    finally:
        session.close()


def test_resolve_ambiguous_name(runtime_dir: Path) -> None:
    first = FakeSession(runtime_dir, "111-1", meta={"name": "project"})
    second = FakeSession(runtime_dir, "222-1", meta={"name": "project"})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        with pytest.raises(AgentSocketError) as error:
            client.resolve("project")
        assert error.value.code == "ambiguous-session"
        assert "111-1" in error.value.message
        assert "222-1" in error.value.message
    finally:
        first.close()
        second.close()


def test_resolve_name_prefers_exact_directory(client: AgentSockets, fake: FakeSession) -> None:
    fake.update_meta(name="1")
    # The directory name is checked before meta fields, as before.
    assert client.resolve("1").name == "1"


def test_resolve_detects_renamed_instance(runtime_dir: Path) -> None:
    session = FakeSession(runtime_dir, "1234-1", meta={"name": "before"})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        assert client.resolve("before").name == "1234-1"
        session.update_meta(name="after")
        with pytest.raises(AgentSocketError) as error:
            client.resolve("before")
        assert error.value.code == "session-changed"
    finally:
        session.close()


def test_resolve_name_ignores_stale_entry(runtime_dir: Path) -> None:
    live = FakeSession(runtime_dir, "111-1", meta={"name": "project"})
    stale = FakeSession(runtime_dir, "222-1", meta={"name": "project", "konsolePid": 2**31 - 1})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        assert client.resolve("project").name == "111-1"
    finally:
        live.close()
        stale.close()


def test_resolve_id_still_sees_stale_entry(runtime_dir: Path) -> None:
    # Only the name lookup filters stale entries; ids keep the old behavior.
    stale = FakeSession(runtime_dir, "222-1", meta={"id": "legacy", "konsolePid": 2**31 - 1})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        assert client.resolve("legacy").name == "222-1"
    finally:
        stale.close()


def test_resolve_dot_name_is_invalid(client: AgentSockets, fake: FakeSession) -> None:
    fake.update_meta(name="..")
    with pytest.raises(AgentSocketError) as error:
        client.resolve("..")
    assert error.value.code == "bad-request"


def test_resolve_name_ignores_broken_pid(runtime_dir: Path) -> None:
    live = FakeSession(runtime_dir, "111-1", meta={"name": "project"})
    broken = FakeSession(runtime_dir, "222-1", meta={"name": "project", "konsolePid": "invalid"})
    huge = FakeSession(runtime_dir, "333-1", meta={"name": "project", "konsolePid": 2**40})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        assert client.resolve("project").name == "111-1"
        entries = {entry["session"]: entry for entry in client.list_sessions()}
        assert entries["222-1"]["stale"] is True
        assert entries["333-1"]["stale"] is True
    finally:
        live.close()
        broken.close()
        huge.close()


def test_resolve_name_ignores_reserved_meta_name(runtime_dir: Path) -> None:
    # A name that looks like a directory name must never address another tab.
    session = FakeSession(runtime_dir, "111-1", meta={"name": "999-9"})
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        with pytest.raises(AgentSocketError) as error:
            client.resolve("999-9")
        assert error.value.code == "not-found"
    finally:
        session.close()


def test_resolve_name_ignores_hashed_directory_alias(runtime_dir: Path) -> None:
    # A retired <base>-<8-hex-hash> identifier must not fall through to a human name.
    session = FakeSession(
        runtime_dir,
        "other-deadbeef",
        meta={"name": "work-a1b2c3d4", "id": "session-9", "sessionId": 9},
    )
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        with pytest.raises(AgentSocketError) as error:
            client.resolve("work-a1b2c3d4")
        assert error.value.code == "not-found"
    finally:
        session.close()


def test_resolve_name_ignores_infinite_pid(runtime_dir: Path) -> None:
    # json parses 1e999 as inf; int(inf) used to raise OverflowError.
    live = FakeSession(runtime_dir, "111-1", meta={"name": "project"})
    broken = FakeSession(runtime_dir, "222-1", meta={"name": "project", "konsolePid": float("inf")})
    # Write the raw JSON token, as a hand-edited meta.json would have it.
    meta_path = broken.directory / "meta.json"
    meta_path.write_text(meta_path.read_text().replace("Infinity", "1e999"))
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        assert client.resolve("project").name == "111-1"
        entries = {entry["session"]: entry for entry in client.list_sessions()}
        assert entries["222-1"]["stale"] is True
    finally:
        live.close()
        broken.close()


def test_list_sessions_is_strict_json_safe(runtime_dir: Path) -> None:
    session = FakeSession(
        runtime_dir,
        "222-1",
        meta={
            "konsolePid": float("inf"),
            "shellPid": float("nan"),
            "columns": float("inf"),
            "rows": float("-inf"),
            "id": float("inf"),
            "sessionId": float("nan"),
        },
    )
    meta_path = session.directory / "meta.json"
    # json.dumps writes Infinity/-Infinity/NaN; store real JSON number tokens.
    meta_path.write_text(meta_path.read_text().replace("Infinity", "1e999").replace("NaN", "1e999"))
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        result = client.list_sessions()
        # Strict serializers (allow_nan=False) must accept the answer.
        json.dumps(result, allow_nan=False)
        entry = result[0]
        assert entry["stale"] is True
        assert entry["konsolePid"] == 0
        assert entry["columns"] == 0
        assert entry["rows"] == 0
        assert entry["shellPid"] == 0
        assert entry["id"] is None
        assert entry["sessionId"] is None
    finally:
        session.close()


def _labeled(
    runtime_dir: Path,
    directory: str,
    *,
    project: str | None = None,
    role: str | None = None,
    agent: str | None = None,
    instance_id: str,
    snapshot: dict[str, Any] | None = None,
    **meta: object,
) -> FakeSession:
    labels = {
        key: value
        for key, value in (("project", project), ("role", role), ("agent", agent))
        if value is not None
    }
    values: dict[str, object] = {"instanceId": instance_id}
    if labels:
        values["labels"] = labels
    values.update(meta)
    return FakeSession(runtime_dir, directory, meta=values, snapshot=snapshot)


def test_list_sessions_filters_labels_and_returns_live_identity(
    client: AgentSockets, runtime_dir: Path
) -> None:
    first = _labeled(
        runtime_dir,
        "111-1",
        project="benchmark",
        role="deepseek",
        agent="deepseek",
        instance_id="inst-1",
        name="benchmark-tab",
    )
    second = _labeled(
        runtime_dir,
        "222-1",
        project="ai-server",
        role="deepseek",
        agent="deepseek",
        instance_id="inst-2",
        name="ai-server-tab",
    )
    third = _labeled(
        runtime_dir,
        "333-1",
        project="ai-server",
        role="astra",
        agent="astra",
        instance_id="inst-3",
        name="astra-tab",
    )
    try:
        deepseek = client.list_sessions(agent="deepseek")
        assert {entry["session"] for entry in deepseek} == {"111-1", "222-1"}
        assert {entry["labels"]["project"] for entry in deepseek} == {"benchmark", "ai-server"}
        assert all(entry["live"] is True and entry["instanceId"] for entry in deepseek)

        picked = client.list_sessions(project="ai-server", role="deepseek")
        assert len(picked) == 1
        entry = picked[0]
        assert entry["session"] == "222-1"
        assert entry["name"] == "ai-server-tab"
        assert entry["instanceId"] == "inst-2"
        assert entry["live"] is True
        assert entry["labels"] == {"project": "ai-server", "role": "deepseek", "agent": "deepseek"}

        astra = client.list_sessions(project="ai-server", role="astra")
        assert [entry["session"] for entry in astra] == ["333-1"]
        assert astra[0]["instanceId"] == "inst-3"
        assert astra[0]["live"] is True

        # Discovery reads metadata and probes liveness; it never writes input
        # or extracts terminal contents.
        assert first.in_frames == [] and second.in_frames == [] and third.in_frames == []
    finally:
        first.close()
        second.close()
        third.close()


def test_list_sessions_label_filters_are_exact_and_trimmed(
    client: AgentSockets, runtime_dir: Path
) -> None:
    session = _labeled(
        runtime_dir,
        "111-1",
        project="benchmark",
        role="deepseek",
        instance_id="inst-1",
    )
    try:
        entry = client.list_sessions(project=" benchmark ", role="deepseek")[0]
        assert entry["labels"] == {"project": "benchmark", "role": "deepseek"}
        assert client.list_sessions(project="Benchmark") == []
        assert client.list_sessions(project="benchmark", agent="deepseek") == []
        assert client.list_sessions(role="deepseek", agent="other") == []
        for kwargs in ({"project": ""}, {"role": "   "}, {"agent": 3}):
            with pytest.raises(AgentSocketError) as error:
                client.list_sessions(**kwargs)  # type: ignore[arg-type]
            assert error.value.code == "bad-request"
    finally:
        session.close()


def test_label_validation_matches_plugin_rules(client: AgentSockets, runtime_dir: Path) -> None:
    emoji = "\U0001f600"
    valid = emoji * 64
    session = _labeled(runtime_dir, "111-1", project=valid, instance_id="inst-1")
    invalid_fields = FakeSession(
        runtime_dir,
        "222-1",
        meta={
            "instanceId": "inst-2",
            "labels": {
                "project": "a\u200eb",
                "role": "a\u2028b",
                "agent": "\x1cbenchmark",
            },
        },
    )
    try:
        entry = client.list_sessions(project=valid)[0]
        assert entry["labels"] == {"project": valid}
        with pytest.raises(AgentSocketError) as error:
            client.list_sessions(project=emoji * 65)
        assert error.value.code == "bad-request"
        for invalid in ("\u200e", "\u2028", "\x1cbenchmark"):
            with pytest.raises(AgentSocketError) as invalid_filter:
                client.list_sessions(agent=invalid)
            assert invalid_filter.value.code == "bad-request"
        labels = {item["session"]: item["labels"] for item in client.list_sessions()}
        assert labels["222-1"] == {}
    finally:
        session.close()
        invalid_fields.close()


def test_label_whitespace_matches_qt_trimmed(client: AgentSockets, runtime_dir: Path) -> None:
    session = _labeled(runtime_dir, "333-1", project="\u0085benchmark\u0085", instance_id="inst-3")
    try:
        entry = client.list_sessions(project="\u0085benchmark\u0085")[0]
        assert entry["session"] == "333-1"
        assert entry["labels"] == {"project": "benchmark"}
        assert entry["live"] is True
        with pytest.raises(AgentSocketError) as error:
            client.list_sessions(project="bench\u0085mark")
        assert error.value.code == "bad-request"
    finally:
        session.close()


def test_list_sessions_rejects_replacement_during_probe(
    client: AgentSockets, runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = _labeled(runtime_dir, "1234-1", project="old", instance_id="before")
    replacement: list[FakeSession] = []
    original_probe = client._probe
    replaced = False

    def replace_before_probe(path: Path) -> bool:
        nonlocal replaced
        if not replaced:
            replaced = True
            session.close()
            shutil.rmtree(session.directory)
            replacement.append(_labeled(runtime_dir, "1234-1", project="new", instance_id="after"))
        return original_probe(path)

    monkeypatch.setattr(client, "_probe", replace_before_probe)
    try:
        old = client.list_sessions(project="old")
        assert len(old) == 1
        assert old[0]["session"] == "1234-1"
        assert old[0]["identity"] == "before"
        assert old[0]["live"] is False and old[0]["stale"] is True
        assert "changed" in old[0]["reason"]
        current = client.list_sessions(project="new")
        assert len(current) == 1
        assert current[0]["identity"] == "after"
        assert current[0]["live"] is True and current[0]["stale"] is False
    finally:
        session.close()
        for item in replacement:
            item.close()


def test_labels_are_explicit_not_inferred_from_ssh_cwd_or_title(
    client: AgentSockets, runtime_dir: Path
) -> None:
    ssh_tab = _labeled(
        runtime_dir,
        "111-1",
        project="ai-server",
        agent="astra",
        instance_id="inst-astra",
        cwd="/home/user/local-checkout",
        title="ssh production",
        name="old-project",
        snapshot=snapshot_frame(["PROJECT: secret-screen-text"], rows=1),
    )
    unlabeled = FakeSession(
        runtime_dir,
        "222-1",
        meta={
            "instanceId": "inst-plain",
            "cwd": "/home/user/ai-server",
            "title": "ai-server",
            "name": "ai-server",
        },
    )
    try:
        assert "secret-screen-text" in ssh_tab.snapshot["lines"][0]
        selected = client.list_sessions(project="ai-server", agent="astra")
        assert [entry["session"] for entry in selected] == ["111-1"]
        assert selected[0]["cwd"] == "/home/user/local-checkout"
        assert selected[0]["name"] == "old-project"
        # Local cwd, title and human name are not labels.
        assert client.list_sessions(project="local-checkout") == []
        assert client.list_sessions(project="old-project") == []
        assert [entry["session"] for entry in client.list_sessions(project="ai-server")] == ["111-1"]
        assert [entry["session"] for entry in client.list_sessions(agent="astra")] == ["111-1"]
        # Old metadata without labels never matches inferred values.
        assert client.list_sessions(project="ai-server", agent="astra")[0]["session"] != "222-1"
        assert all(entry["labels"] == {} for entry in client.list_sessions() if entry["session"] == "222-1")
        dumped = json.dumps(selected)
        assert "secret-screen-text" not in dumped
        assert ssh_tab.in_frames == [] and unlabeled.in_frames == []
    finally:
        ssh_tab.close()
        unlabeled.close()


def test_list_sessions_old_metadata_and_invalid_labels_are_compatible(
    client: AgentSockets, runtime_dir: Path
) -> None:
    legacy = FakeSession(runtime_dir, "111-1")
    malformed = FakeSession(
        runtime_dir,
        "222-1",
        meta={"instanceId": "inst-bad", "labels": ["project=benchmark"]},
    )
    invalid_fields = FakeSession(
        runtime_dir,
        "333-1",
        meta={
            "instanceId": "inst-invalid",
            "labels": {
                "project": "  benchmark  ",
                "role": "bad\nrole",
                "agent": 42,
                "other": "ignored",
            },
        },
    )
    try:
        by_name = {entry["session"]: entry for entry in client.list_sessions()}
        assert by_name["111-1"]["labels"] == {}
        assert by_name["111-1"]["live"] is True
        assert by_name["222-1"]["labels"] == {}
        assert by_name["333-1"]["labels"] == {"project": "benchmark"}
        assert client.list_sessions(project="benchmark")[0]["session"] == "333-1"
        assert client.resolve("session-111-1").name == "111-1"
        with pytest.raises(AgentSocketError) as error:
            client.resolve_labels(project="benchmark", role="bad\nrole")
        assert error.value.code == "bad-request"
    finally:
        legacy.close()
        malformed.close()
        invalid_fields.close()


def test_resolve_labels_unique_and_ambiguous_duplicates(client: AgentSockets, runtime_dir: Path) -> None:
    first = _labeled(
        runtime_dir,
        "111-1",
        project="benchmark",
        agent="deepseek",
        instance_id="inst-a",
        name="benchmark-deepseek",
    )
    duplicate = _labeled(
        runtime_dir,
        "222-1",
        project="benchmark",
        agent="deepseek",
        instance_id="inst-b",
        name="benchmark-deepseek",
    )
    try:
        with pytest.raises(AgentSocketError) as error:
            client.resolve_labels(project="benchmark", agent="deepseek")
        assert error.value.code == "ambiguous-session"
        assert "111-1" in error.value.message and "222-1" in error.value.message
        assert "inst-a" in error.value.message and "inst-b" in error.value.message
        assert [candidate["session"] for candidate in error.value.candidates or []] == ["111-1", "222-1"]
        listed = client.list_sessions(project="benchmark", agent="deepseek")
        assert {entry["session"] for entry in listed} == {"111-1", "222-1"}
        assert {entry["instanceId"] for entry in listed} == {"inst-a", "inst-b"}
        assert first.in_frames == [] and duplicate.in_frames == []
    finally:
        first.close()
        duplicate.close()

    shutil.rmtree(first.directory)
    shutil.rmtree(duplicate.directory)
    remaining = _labeled(
        runtime_dir,
        "111-1",
        project="benchmark",
        agent="deepseek",
        instance_id="inst-a",
        name="benchmark-deepseek",
    )
    try:
        target = client.resolve_labels(project="benchmark", agent="deepseek")
        assert target.name == "111-1"
        assert target.instance_id == "inst-a"
        assert target.labels == {"project": "benchmark", "agent": "deepseek"}
        assert target.session_name == "benchmark-deepseek"
        with pytest.raises(AgentSocketError) as missing:
            client.resolve_labels()
        assert missing.value.code == "bad-request"
        # A duplicate appearing after a successful resolution makes the next
        # call ambiguous instead of reusing the remembered session.
        late_duplicate = _labeled(
            runtime_dir,
            "222-1",
            project="benchmark",
            agent="deepseek",
            instance_id="inst-late",
        )
        try:
            with pytest.raises(AgentSocketError) as late:
                client.resolve_labels(project="benchmark", agent="deepseek")
            assert late.value.code == "ambiguous-session"
            assert "222-1" in late.value.message and "inst-late" in late.value.message
        finally:
            late_duplicate.close()
            shutil.rmtree(late_duplicate.directory)
    finally:
        remaining.close()


def test_resolve_labels_rejects_replacement_between_list_and_reread(
    client: AgentSockets, runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = _labeled(runtime_dir, "1234-1", project="benchmark", instance_id="before")
    replacement: list[FakeSession] = []
    original_session = client._session

    def replace_before_reread(name: str):
        session.close()
        shutil.rmtree(session.directory)
        replacement.append(_labeled(runtime_dir, "1234-1", project="other", instance_id="after"))
        return original_session(name)

    monkeypatch.setattr(client, "_session", replace_before_reread)
    try:
        with pytest.raises(AgentSocketError) as error:
            client.resolve_labels(project="benchmark")
        assert error.value.code == "session-changed"
        assert "before" in error.value.message and "after" in error.value.message
        assert client._identities == {}
    finally:
        session.close()
        for item in replacement:
            item.close()


def test_resolve_labels_rechecks_labels_after_reread(
    client: AgentSockets, runtime_dir: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = _labeled(runtime_dir, "1234-1", project="benchmark", instance_id="same")
    original_session = client._session

    def relabel_before_reread(name: str):
        session.update_meta(labels={"project": "other"})
        return original_session(name)

    monkeypatch.setattr(client, "_session", relabel_before_reread)
    try:
        with pytest.raises(AgentSocketError) as error:
            client.resolve_labels(project="benchmark")
        assert error.value.code == "session-changed"
        assert "other" in error.value.message
        assert client._identities == {}
    finally:
        session.close()


def test_resolve_labels_detects_reenable_with_new_instance(client: AgentSockets, runtime_dir: Path) -> None:
    session = _labeled(
        runtime_dir,
        "1234-1",
        project="benchmark",
        role="deepseek",
        agent="deepseek",
        instance_id="before",
    )
    try:
        assert client.resolve_labels(project="benchmark", role="deepseek").name == "1234-1"
        session.close()
        shutil.rmtree(session.directory)
        session = _labeled(
            runtime_dir,
            "1234-1",
            project="benchmark",
            role="deepseek",
            agent="deepseek",
            instance_id="after",
        )
        with pytest.raises(AgentSocketError) as error:
            client.resolve_labels(project="benchmark", role="deepseek")
        assert error.value.code == "session-changed"
        assert "before" in error.value.message and "after" in error.value.message
        listed = client.list_sessions(project="benchmark", role="deepseek")
        assert len(listed) == 1
        assert listed[0]["instanceId"] == "after"
        assert listed[0]["live"] is True
    finally:
        session.close()


def test_resolve_labels_detects_restart_and_labels_do_not_leak(client: AgentSockets, runtime_dir: Path) -> None:
    old = _labeled(
        runtime_dir,
        "111-1",
        project="ai-server",
        agent="astra",
        instance_id="old-instance",
    )
    try:
        assert client.resolve_labels(project="ai-server", agent="astra").name == "111-1"
        old.close()
        shutil.rmtree(old.directory)
        old = None
        # A restart with the same explicit labels is still a replacement.
        restarted = _labeled(
            runtime_dir,
            "222-1",
            project="ai-server",
            agent="astra",
            instance_id="new-instance",
        )
        try:
            with pytest.raises(AgentSocketError) as error:
                client.resolve_labels(project="ai-server", agent="astra")
            assert error.value.code == "session-changed"
            assert "111-1" in error.value.message and "222-1" in error.value.message
            assert "old-instance" in error.value.message and "new-instance" in error.value.message
        finally:
            restarted.close()
            shutil.rmtree(restarted.directory)
        # Re-enable/restart without labels loses the old labels: new socket
        # lifetime does not inherit them and the old filter matches nothing.
        plain = _labeled(runtime_dir, "111-1", instance_id="fresh-instance")
        try:
            assert client.list_sessions(project="ai-server", agent="astra") == []
            listed = client.list_sessions()
            assert [(entry["session"], entry["instanceId"], entry["labels"]) for entry in listed] == [
                ("111-1", "fresh-instance", {})
            ]
            with pytest.raises(AgentSocketError) as error:
                client.resolve_labels(project="ai-server", agent="astra")
            assert error.value.code == "session-changed"
        finally:
            plain.close()
    finally:
        if old is not None:
            old.close()


def test_discovery_is_opt_in_and_read_only(runtime_dir: Path) -> None:
    session = _labeled(
        runtime_dir,
        "111-1",
        project="benchmark",
        agent="deepseek",
        instance_id="inst-1",
        name="benchmark-deepseek",
    )
    client = AgentSockets(root=runtime_dir / "konsole-agent")
    try:
        before = sorted(entry.name for entry in session.root.iterdir())
        meta_before = (session.directory / "meta.json").read_bytes()
        listed = client.list_sessions(project="benchmark")
        resolved = client.resolve_labels(project="benchmark", agent="deepseek")
        assert len(listed) == 1 and listed[0]["live"] is True
        assert resolved.name == "111-1"
        assert session.in_frames == []
        assert (session.directory / "meta.json").read_bytes() == meta_before
        assert sorted(entry.name for entry in session.root.iterdir()) == before
        assert sorted(path.name for path in session.directory.iterdir()) == ["in", "meta.json", "out"]
    finally:
        session.close()
