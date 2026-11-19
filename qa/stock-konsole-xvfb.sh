#!/usr/bin/env bash

# Регрессионный QA для stock Konsole без установки плагина.
# Запуск из корня репозитория: qa/stock-konsole-xvfb.sh
# Требования: Xvfb, xdotool, socat, vim, python3 и уже собранный QA_BUILD_DIR.
# Координаты меню соответствуют окну Konsole, созданному на дисплее 1280x800.
# QA_DISPLAY=:100 меняет дисплей, QA_KEEP_TMP=1 сохраняет временные файлы и логи.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
BUILD_DIR=${QA_BUILD_DIR:-$REPO_ROOT/build-kpls-12}
QA_DISPLAY=${QA_DISPLAY:-:99}
TMP_DIR=$(mktemp -d)
RUNTIME_DIR=$TMP_DIR/runtime
RUNTIME_ROOT=$RUNTIME_DIR/konsole-agent
XVFB_PID=
KONSOLE_PID=
OUT_PID=

fail() {
    printf 'QA FAILED: %s\n' "$*" >&2
    exit 1
}

cleanup() {
    local status=$?
    if [[ $status -ne 0 && -f $TMP_DIR/konsole.log ]]; then
        cat "$TMP_DIR/konsole.log" >&2
    fi
    if [[ -n $OUT_PID ]]; then
        kill "$OUT_PID" 2>/dev/null || true
        wait "$OUT_PID" 2>/dev/null || true
    fi
    if [[ -n $KONSOLE_PID ]]; then
        kill "$KONSOLE_PID" 2>/dev/null || true
        wait "$KONSOLE_PID" 2>/dev/null || true
    fi
    if [[ -n $XVFB_PID ]]; then
        kill "$XVFB_PID" 2>/dev/null || true
        wait "$XVFB_PID" 2>/dev/null || true
    fi
    if [[ ${QA_KEEP_TMP:-0} == 1 ]]; then
        printf 'QA files: %s\n' "$TMP_DIR"
    else
        rm -rf "$TMP_DIR"
    fi
    return "$status"
}
trap cleanup EXIT

for command in Xvfb xdotool socat konsole qdbus6 realpath python3 vim; do
    command -v "$command" >/dev/null || fail "не найдена команда $command"
done
[[ -f $BUILD_DIR/konsoleplugins/konsole_agentsocketsplugin.so ]] || fail "плагин не собран в $BUILD_DIR"

mkdir -p "$TMP_DIR/config" "$TMP_DIR/data" "$TMP_DIR/work" "$RUNTIME_DIR"
chmod 700 "$RUNTIME_DIR"

Xvfb "$QA_DISPLAY" -screen 0 1280x800x24 -nolisten tcp >"$TMP_DIR/xvfb.log" 2>&1 &
XVFB_PID=$!

xdotool_qa() {
    DISPLAY=$QA_DISPLAY xdotool "$@"
}

for _ in {1..50}; do
    if xdotool_qa getdisplaygeometry >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done

env -u WAYLAND_DISPLAY \
    DISPLAY=$QA_DISPLAY \
    QT_PLUGIN_PATH=$BUILD_DIR \
    XDG_RUNTIME_DIR=$RUNTIME_DIR \
    XDG_CONFIG_HOME=$TMP_DIR/config \
    XDG_DATA_HOME=$TMP_DIR/data \
    konsole --separate --builtin-profile --show-menubar --workdir "$TMP_DIR/work" \
    >"$TMP_DIR/konsole.log" 2>&1 &
KONSOLE_PID=$!

WINDOW_ID=
for _ in {1..100}; do
    WINDOW_ID=$(xdotool_qa search --onlyvisible --class konsole 2>/dev/null | head -n 1 || true)
    if [[ -n $WINDOW_ID ]]; then
        break
    fi
    sleep 0.1
done
[[ -n $WINDOW_ID ]] || fail "окно Konsole не появилось"
xdotool_qa windowfocus "$WINDOW_ID"

expected_plugin=$(realpath "$BUILD_DIR/konsoleplugins/konsole_agentsocketsplugin.so")
mapfile -t loaded_plugins < <(awk '$6 ~ /konsole_agentsocketsplugin[.]so$/ {print $6}' "/proc/$KONSOLE_PID/maps" | sort -u)
[[ ${#loaded_plugins[@]} -eq 1 ]] || fail "ожидалась одна загруженная копия плагина, найдено: ${#loaded_plugins[@]}"
[[ ${loaded_plugins[0]} == "$expected_plugin" ]] || fail "загружена другая копия плагина: ${loaded_plugins[0]}"

wait_for_path() {
    for _ in {1..50}; do
        [[ -e $1 ]] && return 0
        sleep 0.1
    done
    fail "не появился путь $1"
}

wait_for_missing() {
    for _ in {1..50}; do
        [[ ! -e $1 ]] && return 0
        sleep 0.1
    done
    fail "путь не удалён: $1"
}

wait_for_bye() {
    for _ in {1..50}; do
        if [[ -f $1 && $(<"$1") == *'{"type":"bye"}'* ]]; then
            return 0
        fi
        sleep 0.1
    done
    fail "bye не получен в $1"
}

start_out() {
    socat -u UNIX-CONNECT:"$1/out" CREATE:"$2" &
    OUT_PID=$!
    sleep 0.3
    kill -0 "$OUT_PID" 2>/dev/null || fail "out-клиент не подключился к $1/out"
}

stop_out() {
    wait "$OUT_PID"
    OUT_PID=
}

send_text() {
    printf '{"type":"text","text":"%s"}\n' "$2" | socat -t 0.2 - UNIX-CONNECT:"$1/in"
}

send_enter() {
    printf '%s\n' '{"type":"key","key":"enter"}' | socat -t 0.2 - UNIX-CONNECT:"$1/in"
}

send_command() {
    send_text "$1" "$2"
    send_enter "$1"
}

snapshot_check() {
    python3 - "$1" "$2" <<'PY'
import json
import select
import socket
import sys

root, mode = sys.argv[1:]


def read_frame(client):
    data = bytearray()
    while b"\n" not in data:
        chunk = client.recv(65536)
        if not chunk:
            raise AssertionError("сокет закрылся до snapshot")
        data.extend(chunk)
    frame, remainder = bytes(data).split(b"\n", 1)
    if remainder:
        raise AssertionError("более одного кадра при чтении snapshot")
    return json.loads(frame)


def out_snapshot():
    client = socket.socket(socket.AF_UNIX)
    client.settimeout(2)
    client.connect(root + "/out")
    return client, read_frame(client)


def validate(frame):
    assert frame["type"] == "snapshot"
    assert frame["columns"] > 0 and frame["rows"] > 0
    assert len(frame["lines"]) == frame["rows"]


first_client, first = out_snapshot()
validate(first)
clients = [first_client]
if mode == "basic":
    second_client, second = out_snapshot()
    clients.append(second_client)
    validate(second)
    assert second == first, "два читателя получили разные снимки"
    readable, _, _ = select.select(clients, [], [], 0.4)
    assert not readable, "тихий экран отправил дополнительный кадр"

if mode == "trailing":
    assert any(line.endswith("TAIL  ") for line in first["lines"]), ("хвостовые пробелы обрезаны", first["lines"])
elif mode == "unicode":
    row = next(i for i, line in enumerate(first["lines"]) if ">中🙂" in line)
    assert first["cursor"] == {"row": row, "column": 5}, first["cursor"]
elif mode == "combining":
    row = next(i for i, line in enumerate(first["lines"]) if ">e\u0301" in line)
    assert first["cursor"] == {"row": row, "column": 2}, first["cursor"]
elif mode == "scrollback":
    assert first["cursor"] is None, "курсор виден при прокрутке history"
    numeric_lines = [int(line) for line in first["lines"] if line.isdigit()]
    assert numeric_lines and all(1 <= line <= 200 for line in numeric_lines), "не показан фрагмент history seq 1 200"
    assert "SCROLLBACK_END" not in first["lines"], "history не прокрутилась вверх"
elif mode == "scrollback-bottom":
    assert first["cursor"] is not None, "курсор не восстановился после возврата к текущему экрану"
    assert "SCROLLBACK_END" in first["lines"], "прокрутка не вернулась вниз"
elif mode == "vim":
    text = "\n".join(first["lines"])
    assert "ALT_SCREEN_MARKER" in text and "~" in text, "не виден alternate screen vim"
elif mode == "focus":
    assert any("DETACHED_VIEW_MARKER" in line for line in first["lines"]), "snapshot не от последнего сфокусированного view"
elif mode == "isolation-left":
    text = "\n".join(first["lines"])
    assert "LEFT_SPLIT_MARKER" in text and "RIGHT_SPLIT_MARKER" not in text, "снимок левой split-сессии содержит чужой вывод"
elif mode == "isolation-right":
    text = "\n".join(first["lines"])
    assert "RIGHT_SPLIT_MARKER" in text and "LEFT_SPLIT_MARKER" not in text, "снимок правой split-сессии содержит чужой вывод"

input_client = socket.socket(socket.AF_UNIX)
input_client.settimeout(2)
input_client.connect(root + "/in")
input_client.sendall(json.dumps({"type": "snapshot", "id": mode}).encode() + b"\n")
requested = read_frame(input_client)
assert requested.pop("id") == mode
assert requested == first, "in:snapshot и out используют разный снимок"
input_client.close()
for client in clients:
    client.close()
print(f"SNAPSHOT QA {mode} OK rows={first['rows']}")
PY
}

# Первая сессия: включение, повторное включение, text и key.
xdotool_qa mousemove 450 200 click 3
sleep 0.2
xdotool_qa mousemove 550 568 click 1
wait_for_path "$RUNTIME_ROOT/1/in"
[[ $(stat -c %a "$RUNTIME_ROOT/1") == 700 ]] || fail "права runtime-каталога не 700"
[[ $(stat -c %a "$RUNTIME_ROOT/1/in") == 600 ]] || fail "права in не 600"
[[ $(stat -c %a "$RUNTIME_ROOT/1/out") == 600 ]] || fail "права out не 600"

xdotool_qa mousemove 450 200 click 3
sleep 0.2
xdotool_qa mousemove 600 575 click 1
wait_for_missing "$RUNTIME_ROOT/1"
xdotool_qa mousemove 450 200 click 3
sleep 0.2
xdotool_qa mousemove 550 568 click 1
wait_for_path "$RUNTIME_ROOT/1/in"
shopt -s nullglob
runtime_entries=("$RUNTIME_ROOT"/*)
[[ ${#runtime_entries[@]} -eq 1 ]] || fail "повторное включение создало дубликат"
send_command "$RUNTIME_ROOT/1" "touch $TMP_DIR/input-ok"
wait_for_path "$TMP_DIR/input-ok"
sleep 0.3
snapshot_check "$RUNTIME_ROOT/1" basic
send_command "$RUNTIME_ROOT/1" "echo 'TAIL  '"
sleep 0.3
snapshot_check "$RUNTIME_ROOT/1" trailing
send_command "$RUNTIME_ROOT/1" "PS1='>'"
sleep 0.3
send_text "$RUNTIME_ROOT/1" "中🙂"
sleep 0.3
snapshot_check "$RUNTIME_ROOT/1" unicode
printf '%s\n' '{"type":"key","key":"ctrl-c"}' | socat -t 0.2 - UNIX-CONNECT:"$RUNTIME_ROOT/1/in"
printf 'ALT_SCREEN_MARKER\n' > "$TMP_DIR/alternate.txt"
send_command "$RUNTIME_ROOT/1" "vim -Nu NONE -n $TMP_DIR/alternate.txt"
sleep 1
snapshot_check "$RUNTIME_ROOT/1" vim
send_text "$RUNTIME_ROOT/1" ":q"
send_enter "$RUNTIME_ROOT/1"
sleep 0.5

send_command "$RUNTIME_ROOT/1" "seq 1 200"
send_command "$RUNTIME_ROOT/1" "echo SCROLLBACK_END"
sleep 0.5
xdotool_qa key shift+Prior
sleep 0.3
snapshot_check "$RUNTIME_ROOT/1" scrollback
xdotool_qa key shift+Next
sleep 0.3
snapshot_check "$RUNTIME_ROOT/1" scrollback-bottom
send_text "$RUNTIME_ROOT/1" $'e\u0301'
sleep 0.3
snapshot_check "$RUNTIME_ROOT/1" combining
printf '%s\n' '{"type":"key","key":"ctrl-c"}' | socat -t 0.2 - UNIX-CONNECT:"$RUNTIME_ROOT/1/in"

# Новая вкладка получает собственное действие и сокеты.
xdotool_qa key ctrl+shift+t
sleep 0.5
xdotool_qa mousemove 450 200 click 3
sleep 0.2
xdotool_qa mousemove 550 568 click 1
wait_for_path "$RUNTIME_ROOT/2/in"

# Split через штатный D-Bus API: отдельная сессия, bye и очистка при закрытии.
view_layout=$(qdbus6 "org.kde.konsole-$KONSOLE_PID" /Windows/1 org.kde.konsole.Window.viewHierarchy | tail -n 1)
[[ $view_layout =~ \[([0-9]+)\] ]] || fail "не удалось определить активный view: $view_layout"
view_id=${BASH_REMATCH[1]}
qdbus6 "org.kde.konsole-$KONSOLE_PID" /Windows/1 org.kde.konsole.Window.createSplit "$view_id" true >/dev/null
sleep 0.5
xdotool_qa mousemove 650 200 click 3
sleep 0.2
xdotool_qa mousemove 750 568 click 1
wait_for_path "$RUNTIME_ROOT/3/in"
send_command "$RUNTIME_ROOT/2" "echo LEFT_SPLIT_MARKER"
send_command "$RUNTIME_ROOT/3" "echo RIGHT_SPLIT_MARKER"
sleep 0.3
snapshot_check "$RUNTIME_ROOT/2" isolation-left
snapshot_check "$RUNTIME_ROOT/3" isolation-right
start_out "$RUNTIME_ROOT/3" "$TMP_DIR/out-3.jsonl"
xdotool_qa mousemove 650 200 click 1
sleep 0.2
xdotool_qa mousemove 895 123 click 1
wait_for_bye "$TMP_DIR/out-3.jsonl"
stop_out
wait_for_missing "$RUNTIME_ROOT/3"
[[ -S $RUNTIME_ROOT/2/in ]] || fail "сессия 2 потеряла in после закрытия split"

# Detach: сессия и out сохраняются, in работает после пересоздания controller.
start_out "$RUNTIME_ROOT/2" "$TMP_DIR/out-2.jsonl"
xdotool_qa mousemove 150 45 click 3
sleep 0.2
xdotool_qa mousemove 220 63 click 1
sleep 1
mapfile -t windows < <(xdotool_qa search --onlyvisible --class konsole)
[[ ${#windows[@]} -ge 2 ]] || fail "detach не создал второе окно"
send_command "$RUNTIME_ROOT/2" "touch $TMP_DIR/detach-input-ok"
wait_for_path "$TMP_DIR/detach-input-ok"
[[ -s $TMP_DIR/out-2.jsonl ]] || fail "out не получил начальный snapshot"
[[ $(<"$TMP_DIR/out-2.jsonl") != *'{"type":"bye"}'* ]] || fail "detach неожиданно закрыл out"
send_command "$RUNTIME_ROOT/2" "echo DETACHED_VIEW_MARKER"
sleep 0.3
xdotool_qa windowfocus "$WINDOW_ID"
sleep 0.3
snapshot_check "$RUNTIME_ROOT/2" focus
send_command "$RUNTIME_ROOT/2" exit
wait_for_bye "$TMP_DIR/out-2.jsonl"
stop_out
wait_for_missing "$RUNTIME_ROOT/2"

# Выгрузка плагина при закрытии последнего окна.
start_out "$RUNTIME_ROOT/1" "$TMP_DIR/out-1.jsonl"
send_command "$RUNTIME_ROOT/1" exit
wait_for_bye "$TMP_DIR/out-1.jsonl"
stop_out
wait_for_missing "$RUNTIME_ROOT/1"
wait "$KONSOLE_PID"
KONSOLE_PID=
runtime_entries=("$RUNTIME_ROOT"/*)
[[ ${#runtime_entries[@]} -eq 0 ]] || fail "после выхода остались runtime-каталоги"

printf 'QA OK: stock Konsole, new tab, split isolation, detach, in:text/key/snapshot, out:snapshot, focus, scrollback, combining, vim, Unicode, bye, cleanup\n'
