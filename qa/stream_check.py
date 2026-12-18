#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
import json
import os
import select
import socket
import subprocess
import sys
import time
from collections import deque

if "QA_DISPLAY" in os.environ:
    os.environ["DISPLAY"] = os.environ["QA_DISPLAY"]


def read_frame_with_remainder(client, timeout=3):
    client.settimeout(timeout)
    data = bytearray()
    while b"\n" not in data:
        chunk = client.recv(65536)
        if not chunk:
            raise AssertionError("сокет закрылся до кадра")
        data.extend(chunk)
    frame, remainder = bytes(data).split(b"\n", 1)
    return json.loads(frame), remainder


def read_frame(client, timeout=3):
    frame, remainder = read_frame_with_remainder(client, timeout)
    if remainder:
        raise AssertionError("более одного кадра в буфере")
    return frame


def send_json(client, value):
    client.sendall(json.dumps(value).encode() + b"\n")


class StreamClient:
    def __init__(self, root):
        self.root = root
        self.output = socket.socket(socket.AF_UNIX)
        self.output.settimeout(3)
        self.output.connect(root + "/out")
        self.initial, remainder = read_frame_with_remainder(self.output)
        assert self.initial["type"] == "snapshot"
        assert self.initial["seq"] >= 0 and self.initial["epoch"] > 0
        self.buffer = bytearray(remainder)
        self.frames = deque()
        self.input = socket.socket(socket.AF_UNIX)
        self.input.settimeout(3)
        self.input.connect(root + "/in")
        self.updates = []
        self.decode_frames(time.monotonic())

    def close(self):
        self.output.close()
        self.input.close()

    def command(self, command):
        send_json(self.input, {"type": "text", "text": command})
        send_json(self.input, {"type": "key", "key": "enter"})

    def text(self, text):
        send_json(self.input, {"type": "text", "text": text})

    def enter(self):
        send_json(self.input, {"type": "key", "key": "enter"})

    def decode_frames(self, timestamp):
        while b"\n" in self.buffer:
            raw, _, rest = self.buffer.partition(b"\n")
            self.buffer = bytearray(rest)
            frame = json.loads(raw)
            if frame["type"] == "bye":
                raise AssertionError("bye вместо update")
            assert frame["type"] == "update", frame
            assert frame["seq"] > 0 and frame["epoch"] > 0
            self.updates.append((timestamp, frame))
            self.frames.append(frame)

    def read_update(self, timeout):
        deadline = time.monotonic() + timeout
        while True:
            if self.frames:
                return self.frames.popleft()
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError("update не получен до таймаута")
            readable, _, _ = select.select([self.output], [], [], remaining)
            if not readable:
                raise AssertionError("update не получен до таймаута")
            chunk = self.output.recv(65536)
            if not chunk:
                raise AssertionError("out закрылся до update")
            timestamp = time.monotonic()
            self.buffer.extend(chunk)
            self.decode_frames(timestamp)

    def expect(self, predicate, timeout=5):
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError(("ожидаемый update не получен", self.updates[-3:]))
            frame = self.read_update(remaining)
            if predicate(frame):
                return frame

    def quiet(self, duration=0.5):
        if self.frames:
            raise AssertionError(("тихий поток получил кадр", self.frames.popleft()))
        readable, _, _ = select.select([self.output], [], [], duration)
        if readable:
            frame = self.read_update(0.01)
            raise AssertionError(("тихий поток получил кадр", frame))

    def snapshot(self):
        send_json(self.input, {"type": "snapshot", "id": "slow-check"})
        response = read_frame(self.input)
        assert response["id"] == "slow-check"
        assert response["seq"] >= 0 and response["epoch"] > 0
        return response


def has_text(frame, marker):
    return any(marker in line for line in frame["lines"])


def background(left_root, right_root):
    left = StreamClient(left_root)
    right = StreamClient(right_root)
    try:
        right.command("echo BACKGROUND_B_UPDATE")
        update = right.expect(lambda frame: has_text(frame, "BACKGROUND_B_UPDATE"))
        assert update["seq"] > right.initial["seq"]
        left.quiet()
        print("STREAM QA background and A/B isolation OK")
    finally:
        left.close()
        right.close()


def burst(root):
    client = StreamClient(root)
    try:
        client.command("yes | head -c 10000000; echo BURST_''END")
        final = client.expect(
            lambda frame: has_text(frame, "BURST_END") and frame["lines"][-1].rstrip() == ">",
            timeout=15,
        )
        times = [timestamp for timestamp, _ in client.updates]
        duration = times[-1] - times[0]
        count = len(times)
        window_start = 0
        for window_end, timestamp in enumerate(times):
            while timestamp - times[window_start] >= 1.0:
                window_start += 1
            window_count = window_end - window_start + 1
            assert window_count <= 20, ("более 20 кадров в скользящем окне", window_count, timestamp)
        if duration >= 0.4:
            assert count >= 2, (count, duration)
        assert all(later - earlier <= 0.5 for earlier, later in zip(times, times[1:])), ("голодание update", times)
        assert final["seq"] > client.initial["seq"]
        assert all(next_frame["seq"] > frame["seq"] for (_, frame), (_, next_frame) in zip(client.updates, client.updates[1:]))
        client.quiet(0.5)
        print(f"STREAM QA burst OK updates={count} duration={duration:.3f}s")
    finally:
        client.close()


def resize(root, window_id):
    client = StreamClient(root)
    candidates = subprocess.check_output(["xdotool", "search", "--onlyvisible", "--class", "konsole"], text=True).split()
    candidates.append(window_id)
    geometry = None
    for candidate in reversed(candidates):
        try:
            geometry = subprocess.check_output(["xdotool", "getwindowgeometry", "--shell", candidate], text=True, stderr=subprocess.DEVNULL)
            window_id = candidate
            break
        except subprocess.CalledProcessError:
            continue
    if geometry is None:
        print(subprocess.check_output(["xwininfo", "-root", "-tree"], text=True), file=sys.stderr)
        raise AssertionError("ни один XID Konsole не имеет действительной геометрии")
    values = dict(line.split("=", 1) for line in geometry.splitlines() if "=" in line)
    original_width, original_height = values["WIDTH"], values["HEIGHT"]
    try:
        subprocess.run(["xdotool", "windowsize", window_id, "800", "600"], check=True)
        update = client.expect(lambda frame: (frame["columns"], frame["rows"]) != (client.initial["columns"], client.initial["rows"]))
        assert update["columns"] > 0 and update["rows"] > 0
        assert len(update["lines"]) == update["rows"]
        print(f"STREAM QA resize OK columns={update['columns']} rows={update['rows']}")
    finally:
        subprocess.run(["xdotool", "windowsize", window_id, original_width, original_height], check=True)
        client.close()


def nonreading(root, workdir):
    slow = socket.socket(socket.AF_UNIX)
    slow.connect(root + "/out")
    fast = StreamClient(root)
    try:
        fast.command("echo NONREADING_FAST_UPDATE")
        fast.expect(lambda frame: has_text(frame, "NONREADING_FAST_UPDATE"))
        snapshot = fast.snapshot()
        assert snapshot["type"] == "snapshot"
        marker = workdir + "/nonreading-input-ok"
        fast.command(f"touch {marker}")
        deadline = time.monotonic() + 3
        while not os.path.exists(marker) and time.monotonic() < deadline:
            time.sleep(0.05)
        assert os.path.exists(marker), "ввод не выполнен с нечитающим out-клиентом"
        print("STREAM QA nonreading client OK")
    finally:
        fast.close()
        slow.close()


def vim_enter(root, alternate_file):
    client = StreamClient(root)
    try:
        client.command(f"vim -Nu NONE -n {alternate_file}")
        update = client.expect(lambda frame: frame["buffer"] == "alternate" and has_text(frame, "ALT_SCREEN_MARKER"))
        assert update["epoch"] > client.initial["epoch"]
        snapshot = client.snapshot()
        assert snapshot["buffer"] == "alternate", snapshot
        assert isinstance(snapshot["bracketedPaste"], bool), snapshot
        print("STREAM QA vim alternate epoch and in:snapshot buffer OK")
    finally:
        client.close()


def vim_exit(root):
    client = StreamClient(root)
    try:
        # Type ":q" as real keystrokes (xdotool -> widget key events).
        # A text frame would arrive as one bracketed paste (KPLS-47: the
        # plugin wraps text whenever the program enabled bracketed paste),
        # which vim in normal mode inserts as text instead of executing.
        assert client.snapshot()["buffer"] == "alternate"
        subprocess.run(["xdotool", "type", "--delay", "30", ":q"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        update = client.expect(lambda frame: frame["buffer"] == "primary")
        assert update["epoch"] > client.initial["epoch"]
        print("STREAM QA vim primary epoch OK")
    finally:
        client.close()


def detach_live(root, ready_file):
    client = StreamClient(root)
    try:
        with open(ready_file, "w") as ready:
            ready.write(str(client.initial["epoch"]))
        update = client.expect(lambda frame: frame["epoch"] > client.initial["epoch"])
        assert update["seq"] > client.initial["seq"]
        client.command("echo DETACHED_VIEW_MARKER")
        client.expect(lambda frame: has_text(frame, "DETACHED_VIEW_MARKER"))
        print("STREAM QA live detach epoch OK")
    finally:
        client.close()


def detach(root, old_epoch):
    client = StreamClient(root)
    try:
        assert client.initial["epoch"] > int(old_epoch), (client.initial["epoch"], old_epoch)
        client.command("echo DETACHED_VIEW_MARKER")
        update = client.expect(lambda frame: has_text(frame, "DETACHED_VIEW_MARKER"))
        assert update["epoch"] == client.initial["epoch"]
        print("STREAM QA detach epoch OK")
    finally:
        client.close()


def inactive_and_minimized(root, window_id, other_window_id):
    client = StreamClient(root)
    try:
        subprocess.run(["xdotool", "windowfocus", other_window_id], check=True)
        client.command("echo INACTIVE_WINDOW_UPDATE")
        client.expect(lambda frame: has_text(frame, "INACTIVE_WINDOW_UPDATE"))
        subprocess.run(["xdotool", "windowminimize", window_id], check=True)
        client.command("echo MINIMIZED_WINDOW_UPDATE")
        client.expect(lambda frame: has_text(frame, "MINIMIZED_WINDOW_UPDATE"))
        print("STREAM QA inactive and minimized OK")
    finally:
        subprocess.run(["xdotool", "windowmap", window_id], check=False)
        subprocess.run(["xdotool", "windowfocus", other_window_id], check=False)
        client.close()


def epoch(root):
    client = StreamClient(root)
    client.close()
    print(client.initial["epoch"])


def main():
    mode = sys.argv[1]
    if mode == "background":
        background(sys.argv[2], sys.argv[3])
    elif mode == "burst":
        burst(sys.argv[2])
    elif mode == "resize":
        resize(sys.argv[2], sys.argv[3])
    elif mode == "nonreading":
        nonreading(sys.argv[2], sys.argv[3])
    elif mode == "vim-enter":
        vim_enter(sys.argv[2], sys.argv[3])
    elif mode == "vim-exit":
        vim_exit(sys.argv[2])
    elif mode == "detach-live":
        detach_live(sys.argv[2], sys.argv[3])
    elif mode == "detach":
        detach(sys.argv[2], sys.argv[3])
    elif mode == "window":
        inactive_and_minimized(sys.argv[2], sys.argv[3], sys.argv[4])
    elif mode == "epoch":
        epoch(sys.argv[2])
    else:
        raise SystemExit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
