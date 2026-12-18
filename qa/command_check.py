#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Проверки command-кадров жизненного цикла оболочки."""
import json
import os
import select
import socket
import subprocess
import sys
import time

if "QA_DISPLAY" in os.environ:
    os.environ["DISPLAY"] = os.environ["QA_DISPLAY"]

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stream_check import StreamClient  # noqa: E402


class OutReader:
    def __init__(self, root):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(3)
        self.socket.connect(root + "/out")
        self.buffer = bytearray()
        self.initial = self.next_frame()
        assert self.initial["type"] == "snapshot", self.initial

    def close(self):
        self.socket.close()

    def next_frame(self, timeout=3):
        deadline = time.monotonic() + timeout
        while b"\n" not in self.buffer:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError("кадр не получен до таймаута")
            readable, _, _ = select.select([self.socket], [], [], remaining)
            if not readable:
                raise AssertionError("кадр не получен до таймаута")
            chunk = self.socket.recv(65536)
            if not chunk:
                raise AssertionError("out закрылся")
            self.buffer.extend(chunk)
        raw, _, rest = bytes(self.buffer).partition(b"\n")
        self.buffer = bytearray(rest)
        return json.loads(raw)

    def expect(self, predicate, timeout=5):
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError("ожидаемый command-кадр не получен")
            frame = self.next_frame(remaining)
            if predicate(frame):
                return frame

    def no_command(self, duration=0.6):
        deadline = time.monotonic() + duration
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return
            readable, _, _ = select.select([self.socket], [], [], remaining)
            if not readable:
                return
            frame = self.next_frame(0.5)
            assert frame["type"] != "command", ("неожиданный command-кадр", frame)


def in_client(root):
    client = socket.socket(socket.AF_UNIX)
    client.settimeout(3)
    client.connect(root + "/in")
    return client


def command(client, text):
    client.sendall(json.dumps({"type": "text", "text": text}).encode() + b"\n")
    client.sendall(b'{"type":"key","key":"enter"}\n')


def is_command(frame, event=None):
    return frame.get("type") == "command" and (event is None or frame.get("event") == event)


def osc777(root):
    reader = OutReader(root)
    writer = in_client(root)
    try:
        command(writer, r"printf '\033]777;preexec;;\007'")
        started = reader.expect(lambda frame: is_command(frame, "started"))
        assert started["source"] == "osc777", started
        assert started["commandId"] > 0
        command(writer, r"printf '\033]777;precmd;;\007'")
        finished = reader.expect(lambda frame: is_command(frame, "finished"))
        assert finished["commandId"] == started["commandId"], (started, finished)
        assert finished["status"] == "unknown", finished
        assert finished["exitCode"] is None, finished
        print("COMMAND QA osc777 started/finished same commandId OK")
    finally:
        reader.close()
        writer.close()


def osc133(root):
    reader = OutReader(root)
    writer = in_client(root)
    try:
        command(writer, r"printf '\033]133;A\a\033]133;B\a\033]133;C\a'")
        started = reader.expect(lambda frame: is_command(frame, "started"))
        assert started["source"] == "osc133", started
        command(writer, "false")
        command(writer, r"printf '\033]133;D;1\a'")
        finished = reader.expect(lambda frame: is_command(frame, "finished"))
        assert finished["commandId"] == started["commandId"], (started, finished)
        assert finished["status"] == "error", finished
        assert finished["exitCode"] is None, finished

        # Свёрнутые C и D в одном выводе: не должно появиться started.
        reader.no_command(0.2)
        command(writer, r"printf '\033]133;C\a\033]133;D;1\a'")
        reader.no_command(0.8)
        print("COMMAND QA osc133 error/unknown without invented exit code OK")
    finally:
        reader.close()
        writer.close()


def alternate(root):
    reader = OutReader(root)
    writer = in_client(root)
    try:
        command(writer, r"printf '\033]133;A\a\033]133;B\a\033]133;C\a'")
        started = reader.expect(lambda frame: is_command(frame, "started"))
        command(writer, "vim -Nu NONE -n /tmp/kpls15-alternate")
        reader.expect(lambda frame: frame.get("type") == "update" and frame.get("buffer") == "alternate", timeout=10)
        # Real keystrokes, not a text frame: a bracketed paste ":q" would be
        # inserted by vim in normal mode instead of executing (KPLS-47).
        subprocess.run(["xdotool", "type", "--delay", "30", ":q"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        reader.expect(lambda frame: frame.get("type") == "update" and frame.get("buffer") == "primary", timeout=10)
        command(writer, r"printf '\033]133;D;0\a'")
        finished = reader.expect(lambda frame: is_command(frame, "finished"))
        assert finished["commandId"] == started["commandId"], (started, finished)
        reader.no_command(0.3)
        print("COMMAND QA alternate screen does not split one command OK")
    finally:
        reader.close()
        writer.close()


def silence(root):
    reader = OutReader(root)
    writer = in_client(root)
    try:
        command(writer, r"printf '\033]777;preexec;;\007'")
        started = reader.expect(lambda frame: is_command(frame, "started"))
        command(writer, "echo silence-probe")
        frame = reader.expect(lambda frame: is_command(frame, "silence"), timeout=5)
        assert frame["commandId"] == started["commandId"], (started, frame)
        reader.no_command(0.2)
        command(writer, r"printf '\033]777;precmd;;\007'")
        finished = reader.expect(lambda frame: is_command(frame, "finished"))
        assert finished["commandId"] == started["commandId"], (started, finished)
        print("COMMAND QA silence is not command.finished OK")
    finally:
        reader.close()
        writer.close()


def new_reader(root):
    first = OutReader(root)
    writer = in_client(root)
    second = None
    try:
        command(writer, r"printf '\033]777;preexec;;\007'")
        started = first.expect(lambda frame: is_command(frame, "started"))
        second = OutReader(root)
        assert second.initial["type"] == "snapshot", second.initial
        assert "command" not in second.initial
        second.no_command(0.5)
        command(writer, r"printf '\033]777;precmd;;\007'")
        finished = first.expect(lambda frame: is_command(frame, "finished"))
        assert finished["commandId"] == started["commandId"], (started, finished)
        print("COMMAND QA new reader gets no invented command state OK")
    finally:
        first.close()
        writer.close()
        if second:
            second.close()


def clipboard(root):
    # Проверяем буфер обмена сквозь настоящий paste: после copy action
    # вставляем ctrl+shift+v и сверяем строку с точным путём без лишних пробелов.
    client = StreamClient(root)
    try:
        subprocess.run(["xdotool", "key", "ctrl+shift+v"], check=True)

        def pasted(frame):
            return any(line.endswith(root) for line in frame["lines"])

        frame = client.expect(pasted, timeout=5)
        row = next(i for i, line in enumerate(frame["lines"]) if line.endswith(root))
        line = frame["lines"][row]
        # Последний токен строки ровно равен пути: нет мусорного префикса,
        # хвостовых пробелов и переноса части строки.
        assert line.split()[-1] == root, (line, root)
        # Курсор на вставленном тексте: значит путь не был исполнен (нет enter).
        cursor = frame["cursor"]
        assert cursor is not None and cursor["row"] == row, (cursor, row)
        subprocess.run(["xdotool", "key", "ctrl+c"], check=True)
        print("COPYPATH QA pasted clipboard equals exact path without extra whitespace OK")
    finally:
        client.close()


def main():
    mode = sys.argv[1]
    root = sys.argv[2]
    if mode == "osc777":
        osc777(root)
    elif mode == "osc133":
        osc133(root)
    elif mode == "alternate":
        alternate(root)
    elif mode == "silence":
        silence(root)
    elif mode == "new-reader":
        new_reader(root)
    elif mode == "clipboard":
        clipboard(root)
    else:
        raise SystemExit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
