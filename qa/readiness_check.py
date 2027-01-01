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
from stream_check import StreamClient, has_text, send_json  # noqa: E402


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
        assert client.snapshot()["bracketedPaste"] is False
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


def protocol_extensions(root):
    client = StreamClient(root)
    try:
        # The typed command must not contain HISTORY_END, or the echo of the
        # command line satisfies expect() before seq finishes.
        client.command("seq 1 200; echo HISTORY_''END")
        client.expect(lambda frame: has_text(frame, "HISTORY_END"))

        send_json(client.input, {"type": "snapshot", "id": "history", "history": 150})
        snapshot = read_line(client.input)
        assert snapshot["id"] == "history"
        assert snapshot["buffer"] == "primary", snapshot
        assert isinstance(snapshot["bracketedPaste"], bool), snapshot
        history = snapshot["history"]
        rows = history["lines"]
        assert len(rows) == 150, history
        assert rows[0]["index"] + len(rows) == history["next"], history
        assert [row["index"] for row in rows] == list(range(rows[0]["index"], history["next"])), history
        assert all(isinstance(row["wrapped"], bool) for row in rows), history
        assert any(row["text"].strip() == "52" for row in rows), history
        assert any(row["text"].strip() == "200" for row in rows), history
        assert any("HISTORY_END" in row["text"] for row in rows), history

        send_json(client.input, {"type": "text", "text": ""})
        assert not select.select([client.input], [], [], 0.15)[0], "text without an id received a reply"
        send_json(client.input, {"type": "text", "text": "", "id": "text-ack"})
        assert read_line(client.input) == {"type": "ok", "id": "text-ack"}
        send_json(client.input, {"type": "key", "key": "enter", "id": "key-ack"})
        assert read_line(client.input) == {"type": "ok", "id": "key-ack"}

        client.command("printf '\\033[?2004h'")
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            send_json(client.input, {"type": "snapshot", "id": "paste-mode"})
            current = read_line(client.input)
            if current["bracketedPaste"] is True:
                break
            time.sleep(0.05)
        assert current["bracketedPaste"] is True, current
        client.command("printf '\\033[?2004l'")
        print("READINESS QA metadata/input ack/paste state/scrollback history OK")
    finally:
        client.close()


def meta_watch(root, window_id, service):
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
        assert document["framing"] == "ndjson", document
        assert isinstance(document["bracketedPaste"], bool), document
        assert "animal" in document, document
        assert document["animal"] is None or document["animal"] in ANIMALS, document
        assert isinstance(document["windowId"], int) and document["windowId"] > 0, document
        docs = document["docs"]
        assert os.path.isabs(docs["readme"]) and os.path.isfile(docs["readme"]), docs
        assert os.path.isabs(docs["quickstart"]) and os.path.isfile(docs["quickstart"]), docs
        assert docs["url"].startswith("https://github.com/santarinto/konsole-plugin-socket/"), docs
        assert docs["quickstartUrl"].endswith("/docs/agent-quickstart.md"), docs
        assert document["in"]["frames"] == ["text", "key", "snapshot", "lines"], document
        assert len(document["in"]["hints"]) >= 3, document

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
            subprocess.run(
                ["qdbus6", service, "/Sessions/1", "org.kde.konsole.Session.setTitle", "1", marker],
                check=True,
            )
            # The D-Bus setTitle overload rewrites the title formats after
            # emitting the change, so meta.json picks the marker up on the
            # next screen output (with the animal format applied by default
            # there is no output until we run something).
            client.command("cd /tmp" if index % 2 else "cd .")
            deadline = time.monotonic() + 2
            while marker not in seen_titles and time.monotonic() < deadline:
                time.sleep(0.01)
            assert marker in seen_titles, f"title {marker} was not observed in meta.json"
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


# Keep in sync with AgentRuntime::animalNames() in src/agentruntime.cpp.
ANIMALS = {
    "fox", "owl", "lynx", "wolf", "bear", "deer", "hare", "crow", "raven", "finch",
    "otter", "badger", "mole", "vole", "shrew", "stoat", "weasel", "mink", "lark",
    "wren", "robin", "heron", "crane", "ibis", "kite", "hawk", "falcon", "kestrel",
    "merlin", "buzzard", "harrier", "osprey",
}


def _meta_title(root):
    with open(root + "/meta.json") as meta_file:
        return json.load(meta_file).get("title", "")


def _meta_animal(root):
    with open(root + "/meta.json") as meta_file:
        meta = json.load(meta_file)
    assert "animal" in meta, meta
    return meta["animal"]


def _animal_token(title):
    return title.split(" — ")[0] if " — " in title else ""


def animal_title(root, mode, other=None):
    deadline = time.monotonic() + 5
    title = ""
    token = ""
    meta_animal = None
    other_title = ""
    other_token = ""
    other_animal = None
    while time.monotonic() < deadline:
        title = _meta_title(root)
        token = _animal_token(title)
        meta_animal = _meta_animal(root)
        if mode == "pair":
            other_title = _meta_title(other)
            other_token = _animal_token(other_title)
            other_animal = _meta_animal(other)
            if (
                token in ANIMALS
                and other_token in ANIMALS
                and meta_animal == token
                and other_animal == other_token
            ):
                break
        elif mode == "on" and token in ANIMALS and meta_animal == token:
            break
        elif mode == "off" and title and token not in ANIMALS and meta_animal is None:
            break
        time.sleep(0.1)
    else:
        raise AssertionError(
            f"animal title mode={mode} not reached, meta title={title!r} animal={meta_animal!r} "
            f"other={other_title!r} other_animal={other_animal!r}"
        )
    if mode == "pair":
        assert token != other_token, (title, other_title)
        assert meta_animal == token and other_animal == other_token, (meta_animal, other_animal)
        print(f"READINESS QA animal tab titles unique OK: {title!r} vs {other_title!r} animal={meta_animal!r}/{other_animal!r}")
        return
    if mode == "on":
        assert title.startswith(token + " — "), title
        assert meta_animal == token, meta_animal
    else:
        assert meta_animal is None, meta_animal
        assert not any(title.startswith(animal + " — ") for animal in ANIMALS), title
    print(f"READINESS QA animal tab title mode={mode} OK: {title!r} animal={meta_animal!r}")


def animal_displayed(root, service, window_id):
    # Immediately after enabling (the caller sends no input to this session):
    # the displayed title and the window caption must already carry the animal
    # prefix, not just meta.json's format-derived title. The meta token only
    # identifies which animal to expect; the assertions read what Konsole shows.
    deadline = time.monotonic() + 5
    meta = {}
    token = ""
    while time.monotonic() < deadline:
        meta = json.load(open(root + "/meta.json"))
        token = _animal_token(meta.get("title", ""))
        if token in ANIMALS:
            break
        time.sleep(0.05)
    assert token in ANIMALS, meta.get("title")
    displayed = subprocess.check_output(
        ["qdbus6", service, f"/Sessions/{meta['sessionId']}", "org.kde.konsole.Session.title", "1"],
        text=True,
    ).strip()
    assert displayed.startswith(token + " — "), displayed
    try:
        caption = subprocess.check_output(["xdotool", "getwindowtitle", window_id], text=True).strip()
    except subprocess.CalledProcessError:
        # Legacy WM_NAME is latin-1 and cannot hold the em dash; the UTF-8
        # _NET_WM_NAME property is what window managers actually show.
        prop = subprocess.check_output(["xprop", "-id", window_id, "_NET_WM_NAME"], text=True).strip()
        caption = prop.split("=", 1)[1].strip().strip('"')
    assert caption.startswith(token + " — "), caption
    print(f"READINESS QA animal displayed title OK: {displayed!r} caption={caption!r}")


def _read_meta(root):
    with open(os.path.join(root, "meta.json")) as meta_file:
        return json.load(meta_file)


def _session_title(service, session_id):
    return subprocess.check_output(
        ["qdbus6", service, f"/Sessions/{session_id}", "org.kde.konsole.Session.title", "1"],
        text=True,
    ).strip()


def _assert_no_animal_prefix(title):
    assert not any(title.startswith(animal + " — ") for animal in ANIMALS), title


def wait_displayed_title(service, session_id, marker):
    deadline = time.monotonic() + 5
    title = ""
    while time.monotonic() < deadline:
        title = _session_title(service, session_id)
        if marker in title:
            break
        time.sleep(0.05)
    else:
        raise AssertionError(f"displayed title did not become {marker!r}: {title!r}")
    _assert_no_animal_prefix(title)
    print(f"READINESS QA manual displayed title OK: {title!r}")
    return title


def wait_meta_rename(root, marker, expected_animal):
    deadline = time.monotonic() + 8
    meta = {}
    while time.monotonic() < deadline:
        try:
            meta = _read_meta(root)
        except (FileNotFoundError, json.JSONDecodeError):
            time.sleep(0.05)
            continue
        animal_ok = meta.get("animal") is None if expected_animal == "none" else meta.get("animal") in ANIMALS
        title = meta.get("title", "")
        if animal_ok and marker in title:
            _assert_no_animal_prefix(title)
            print(
                f"READINESS QA manual meta rename OK: title={title!r} animal={meta.get('animal')!r}"
            )
            return meta
        time.sleep(0.05)
    raise AssertionError(
        f"manual meta rename {marker!r} animal={expected_animal!r} not reached: {meta!r}"
    )


def check_meta_rename_failed(root, old_animal, marker):
    meta = _read_meta(root)
    assert meta.get("animal") == old_animal, meta
    assert marker not in meta.get("title", ""), meta
    print(f"READINESS QA read-only meta write failure retained old file OK: {meta.get('title')!r}")


def _finish_dbus_manual_rename(root, service, session_id, marker, old_animal, method):
    meta = wait_meta_rename(root, marker, "none")
    displayed = wait_displayed_title(service, session_id, marker)
    # Trigger unrelated metadata updates; the released animal must not return
    # and the manual title must remain intact.
    stream = StreamClient(root)
    try:
        stream.command("true")
    finally:
        stream.close()
    time.sleep(0.3)
    meta_after = _read_meta(root)
    displayed_after = _session_title(service, session_id)
    assert meta_after.get("animal") is None, meta_after
    assert marker in meta_after.get("title", ""), meta_after
    _assert_no_animal_prefix(meta_after.get("title", ""))
    assert marker in displayed_after, displayed_after
    _assert_no_animal_prefix(displayed_after)
    print(
        f"READINESS QA live DBus manual rename({method}) released animal OK: "
        f"old={old_animal!r} title={displayed_after!r} meta_title={meta_after.get('title')!r}"
    )


def animal_rename_dbus(root, service, session_id, marker):
    meta = _read_meta(root)
    old_animal = meta.get("animal")
    assert old_animal in ANIMALS, meta
    subprocess.run(
        ["qdbus6", service, f"/Sessions/{session_id}", "org.kde.konsole.Session.setTitle", "1", marker],
        check=True,
    )
    _finish_dbus_manual_rename(root, service, session_id, marker, old_animal, "setTitle")


def animal_rename_dbus_format(root, service, session_id, marker):
    meta = _read_meta(root)
    old_animal = meta.get("animal")
    assert old_animal in ANIMALS, meta
    subprocess.run(
        [
            "qdbus6",
            service,
            f"/Sessions/{session_id}",
            "org.kde.konsole.Session.setTabTitleFormat",
            "0",
            marker,
        ],
        check=True,
    )
    _finish_dbus_manual_rename(root, service, session_id, marker, old_animal, "setTabTitleFormat")


def before_enable_manual_title(root, service, session_id, marker):
    deadline = time.monotonic() + 5
    meta = {}
    while time.monotonic() < deadline:
        try:
            meta = _read_meta(root)
        except (FileNotFoundError, json.JSONDecodeError):
            time.sleep(0.05)
            continue
        if marker in meta.get("title", ""):
            break
        time.sleep(0.05)
    else:
        raise AssertionError(f"pre-enable manual title not in meta: {meta!r}")
    assert meta.get("animal") is None, meta
    _assert_no_animal_prefix(meta.get("title", ""))
    displayed = _session_title(service, session_id)
    assert marker in displayed, displayed
    _assert_no_animal_prefix(displayed)
    print(
        f"READINESS QA before-enable manual title left alone OK: displayed={displayed!r} "
        f"meta_title={meta.get('title')!r} animal={meta.get('animal')!r}"
    )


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
    elif mode == "protocol-extensions":
        protocol_extensions(sys.argv[2])
    elif mode == "animal-title":
        animal_title(sys.argv[2], sys.argv[3], sys.argv[4] if len(sys.argv) > 4 else None)
    elif mode == "animal-displayed":
        animal_displayed(sys.argv[2], sys.argv[3], sys.argv[4])
    elif mode == "meta-watch":
        meta_watch(sys.argv[2], sys.argv[3], sys.argv[4])
    elif mode == "wait-displayed-title":
        wait_displayed_title(sys.argv[2], sys.argv[3], sys.argv[4])
    elif mode == "wait-meta-rename":
        wait_meta_rename(sys.argv[2], sys.argv[3], sys.argv[4])
    elif mode == "check-meta-rename-failed":
        check_meta_rename_failed(sys.argv[2], sys.argv[3], sys.argv[4])
    elif mode == "animal-rename-dbus":
        animal_rename_dbus(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5])
    elif mode == "animal-rename-dbus-format":
        animal_rename_dbus_format(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5])
    elif mode == "before-enable-manual-title":
        before_enable_manual_title(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5])
    else:
        raise SystemExit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
