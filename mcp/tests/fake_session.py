# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""A fake Konsole Agent Sockets session for unit tests."""

from __future__ import annotations

import json
import os
import queue
import socket
import threading
import time
from pathlib import Path
from typing import Any, Callable


def encode(frame: dict[str, Any]) -> bytes:
    return json.dumps(frame, ensure_ascii=False, separators=(",", ":")).encode() + b"\n"


def snapshot_frame(lines: list[str] | None = None, columns: int = 80, rows: int = 24, **extra: Any) -> dict[str, Any]:
    frame: dict[str, Any] = {
        "type": "snapshot",
        "columns": columns,
        "rows": rows,
        "lines": lines if lines is not None else ["$ " for _ in range(rows)],
        "cursor": {"row": 1, "column": 0},
        "seq": 1,
        "epoch": 1,
    }
    frame.update(extra)
    return frame


class FakeSession:
    def __init__(
        self,
        runtime_dir: Path,
        name: str = "1",
        *,
        meta: dict[str, Any] | None = None,
        snapshot: dict[str, Any] | None = None,
        busy: bool = False,
        head: int = 100,
    ):
        self.root = runtime_dir / "konsole-agent"
        self.root.mkdir(parents=True, exist_ok=True)
        os.chmod(self.root, 0o700)
        self.directory = self.root / name
        self.directory.mkdir(exist_ok=True)
        os.chmod(self.directory, 0o700)
        self.snapshot = snapshot or snapshot_frame()
        self.history: dict[str, Any] | None = None
        self.ack = False
        self.head = head
        self.busy = busy
        self.busy_errors = 0
        self.out_queue: queue.Queue[dict[str, Any] | None] = queue.Queue()
        self.in_frames: list[dict[str, Any]] = []
        # error_frames: one error for the next received frame, whatever it is.
        self.error_frames: list[str] = []
        # frame_errors: one error for the next frame of a given type.
        self.frame_errors: dict[str, str] = {}
        # silent: frame types that are received but never answered.
        self.silent: set[str] = set()
        # frame_delays: sleep before answering the next frame of a type.
        self.frame_delays: dict[str, float] = {}
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._listeners: list[socket.socket] = []
        self._threads: list[threading.Thread] = []
        self._metadata = {
            "version": 1,
            "id": f"session-{name}",
            "title": "fake shell",
            "cwd": "/tmp",
            "columns": 80,
            "rows": 24,
            "konsolePid": os.getpid(),
            "windowId": 1,
            "shellPid": os.getpid(),
            "channels": ["in", "out"],
            "reserved": ["err"],
        }
        if meta:
            self._metadata.update(meta)
        self.write_meta()
        self._listen("out", self._serve_out)
        self._listen("in", self._serve_in)

    def write_meta(self) -> None:
        path = self.directory / "meta.json"
        path.write_text(json.dumps(self._metadata))
        os.chmod(path, 0o600)

    def update_meta(self, **values: Any) -> None:
        self._metadata.update(values)
        self.write_meta()

    def _listen(self, name: str, handler: Callable[[socket.socket], None]) -> None:
        path = self.directory / name
        listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        listener.bind(str(path))
        os.chmod(path, 0o600)
        listener.listen(8)
        listener.settimeout(0.05)
        self._listeners.append(listener)

        def accept_loop() -> None:
            while not self._stop.is_set():
                try:
                    connection, _ = listener.accept()
                except socket.timeout:
                    continue
                except OSError:
                    break
                thread = threading.Thread(target=handler, args=(connection,), daemon=True)
                thread.start()
                self._threads.append(thread)

        thread = threading.Thread(target=accept_loop, daemon=True)
        thread.start()
        self._threads.append(thread)

    def _serve_out(self, connection: socket.socket) -> None:
        try:
            connection.sendall(encode(self.snapshot))
            while not self._stop.is_set():
                try:
                    frame = self.out_queue.get(timeout=0.05)
                except queue.Empty:
                    continue
                if frame is None:
                    break
                connection.sendall(encode(frame))
        except OSError:
            pass
        finally:
            connection.close()

    def _serve_in(self, connection: socket.socket) -> None:
        with self._lock:
            transient_busy = self.busy_errors > 0
            if transient_busy:
                self.busy_errors -= 1
            if self.busy or transient_busy:
                try:
                    connection.sendall(encode({"type": "error", "code": "busy"}))
                except OSError:
                    pass
                connection.close()
                return
            self.busy = True
        buffer = b""
        try:
            while not self._stop.is_set():
                chunk = connection.recv(65536)
                if not chunk:
                    break
                buffer += chunk
                while b"\n" in buffer:
                    line, _, buffer = buffer.partition(b"\n")
                    frame = json.loads(line)
                    with self._lock:
                        self.in_frames.append(frame)
                        kind = frame.get("type")
                        error = self.error_frames.pop(0) if self.error_frames else None
                        if error is None:
                            error = self.frame_errors.pop(kind, None)
                        silent = kind in self.silent
                        delay = self.frame_delays.pop(kind, 0.0)
                    if delay:
                        time.sleep(delay)
                    if error:
                        connection.sendall(encode({"type": "error", "code": error}))
                    elif silent:
                        continue
                    elif self.ack and frame.get("type") in ("text", "key") and "id" in frame:
                        connection.sendall(encode({"type": "ok", "id": frame["id"]}))
                    elif frame.get("type") == "lines":
                        connection.sendall(
                            encode(
                                {
                                    "type": "lines",
                                    "enabled": bool(frame.get("enabled")),
                                    "head": self.head,
                                    "epoch": 1,
                                }
                            )
                        )
                    elif frame.get("type") == "snapshot":
                        reply = dict(self.snapshot)
                        if "id" in frame:
                            reply["id"] = frame["id"]
                        if "history" in frame and self.history is not None:
                            reply["history"] = self.history
                        connection.sendall(encode(reply))
        except OSError:
            pass
        finally:
            with self._lock:
                self.busy = False
            connection.close()

    def push_out(self, frame: dict[str, Any]) -> None:
        self.out_queue.put(frame)

    def wait_in(self, predicate: Callable[[list[dict[str, Any]]], bool], timeout: float = 3.0) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            with self._lock:
                if predicate(self.in_frames):
                    return True
            time.sleep(0.01)
        return False

    def close(self) -> None:
        self._stop.set()
        self.out_queue.put(None)
        for listener in self._listeners:
            try:
                listener.close()
            except OSError:
                pass
        for thread in self._threads:
            thread.join(timeout=1)
