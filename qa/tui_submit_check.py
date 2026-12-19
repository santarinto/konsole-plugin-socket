#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Atomic text+submit QA (KPLS-49): a fake TUI chat and its checker.

Modes:
  app LOGPATH                     fake TUI: enables bracketed paste, logs every
                                  received chunk (repr) to LOGPATH, renders
                                  SUBMITTED:<line> on Enter, exits on ctrl-c.
  check ROOT LOGPATH APPPATH      drives ROOT/in and asserts: one submit frame
                                  delivers paste+CR as one unit and submits
                                  whole; multiline submits whole; enter-only
                                  works; a refused multiline submit (tee, no
                                  bracketed paste) types nothing.
"""
import json
import os
import select
import socket
import sys
import time


def app(log_path: str) -> None:
    import termios
    import tty

    marker_start = b"\x1b[200~"
    marker_end = b"\x1b[201~"
    log = open(log_path, "ab", buffering=0)
    fd = sys.stdin.fileno()
    old = termios.tcgetattr(fd)
    tty.setraw(fd)
    out = sys.stdout.buffer
    buf = bytearray()
    in_paste = False
    pending = b""
    try:
        out.write(b"\x1b[?2004hTUI prompt> ")
        out.flush()
        while True:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            log.write(repr(chunk).encode() + b"\n")
            data = pending + chunk
            pending = b""
            # Hold back a trailing partial paste marker.
            for marker in (marker_start, marker_end):
                for size in range(5, 0, -1):
                    if data.endswith(marker[:size]):
                        pending = data[-size:]
                        data = data[:-size]
                        break
                if pending:
                    break
            echo = bytearray()
            i = 0
            while i < len(data):
                if data[i:i + 6] == marker_start:
                    in_paste = True
                    i += 6
                    continue
                if data[i:i + 6] == marker_end:
                    in_paste = False
                    i += 6
                    continue
                byte = data[i]
                if byte == 3:  # ctrl-c: leave the prompt
                    out.write(b"\r\nTUI-APP-EXITED\r\n")
                    out.flush()
                    return
                if byte in (13, 10) and not in_paste:
                    echo += b"\r\nSUBMITTED:" + bytes(buf) + b"\r\nTUI prompt> "
                    buf.clear()
                elif byte == 127:
                    if buf:
                        buf = buf[:-1]
                        echo += b"\b \b"
                else:
                    buf.append(byte)
                    echo.append(byte)
                i += 1
            if echo:
                out.write(bytes(echo))
                out.flush()
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old)
        try:
            out.write(b"\x1b[?2004l")
            out.flush()
        except OSError:
            pass


class OutReader:
    def __init__(self, root: str):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(3)
        self.socket.connect(root + "/out")
        self.buffer = bytearray()
        self.frame = self.next_frame()
        assert self.frame["type"] == "snapshot", self.frame

    def close(self) -> None:
        self.socket.close()

    def next_frame(self, timeout: float = 5.0) -> dict:
        deadline = time.monotonic() + timeout
        while b"\n" not in self.buffer:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError("out frame not received before timeout")
            readable, _, _ = select.select([self.socket], [], [], remaining)
            if not readable:
                raise AssertionError("out frame not received before timeout")
            chunk = self.socket.recv(65536)
            if not chunk:
                raise AssertionError("out closed")
            self.buffer.extend(chunk)
        raw, _, rest = bytes(self.buffer).partition(b"\n")
        self.buffer = bytearray(rest)
        return json.loads(raw)

    def wait_lines(self, predicate, timeout: float = 10.0) -> list:
        deadline = time.monotonic() + timeout
        lines = self.frame.get("lines", [])
        while time.monotonic() < deadline:
            if predicate(lines):
                return lines
            self.frame = self.next_frame(max(0.1, deadline - time.monotonic()))
            if self.frame.get("type") in ("snapshot", "update"):
                lines = self.frame.get("lines", lines)
        raise AssertionError(f"screen lines never matched: {lines!r}")


class InClient:
    def __init__(self, root: str):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(3)
        self.socket.connect(root + "/in")
        self.buffer = bytearray()

    def close(self) -> None:
        self.socket.close()

    def send(self, obj: dict) -> None:
        self.socket.sendall(json.dumps(obj, ensure_ascii=False).encode() + b"\n")

    def read_frame(self, timeout: float = 5.0) -> dict:
        deadline = time.monotonic() + timeout
        while b"\n" not in self.buffer:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError("in reply frame not received before timeout")
            readable, _, _ = select.select([self.socket], [], [], remaining)
            if not readable:
                raise AssertionError("in reply frame not received before timeout")
            chunk = self.socket.recv(65536)
            if not chunk:
                raise AssertionError("in closed")
            self.buffer.extend(chunk)
        raw, _, rest = bytes(self.buffer).partition(b"\n")
        self.buffer = bytearray(rest)
        return json.loads(raw)

    def snapshot(self) -> dict:
        self.send({"type": "snapshot", "id": "qa-snap"})
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            frame = self.read_frame(max(0.1, deadline - time.monotonic()))
            if frame.get("type") == "snapshot" and frame.get("id") == "qa-snap":
                return frame
        raise AssertionError("snapshot reply not received")

    def shell_command(self, command: str) -> None:
        self.send({"type": "text", "text": command})
        self.send({"type": "key", "key": "enter"})


def submitted_count(lines: list) -> int:
    return sum(1 for line in lines if line.strip().startswith("SUBMITTED:"))


def wait_bracketed(client: InClient, value: bool, timeout: float = 10.0) -> dict:
    """Poll in:snapshot until bracketedPaste reaches `value`.

    A shell command sent across a foreground switch (app exit, tee start)
    can land in the canonical tty queue and be discarded when the next
    program sets raw mode, so shell input is only sent once the shell line
    editor reports its expected bracketed-paste state.
    """
    deadline = time.monotonic() + timeout
    snap = client.snapshot()
    while snap.get("bracketedPaste") is not value and time.monotonic() < deadline:
        time.sleep(0.2)
        snap = client.snapshot()
    assert snap.get("bracketedPaste") is value, snap
    return snap


def check(root: str, log_path: str, app_path: str) -> None:
    reader = OutReader(root)
    client = InClient(root)
    try:
        wait_bracketed(client, True)
        client.shell_command(f"python3 {app_path} app {log_path}")
        reader.wait_lines(lambda lines: any("TUI prompt>" in line for line in lines))
        print("TUI-SUBMIT QA fake TUI ready OK")

        # One atomic frame: paste (or direct text) + Enter, one ok reply.
        client.send({"type": "text", "text": "hello tui", "submit": True, "id": "submit-1"})
        reply = client.read_frame()
        assert reply == {"type": "ok", "id": "submit-1"}, reply
        lines = reader.wait_lines(
            lambda lines: any(line.strip() == "SUBMITTED:hello tui" for line in lines)
        )
        # The exact-match predicate above already pins the submitted buffer:
        # any stray prefix character would make the line differ.
        assert submitted_count(lines) == 1
        unit = r"\x1b[200~hello tui\x1b[201~\r"
        log_text = ""
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if os.path.exists(log_path):
                log_text = open(log_path).read()
                if unit in log_text:
                    break
            time.sleep(0.1)
        assert unit in log_text, f"paste+CR not one delivered unit in app log:\n{log_text}"
        print("TUI-SUBMIT QA atomic submit delivers paste+CR as one unit OK")

        # Multiline atomic submit reaches the TUI whole, submitted once:
        # a line-by-line Enter would submit "line one" on its own first.
        client.send({"type": "text", "text": "line one\nline two", "submit": True, "id": "submit-2"})
        reply = client.read_frame()
        assert reply == {"type": "ok", "id": "submit-2"}, reply
        lines = reader.wait_lines(
            lambda lines: any(line.strip() == "SUBMITTED:line one" for line in lines)
            and any(line.strip() == "line two" for line in lines)
        )
        assert submitted_count(lines) == 2
        print("TUI-SUBMIT QA multiline atomic submit OK")

        # Enter-only: empty text with submit presses Enter exactly once.
        before = submitted_count(reader.frame.get("lines", []))
        client.send({"type": "text", "text": "", "submit": True, "id": "submit-3"})
        reply = client.read_frame()
        assert reply == {"type": "ok", "id": "submit-3"}, reply
        lines = reader.wait_lines(lambda lines: submitted_count(lines) > before)
        assert submitted_count(lines) == before + 1
        print("TUI-SUBMIT QA enter-only atomic submit OK")

        # Refusal: with bracketed paste off (tee), a multiline submit is
        # refused whole - error reply, nothing typed, no Enter pressed.
        client.send({"type": "key", "key": "ctrl-c"})
        reader.wait_lines(lambda lines: any("TUI-APP-EXITED" in line for line in lines))
        wait_bracketed(client, True)
        tee_log = log_path + ".tee"
        client.shell_command(f"tee {tee_log}")
        # The echoed command line proves the shell accepted the command; the
        # tee log existing proves tee is actually foreground. bracketedPaste
        # off alone could also be the shell prompt before tee execs.
        # The long log path wraps across screen lines, so match the command
        # start only; the log file existing (polled below) proves tee runs.
        reader.wait_lines(lambda lines: any("tee /" in line for line in lines))
        deadline = time.monotonic() + 10
        while not os.path.exists(tee_log) and time.monotonic() < deadline:
            time.sleep(0.1)
        assert os.path.exists(tee_log), "tee never created its log file"
        wait_bracketed(client, False)
        client.send({"type": "text", "text": "line one\nline two", "submit": True, "id": "submit-refused"})
        reply = client.read_frame()
        assert reply.get("type") == "error" and reply.get("code") == "paste-unavailable", reply
        client.send({"type": "key", "key": "ctrl-c"})
        # Back at the shell: this echo only runs once tee is gone. Anything
        # the refused frame pressed or typed would sit in the tee log by now
        # (a lone Enter alone writes "\n"), so the log must be exactly empty.
        # Wait for the shell line editor (bracketedPaste on) before sending:
        # input queued across the tee-exit mode switch is discarded.
        wait_bracketed(client, True)
        client.shell_command("echo k49-tee-done")
        reader.wait_lines(lambda lines: any(line.strip() == "k49-tee-done" for line in lines))
        content = open(tee_log).read()
        assert content == "", f"refused submit typed into tee: {content!r}"
        print("TUI-SUBMIT QA refused submit types nothing and presses no Enter OK")
    finally:
        client.close()
        reader.close()


def main() -> None:
    mode = sys.argv[1]
    if mode == "app":
        app(sys.argv[2])
    elif mode == "check":
        check(sys.argv[2], sys.argv[3], sys.argv[4])
    else:
        raise SystemExit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
