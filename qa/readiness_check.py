#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Проверки готовности поведения плагина в изолированном Xvfb."""
import json
import os
import select
import socket
import subprocess
import sys
import threading
import time

if "QA_DISPLAY" in os.environ:
    os.environ["DISPLAY"] = os.environ["QA_DISPLAY"]

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stream_check import StreamClient, has_text  # noqa: E402


def read_line(client, timeout=3):
    client.settimeout(timeout)
    data = bytearray()
    while b"\n" not in data:
        chunk = client.recv(65536)
        if not chunk:
            raise AssertionError("сокет закрылся до кадра")
        data.extend(chunk)
    frame, _, _ = bytes(data).partition(b"\n")
    return json.loads(frame)


def connect_in(root):
    client = socket.socket(socket.AF_UNIX)
    client.settimeout(3)
    client.connect(root + "/in")
    return client


def scroll_isolation(root, other_root):
    source = StreamClient(root)
    other = StreamClient(other_root)
    try:
        # У другой сессии может быть собственный начальный рендер промпта:
        # сначала вычерпываем его, чтобы quiet() проверял именно влияние прокрутки.
        other.frames.clear()
        while select.select([other.output], [], [], 0.5)[0]:
            other.read_update(0.1)
        source.command("seq 1 200; echo SCROLLBACK_END")
        bottom = source.expect(lambda frame: has_text(frame, "SCROLLBACK_END"))

        def numbers(frame):
            return [int(line) for line in frame["lines"] if line.strip().isdigit()]

        bottom_numbers = numbers(bottom)
        assert bottom_numbers, "в нижнем снимке нет номеров scrollback"

        def scrolled_up(frame):
            current = numbers(frame)
            return bool(current) and min(current) < min(bottom_numbers) and not has_text(frame, "SCROLLBACK_END")

        subprocess.run(["xdotool", "key", "shift+Prior"], check=True)
        scrolled = source.expect(scrolled_up)
        assert scrolled["seq"] > bottom["seq"], "прокрутка не увеличила seq"
        other.quiet()
        subprocess.run(["xdotool", "key", "shift+Next"], check=True)
        source.expect(lambda frame: has_text(frame, "SCROLLBACK_END"))
        print("READINESS QA scroll creates update and other session stays isolated OK")
    finally:
        source.close()
        other.close()


def errors(root):
    client = connect_in(root)
    try:
        client.sendall(b"this is not a frame\n")
        bad = read_line(client)
        assert bad == {"type": "error", "code": "bad-request"}, bad
        for forbidden in ("\u0007", "\u202e"):
            client.sendall(json.dumps({"type": "text", "text": f"echo {forbidden}"}).encode() + b"\n")
            control = read_line(client)
            assert control == {"type": "error", "code": "bad-request"}, (repr(forbidden), control)
        client.sendall(b'{"type":"key","key":"no-such-key"}\n')
        unknown = read_line(client)
        assert unknown == {"type": "error", "code": "unknown-key"}, unknown
        print("READINESS QA wire errors bad-request (json, control, bidi)/unknown-key OK")
    finally:
        client.close()


def paste(root):
    client = StreamClient(root)
    try:
        # cat does not enable bracketed paste (DECSET 2004): multiline text must
        # be refused instead of being typed line by line.
        client.command("cat")
        client.expect(lambda frame: True)
        client.input.sendall(json.dumps({"type": "text", "text": "PASTE_ONE\nPASTE_TWO"}).encode() + b"\n")
        error = read_line(client.input)
        assert error == {"type": "error", "code": "paste-unavailable"}, error
        client.input.sendall(json.dumps({"type": "key", "key": "ctrl-c"}).encode() + b"\n")
        time.sleep(0.3)
        screen = client.snapshot()
        assert not has_text(screen, "PASTE_ONE"), "многострочный текст всё-таки ушёл в cat"
        assert not has_text(screen, "PASTE_TWO"), "многострочный текст всё-таки ушёл в cat"
        print("READINESS QA multiline text refused without bracketed paste OK")
    finally:
        client.close()


def busy(root, marker):
    first = connect_in(root)
    second = connect_in(root)
    try:
        busy_frame = read_line(second)
        assert busy_frame == {"type": "error", "code": "busy"}, busy_frame
        second.settimeout(3)
        assert second.recv(65536) == b"", "второй писатель не отключён после busy"
        first.sendall(json.dumps({"type": "text", "text": f"touch {marker}"}).encode() + b"\n")
        first.sendall(b'{"type":"key","key":"enter"}\n')
        deadline = time.monotonic() + 5
        while not os.path.exists(marker) and time.monotonic() < deadline:
            time.sleep(0.05)
        assert os.path.exists(marker), "первый писатель перестал работать после busy"
        print("READINESS QA second writer gets busy and first keeps working OK")
    finally:
        first.close()
        second.close()


def meta_watch(root, window_id):
    path = os.path.join(root, "meta.json")
    stop = threading.Event()
    problems = []
    reads = [0]
    seen_titles = set()
    seen_cwds = set()
    seen_sizes = set()

    def validate(document):
        assert document["version"] == 1, document
        assert isinstance(document["id"], int), document
        assert isinstance(document["title"], str), document
        assert document["columns"] > 0 and document["rows"] > 0, document
        assert document["konsolePid"] > 0, document
        assert "in" in document["channels"] and "out" in document["channels"], document
        assert document["reserved"] == ["err"], document

    def reader():
        while not stop.is_set():
            try:
                with open(path, "rb") as handle:
                    document = json.loads(handle.read())
                validate(document)
                seen_titles.add(document["title"])
                seen_sizes.add((document["columns"], document["rows"]))
                if document.get("cwd"):
                    seen_cwds.add(document["cwd"])
                reads[0] += 1
            except FileNotFoundError:
                problems.append("meta.json исчез во время чтения")
            except Exception as error:  # noqa: BLE001 - отчёт о любой порче
                problems.append(repr(error))

    thread = threading.Thread(target=reader)
    thread.start()
    client = StreamClient(root)
    geometry = subprocess.check_output(["xdotool", "getwindowgeometry", "--shell", window_id], text=True)
    values = dict(line.split("=", 1) for line in geometry.splitlines() if "=" in line)
    original = (values["WIDTH"], values["HEIGHT"])
    try:
        for index in range(8):
            marker = f"META_TITLE_{index}"
            client.command(f"echo -ne '\\033]0;{marker}\\007'")
            deadline = time.monotonic() + 2
            while marker not in seen_titles and time.monotonic() < deadline:
                time.sleep(0.01)
            assert marker in seen_titles, f"заголовок {marker} не наблюдался в meta.json"
            client.command("cd /tmp" if index % 2 else "cd .")
            subprocess.run(["xdotool", "windowsize", window_id, str(760 + index * 10), str(560 + index * 10)], check=True)
            time.sleep(0.25)
    finally:
        stop.set()
        thread.join()
        client.close()
        subprocess.run(["xdotool", "windowsize", window_id, original[0], original[1]], check=False)
    assert reads[0] > 20, f"слишком мало чтений meta.json: {reads[0]}"
    assert not problems, problems[:3]
    assert len(seen_titles) >= 2, sorted(seen_titles)[:5]
    assert any(cwd.startswith("/tmp") for cwd in seen_cwds), sorted(seen_cwds)[:5]
    assert len(seen_sizes) >= 2, sorted(seen_sizes)[:5]
    print(f"READINESS QA concurrent meta.json reads are complete and valid reads={reads[0]} OK")


def main():
    mode = sys.argv[1]
    if mode == "scroll-isolation":
        scroll_isolation(sys.argv[2], sys.argv[3])
    elif mode == "errors":
        errors(sys.argv[2])
    elif mode == "paste":
        paste(sys.argv[2])
    elif mode == "busy":
        busy(sys.argv[2], sys.argv[3])
    elif mode == "meta-watch":
        meta_watch(sys.argv[2], sys.argv[3])
    else:
        raise SystemExit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
