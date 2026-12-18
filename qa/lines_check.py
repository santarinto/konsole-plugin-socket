#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Проверки opt-in потока lines на живом Konsole в Xvfb."""
import json
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from command_check import OutReader, command, in_client  # noqa: E402


def enable_lines(root):
    client = in_client(root)
    client.sendall(b'{"type":"lines","enabled":true}\n')
    data = b""
    while b"\n" not in data:
        data += client.recv(65536)
    ack = json.loads(data.split(b"\n", 1)[0])
    assert ack["type"] == "lines" and ack["enabled"] is True, ack
    return client, ack


def collect(reader, duration):
    frames = []
    deadline = time.monotonic() + duration
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return frames
        try:
            frames.append(reader.next_frame(remaining))
        except AssertionError:
            return frames


def lines_of(frames):
    rows = []
    for frame in frames:
        if frame.get("type") == "lines":
            rows.extend(frame["lines"])
    return rows


def gaps_of(frames):
    return [frame for frame in frames if frame.get("type") == "gap"]


def check_contiguous(rows):
    assert rows, "lines не получены"
    for previous, current in zip(rows, rows[1:]):
        assert current["index"] == previous["index"] + 1, (previous["index"], current["index"])
    assert len({row["index"] for row in rows}) == len(rows), "дубликаты индексов"


def basic(root):
    reader = OutReader(root)
    client, ack = enable_lines(root)
    try:
        command(client, "seq 1 20")
        rows = lines_of(collect(reader, 3))
        check_contiguous(rows)
        texts = [row["text"].strip() for row in rows]
        for number in range(1, 21):
            assert str(number) in texts, (number, texts[-5:])
        assert not gaps_of(collect(reader, 0.3))
        assert rows[0]["index"] >= ack["head"], (rows[0], ack)
        print("LINES QA append-only ordered lines without duplicates OK")
    finally:
        reader.close()
        client.close()


def new_reader(root):
    first = OutReader(root)
    client, ack = enable_lines(root)
    second = None
    try:
        command(client, "seq 1 20")
        old = lines_of(collect(first, 2))
        assert old, "первый читатель не получил lines"
        second = OutReader(root)
        command(client, "seq 100 120")
        rows = lines_of(collect(second, 2))
        check_contiguous(rows)
        texts = {row["text"].strip() for row in rows}
        assert not texts & {str(n) for n in range(1, 21)}, ("новый читатель получил старую history", sorted(texts)[:5])
        assert not any("seq 1 20" in text for text in texts), ("новый читатель получил старую команду", sorted(texts)[:5])
        print("LINES QA new reader starts at head without old history OK")
    finally:
        first.close()
        client.close()
        if second:
            second.close()


def gap_resize(root):
    reader = OutReader(root)
    client, _ = enable_lines(root)
    try:
        command(client, "seq 1 10")
        collect(reader, 1)
        window = subprocess.check_output(["xdotool", "getwindowfocus"], text=True).strip()
        geometry = dict(line.split("=", 1) for line in subprocess.check_output(["xdotool", "getwindowgeometry", "--shell", window], text=True).splitlines() if "=" in line)
        subprocess.run(["xdotool", "windowsize", window, "900", "640"], check=True)
        frames = collect(reader, 3)
        gaps = gaps_of(frames)
        assert any(gap["reason"] == "resize" for gap in gaps), [gap["reason"] for gap in gaps]
        gap_index = frames.index(next(frame for frame in frames if frame.get("type") == "gap" and frame["reason"] == "resize"))
        assert any(frame.get("type") == "update" for frame in frames[gap_index:]), "после gap нет полного update"
        subprocess.run(["xdotool", "windowsize", window, geometry["WIDTH"], geometry["HEIGHT"]], check=True)
        print("LINES QA resize produces gap and full update OK")
    finally:
        reader.close()
        client.close()


def gap_clear(root):
    reader = OutReader(root)
    client, _ = enable_lines(root)
    try:
        command(client, "seq 1 50")
        collect(reader, 1)
        command(client, "clear")
        frames = collect(reader, 3)
        gaps = gaps_of(frames)
        assert gaps, "clear не дал gap"
        assert gaps[0]["reason"] in {"non-append", "history-drop", "reset", "screen-change"}, gaps[0]
        gap_index = frames.index(gaps[0])
        updates = [frame for frame in frames[gap_index:] if frame.get("type") == "update"]
        assert updates, "после gap нет полного update"
        before = [frame["seq"] for frame in frames[:gap_index] if frame.get("type") == "update"]
        assert not before or updates[0]["seq"] > max(before), "resync update не получил новый seq"
        print(f"LINES QA clear produces explicit gap ({gaps[0]['reason']}) and fresh update OK")
    finally:
        reader.close()
        client.close()


def gap_reset(root):
    reader = OutReader(root)
    client, _ = enable_lines(root)
    try:
        command(client, "seq 1 50")
        collect(reader, 1)
        # RIS: сброс экрана и терминала, history при этом не обязана исчезать.
        client.sendall(json.dumps({"type": "text", "text": "printf '\\033c'"}).encode() + b"\n")
        client.sendall(b'{"type":"key","key":"enter"}\n')
        frames = collect(reader, 3)
        gaps = gaps_of(frames)
        assert gaps, "reset не дал gap"
        gap_index = frames.index(gaps[0])
        assert any(frame.get("type") == "update" for frame in frames[gap_index:]), "после gap нет полного update"
        print(f"LINES QA reset (RIS) produces explicit gap ({gaps[0]['reason']}) and update OK")
    finally:
        reader.close()
        client.close()


def alternate(root):
    reader = OutReader(root)
    client, _ = enable_lines(root)
    try:
        command(client, "printf ALT >/tmp/kpls14-alt")
        collect(reader, 0.5)
        command(client, "vim -Nu NONE -n /tmp/kpls14-alt")
        reader.expect(lambda frame: frame.get("type") == "update" and frame.get("buffer") == "alternate", timeout=10)
        assert not lines_of(collect(reader, 1)), "alternate screen дал lines"
        # Real keystrokes, not a text frame: a bracketed paste ":q" would be
        # inserted by vim in normal mode instead of executing (KPLS-47).
        subprocess.run(["xdotool", "type", "--delay", "30", ":q"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        reader.expect(lambda frame: frame.get("type") == "update" and frame.get("buffer") == "primary", timeout=10)
        frames = collect(reader, 2)
        assert gaps_of(frames), "возврат на primary не дал gap"
        print("LINES QA alternate screen has no lines and return produces gap OK")
    finally:
        reader.close()
        client.close()


def slow(root, marker):
    reader = OutReader(root)
    client, _ = enable_lines(root)
    try:
        # Не читаем out, пока идёт крупный вывод: очередь клиента должна
        # переполниться и дать явный gap, а не молчаливую потерю.
        command(client, "seq 1 200000")
        time.sleep(2)
        frames = collect(reader, 25)
        gap_positions = [i for i, frame in enumerate(frames) if frame.get("type") == "gap"]
        assert gap_positions, "медленный клиент не получил gap"
        first = gap_positions[0]
        assert any(frame.get("type") == "update" for frame in frames[first:]), "после gap нет update"
        command(client, f"touch {marker}")
        deadline = time.monotonic() + 5
        while not os.path.exists(marker) and time.monotonic() < deadline:
            time.sleep(0.05)
        assert os.path.exists(marker), "GUI заблокирован медленным читателем"
        print("LINES QA slow client gets gap then update, GUI stays responsive OK")
    finally:
        reader.close()
        client.close()


def main():
    mode = sys.argv[1]
    root = sys.argv[2]
    if mode == "basic":
        basic(root)
    elif mode == "new-reader":
        new_reader(root)
    elif mode == "gap-resize":
        gap_resize(root)
    elif mode == "gap-clear":
        gap_clear(root)
    elif mode == "gap-reset":
        gap_reset(root)
    elif mode == "alternate":
        alternate(root)
    elif mode == "slow":
        slow(root, sys.argv[3])
    else:
        raise SystemExit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
