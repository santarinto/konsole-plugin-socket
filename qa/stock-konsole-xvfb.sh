#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# Регрессионный QA для stock Konsole без установки плагина.
# QA_BUILD_DIR обязателен, QA_RUNS задаёт число изолированных прогонов (по умолчанию 3).
# QA_KEEP_TMP=1 сохраняет также файлы успешных прогонов; файлы сбоев сохраняются всегда.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" stock-konsole-xvfb
fi

MODE=plugin
QA_LABEL=QA
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
command -v vim >/dev/null || qa_fail "не найдена команда vim"
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar

snapshot_check_once() {
    python3 - "$1" "$2" <<'PY'
import json
import select
import socket
import sys
import time

root, mode = sys.argv[1:]


def read_frame(client):
    data = bytearray()
    while b"\n" not in data:
        chunk = client.recv(65536)
        if not chunk:
            raise AssertionError("сокет закрылся до snapshot")
        data.extend(chunk)
    frame, remainder = bytes(data).split(b"\n", 1)
    return json.loads(frame), remainder


def out_snapshot():
    client = socket.socket(socket.AF_UNIX)
    client.settimeout(2)
    client.connect(root + "/out")
    frame, remainder = read_frame(client)
    return client, frame, remainder


def settle_out():
    if mode == "basic":
        return
    client = socket.socket(socket.AF_UNIX)
    client.settimeout(2)
    client.connect(root + "/out")
    while select.select([client], [], [], 0.08)[0]:
        if not client.recv(65536):
            break
    client.close()


def validate(frame):
    assert frame["type"] == "snapshot"
    assert frame["columns"] > 0 and frame["rows"] > 0
    assert len(frame["lines"]) == frame["rows"]


def not_ready(message):
    print(f"NOT_READY: {message}", file=sys.stderr)
    raise SystemExit(42)


def validate_remainder(snapshot, remainder):
    parts = remainder.split(b"\n")
    if parts[-1]:
        not_ready("частичный следующий кадр")
    previous_seq = snapshot["seq"]
    for raw in parts[:-1]:
        frame = json.loads(raw)
        assert frame["type"] == "update", ("лишний snapshot в remainder", frame)
        assert frame["seq"] > previous_seq, ("дублирующийся кадр", frame)
        previous_seq = frame["seq"]


settle_out()
first_client, first, remainder = out_snapshot()
validate(first)
if mode != "basic" and remainder:
    validate_remainder(first, remainder)
clients = [first_client]
if mode == "basic":
    second_client, second, second_remainder = out_snapshot()
    clients.append(second_client)
    validate(second)
    assert second == first, "два читателя получили разные снимки"
    assert not remainder and not second_remainder, "тихий экран отправил дополнительный кадр"
    readable, _, _ = select.select(clients, [], [], 0.5)
    assert not readable, "тихий экран отправил дополнительный кадр"

if mode == "trailing":
    if not any("TAIL" in line for line in first["lines"]):
        not_ready("вывод TAIL ещё не появился")
    assert any(line.endswith("TAIL  ") for line in first["lines"]), ("хвостовые пробелы обрезаны", first["lines"])
elif mode == "unicode":
    row = next((i for i, line in enumerate(first["lines"]) if ">中🙂" in line), None)
    if row is None or first["cursor"] != {"row": row, "column": 5}:
        not_ready("Unicode-текст или курсор ещё не обновлён")
elif mode == "combining":
    row = next((i for i, line in enumerate(first["lines"]) if ">e\u0301" in line), None)
    if row is None or first["cursor"] != {"row": row, "column": 2}:
        prompt_lines = [repr(line) for line in first["lines"] if ">" in line]
        not_ready(f"combining row={row} cursor={first['cursor']} prompt-lines={prompt_lines[-2:]}")
elif mode == "scrollback":
    numeric_lines = [int(line) for line in first["lines"] if line.isdigit()]
    if first["cursor"] is not None or not numeric_lines or not all(1 <= line <= 200 for line in numeric_lines) or "SCROLLBACK_END" in first["lines"]:
        not_ready("history ещё не прокрутилась вверх")
elif mode == "scrollback-bottom":
    if first["cursor"] is None or "SCROLLBACK_END" not in first["lines"]:
        not_ready("history ещё не вернулась вниз")
elif mode == "vim":
    text = "\n".join(first["lines"])
    if "ALT_SCREEN_MARKER" not in text or "~" not in text:
        not_ready("alternate screen vim ещё не показан")
elif mode == "focus":
    if not any("DETACHED_VIEW_MARKER" in line for line in first["lines"]):
        not_ready("snapshot ещё не от последнего сфокусированного view")
elif mode == "isolation-left":
    text = "\n".join(first["lines"])
    assert "RIGHT_SPLIT_MARKER" not in text, "снимок левой split-сессии содержит чужой вывод"
    if "LEFT_SPLIT_MARKER" not in text:
        not_ready("вывод левой split-сессии ещё не появился")
elif mode == "isolation-right":
    text = "\n".join(first["lines"])
    assert "LEFT_SPLIT_MARKER" not in text, "снимок правой split-сессии содержит чужой вывод"
    if "RIGHT_SPLIT_MARKER" not in text:
        not_ready("вывод правой split-сессии ещё не появился")

input_client = socket.socket(socket.AF_UNIX)
input_client.settimeout(2)
input_client.connect(root + "/in")
input_client.sendall(json.dumps({"type": "snapshot", "id": mode}).encode() + b"\n")
requested, requested_remainder = read_frame(input_client)
assert not requested_remainder, "in:snapshot вернул лишний кадр"
assert requested.pop("id") == mode
assert requested.pop("buffer") in ("primary", "alternate")
in_paste = requested.pop("bracketedPaste")
out_paste = first.pop("bracketedPaste")
assert isinstance(in_paste, bool) and in_paste == out_paste, (in_paste, out_paste)
if requested != first and requested.get("seq") != first.get("seq"):
    not_ready("снимок изменился между out и in")
assert requested == first, "in:snapshot и out используют разный снимок"
input_client.close()
for client in clients:
    client.close()
print(f"SNAPSHOT QA {mode} OK rows={first['rows']}")
PY
}

snapshot_check() {
    local attempt_log=$TMP_DIR/snapshot-attempt.log rc
    for _ in $(seq 1 "${QA_SNAPSHOT_ATTEMPTS:-30}"); do
        rc=0
        snapshot_check_once "$1" "$2" > "$attempt_log" 2>&1 || rc=$?
        if [[ $rc -eq 0 ]]; then
            cat "$attempt_log"
            return 0
        fi
        if [[ $rc -ne 42 ]]; then
            cat "$attempt_log" >&2
            qa_fail "snapshot $2 нарушил инвариант"
        fi
        qa_check_processes
        sleep 0.1
    done
    cat "$attempt_log" >&2
    qa_fail "snapshot $2 не достиг ожидаемого состояния"
}

stage initial-enable
qa_enable_session 1 1 450 200
[[ $(stat -c %a "$(session_dir 1)") == 700 ]] || qa_fail "права runtime-каталога не 700"
[[ $(stat -c %a "$(session_dir 1)/in") == 600 ]] || qa_fail "права in не 600"
[[ $(stat -c %a "$(session_dir 1)/out") == 600 ]] || qa_fail "права out не 600"
qa_disable_session 1 1 450 200
qa_enable_session 1 1 450 200
shopt -s nullglob
runtime_entries=("$RUNTIME_ROOT"/*)
[[ ${#runtime_entries[@]} -eq 1 ]] || qa_fail "повторное включение создало дубликат"
send_command "$(session_dir 1)" "touch $TMP_DIR/input-ok"
qa_wait_for_path "$TMP_DIR/input-ok"

stage quiet-basic
snapshot_check "$(session_dir 1)" basic
stage snapshots-basic
send_command "$(session_dir 1)" "echo 'TAIL  '"
snapshot_check "$(session_dir 1)" trailing
send_command "$(session_dir 1)" "PS1='>'"
send_text "$(session_dir 1)" "中🙂"
snapshot_check "$(session_dir 1)" unicode
printf '%s\n' '{"type":"key","key":"ctrl-c"}' | socat -t 0.2 - UNIX-CONNECT:"$(session_dir 1)/in"
stage vim-epoch
printf 'ALT_SCREEN_MARKER\n' > "$TMP_DIR/alternate.txt"
python3 "$SCRIPT_DIR/stream_check.py" vim-enter "$(session_dir 1)" "$TMP_DIR/alternate.txt"
snapshot_check "$(session_dir 1)" vim
python3 "$SCRIPT_DIR/stream_check.py" vim-exit "$(session_dir 1)"
qa_wait_until "vim не завершился" qa_foreground_is_shell 1

stage snapshots-scrollback
send_command "$(session_dir 1)" "seq 1 200"
send_command "$(session_dir 1)" "echo SCROLLBACK_END"
snapshot_check "$(session_dir 1)" scrollback-bottom
xdotool_qa key shift+Prior
snapshot_check "$(session_dir 1)" scrollback
xdotool_qa key shift+Next
snapshot_check "$(session_dir 1)" scrollback-bottom
send_text "$(session_dir 1)" $'e\u0301'
snapshot_check "$(session_dir 1)" combining
printf '%s\n' '{"type":"key","key":"ctrl-c"}' | socat -t 0.2 - UNIX-CONNECT:"$(session_dir 1)/in"

stage burst
python3 "$SCRIPT_DIR/stream_check.py" burst "$(session_dir 1)"

stage resize
resize_window_id=$(xdotool_qa getwindowfocus)
python3 "$SCRIPT_DIR/stream_check.py" resize "$(session_dir 1)" "$resize_window_id"

stage nonreading-client
python3 "$SCRIPT_DIR/stream_check.py" nonreading "$(session_dir 1)" "$TMP_DIR"

stage new-tab
qa_new_session 1 2
qa_enable_session 1 2 450 200

stage background-isolation
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
python3 "$SCRIPT_DIR/stream_check.py" background "$(session_dir 1)" "$(session_dir 2)"
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 2

stage initial-split
qa_create_split 1 3
qa_enable_session 1 3 650 200
send_command "$(session_dir 2)" "echo LEFT_SPLIT_MARKER"
send_command "$(session_dir 3)" "echo RIGHT_SPLIT_MARKER"
snapshot_check "$(session_dir 2)" isolation-left
snapshot_check "$(session_dir 3)" isolation-right

stage initial-split-close
start_out "$(session_dir 3)" "$TMP_DIR/out-3.jsonl"
qa_close_session 3
qa_wait_for_bye "$TMP_DIR/out-3.jsonl"
stop_out
[[ -S $(session_dir 2)/in ]] || qa_fail "сессия 2 потеряла in после закрытия split"

stage detach
start_out "$(session_dir 2)" "$TMP_DIR/out-2.jsonl"
detach_ready=$TMP_DIR/detach-live-ready
python3 "$SCRIPT_DIR/stream_check.py" detach-live "$(session_dir 2)" "$detach_ready" &
detach_live_pid=$!
qa_wait_for_path "$detach_ready"
qa_detach_tab
stage detach-epoch
wait "$detach_live_pid"
old_epoch=$(<"$detach_ready")
python3 "$SCRIPT_DIR/stream_check.py" detach "$(session_dir 2)" "$old_epoch"
stage inactive-minimized
python3 "$SCRIPT_DIR/stream_check.py" window "$(session_dir 2)" "$DETACHED_WINDOW_ID" "$WINDOW_ID"
send_command "$(session_dir 2)" "touch $TMP_DIR/detach-input-ok"
qa_wait_for_path "$TMP_DIR/detach-input-ok"
[[ -s $TMP_DIR/out-2.jsonl ]] || qa_fail "out не получил начальный snapshot"
[[ $(<"$TMP_DIR/out-2.jsonl") != *'{"type":"bye"}'* ]] || qa_fail "detach неожиданно закрыл out"
qa_focus_window "$WINDOW_ID"
snapshot_check "$(session_dir 2)" focus

stage close-detached-2
qa_close_session 2
qa_wait_for_bye "$TMP_DIR/out-2.jsonl"
stop_out

stage close-original-1
start_out "$(session_dir 1)" "$TMP_DIR/out-1.jsonl"
qa_close_session 1
qa_wait_for_bye "$TMP_DIR/out-1.jsonl"
stop_out
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=
runtime_entries=("$RUNTIME_ROOT"/*)
[[ ${#runtime_entries[@]} -eq 0 ]] || qa_fail "после выхода остались runtime-каталоги"

printf 'QA OK: stock Konsole, new tab, split isolation, detach, in:text/key/snapshot, out:snapshot, focus, scrollback, combining, vim, Unicode, bye, cleanup\n'
