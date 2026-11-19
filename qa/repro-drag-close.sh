#!/usr/bin/env bash

# Регрессионный сценарий: cross-window drag и последовательное закрытие сессий.
# QA_BUILD_DIR выбирает плагин, QA_MODE=stock запускает контроль без плагина.
# QA_DISPLAY меняет Xvfb-дисплей, QA_KEEP_TMP=1 сохраняет временные файлы.
# QA_UPSTREAM_CRASH=1 отключает предварительную активацию для репро upstream SIGSEGV.
# QA_CONTROL_MENU=open-close открывает меню и закрывает его через Esc.
# QA_MODE=stock QA_CONTROL_MENU=stock-readonly дважды переключает штатный Read-Only.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
BUILD_DIR=${QA_BUILD_DIR:-$REPO_ROOT/build-kpls-12}
MODE=${QA_MODE:-plugin}
QA_DISPLAY=${QA_DISPLAY:-:98}
ACTION_DELAY=${QA_ACTION_DELAY:-0.2}
TMP_DIR=$(mktemp -d)
RUNTIME_DIR=$TMP_DIR/runtime
RUNTIME_ROOT=$RUNTIME_DIR/konsole-agent
XVFB_PID=
KONSOLE_PID=
OUT_PID=
read -r -a KONSOLE_LAUNCHER <<< "${KONSOLE_LAUNCHER:-}"

stage() {
    printf 'STAGE %s mode=%s pid=%s\n' "$1" "$MODE" "${KONSOLE_PID:-none}"
}

fail() {
    printf 'REPRO FAILED: %s\n' "$*" >&2
    if [[ ${QA_KEEP_TMP:-0} == 1 ]] && command -v import >/dev/null; then
        DISPLAY=$QA_DISPLAY import -window root "$TMP_DIR/failure.png" 2>/dev/null || true
    fi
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
        printf 'REPRO files: %s\n' "$TMP_DIR"
    else
        rm -rf "$TMP_DIR"
    fi
    return "$status"
}
trap cleanup EXIT

for command in Xvfb xdotool socat konsole qdbus6 realpath; do
    command -v "$command" >/dev/null || fail "не найдена команда $command"
done
[[ $MODE == plugin || $MODE == stock ]] || fail "QA_MODE должен быть plugin или stock"
if [[ $MODE == plugin ]]; then
    [[ -f $BUILD_DIR/konsoleplugins/konsole_agentsocketsplugin.so ]] || fail "плагин не собран в $BUILD_DIR"
fi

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

stage launch
if [[ $MODE == plugin ]]; then
    env -u WAYLAND_DISPLAY \
        DISPLAY=$QA_DISPLAY \
        QT_PLUGIN_PATH=$BUILD_DIR \
        XDG_RUNTIME_DIR=$RUNTIME_DIR \
        XDG_CONFIG_HOME=$TMP_DIR/config \
        XDG_DATA_HOME=$TMP_DIR/data \
        "${KONSOLE_LAUNCHER[@]}" konsole --separate --builtin-profile --show-menubar --show-tabbar --workdir "$TMP_DIR/work" \
        >"$TMP_DIR/konsole.log" 2>&1 &
else
    env -u WAYLAND_DISPLAY -u QT_PLUGIN_PATH \
        DISPLAY=$QA_DISPLAY \
        XDG_RUNTIME_DIR=$RUNTIME_DIR \
        XDG_CONFIG_HOME=$TMP_DIR/config \
        XDG_DATA_HOME=$TMP_DIR/data \
        "${KONSOLE_LAUNCHER[@]}" konsole --separate --builtin-profile --show-menubar --show-tabbar --workdir "$TMP_DIR/work" \
        >"$TMP_DIR/konsole.log" 2>&1 &
fi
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
sleep 0.5
if [[ ${KONSOLE_PID_FROM_CHILD:-0} == 1 ]]; then
    read -r KONSOLE_PID < "/proc/$KONSOLE_PID/task/$KONSOLE_PID/children" || true
    [[ $KONSOLE_PID =~ ^[0-9]+$ ]] || fail "не удалось определить PID Konsole"
fi

mapfile -t loaded_plugins < <(awk '$6 ~ /konsole_agentsocketsplugin[.]so$/ {print $6}' "/proc/$KONSOLE_PID/maps" | sort -u)
printf 'LOADED_PLUGINS mode=%s count=%s paths=%s\n' "$MODE" "${#loaded_plugins[@]}" "${loaded_plugins[*]:-}"
if [[ $MODE == plugin ]]; then
    expected_plugin=$(realpath "$BUILD_DIR/konsoleplugins/konsole_agentsocketsplugin.so")
    [[ ${#loaded_plugins[@]} -eq 1 ]] || fail "ожидалась одна копия плагина"
    [[ ${loaded_plugins[0]} == "$expected_plugin" ]] || fail "загружена другая копия плагина"
else
    [[ ${#loaded_plugins[@]} -eq 0 ]] || fail "stock Konsole загрузил наш плагин"
fi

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
    printf '{"type":"text","text":"%s"}\n%s\n' "$2" '{"type":"key","key":"enter"}' | socat -t 0.2 - UNIX-CONNECT:"$1/in"
}

service=org.kde.konsole-$KONSOLE_PID

wait_dbus_closed() {
    local result
    for _ in {1..50}; do
        result=$(qdbus6 "$service" "/Sessions/$1" org.kde.konsole.Session.processId 2>/dev/null || true)
        [[ ! $result =~ ^[0-9]+$ ]] && return 0
        sleep 0.1
    done
    fail "D-Bus session $1 не закрылась"
}

close_session() {
    if [[ $MODE == plugin ]]; then
        send_command "$RUNTIME_ROOT/$1" exit
        wait_for_missing "$RUNTIME_ROOT/$1"
    else
        case $1 in
            1)
                xdotool_qa windowfocus "$detached_window"
                xdotool_qa mousemove 450 500 click 1
                ;;
            2)
                xdotool_qa windowfocus "$detached_window"
                xdotool_qa mousemove 50 392 click 1
                xdotool_qa mousemove 200 500 click 1
                ;;
            3)
                xdotool_qa windowfocus "$detached_window"
                xdotool_qa mousemove 650 500 click 1
                ;;
        esac
        xdotool_qa type --window "$detached_window" exit
        xdotool_qa key --window "$detached_window" Return
        wait_dbus_closed "$1"
    fi
}

session_command() {
    if [[ $MODE == plugin ]]; then
        send_command "$RUNTIME_ROOT/$1" "$2"
    else
        xdotool_qa windowfocus "${windows[1]}"
        xdotool_qa type --window "${windows[1]}" "$2"
        xdotool_qa key --window "${windows[1]}" Return
    fi
}

enable_session_1() {
    [[ $MODE == plugin ]] || return 0
    xdotool_qa mousemove 450 200 click 3
    sleep "$ACTION_DELAY"
    xdotool_qa key End
    sleep "$ACTION_DELAY"
    xdotool_qa key Return
    wait_for_path "$RUNTIME_ROOT/1/in"
}

enable_session_2() {
    [[ $MODE == plugin ]] || return 0
    xdotool_qa mousemove 450 200 click 3
    sleep "$ACTION_DELAY"
    xdotool_qa key End
    sleep "$ACTION_DELAY"
    xdotool_qa key Return
    wait_for_path "$RUNTIME_ROOT/2/in"
}

enable_session_3() {
    [[ $MODE == plugin ]] || return 0
    xdotool_qa mousemove 650 200 click 1
    sleep "$ACTION_DELAY"
    xdotool_qa mousemove 650 200 click 3
    sleep "$ACTION_DELAY"
    xdotool_qa key End
    sleep "$ACTION_DELAY"
    xdotool_qa key Return
    wait_for_path "$RUNTIME_ROOT/3/in"
}

view_count() {
    local text ids count=1
    text=$(qdbus6 "$service" "/Windows/$1" org.kde.konsole.Window.viewHierarchy | tail -n 1)
    [[ $text =~ \[([0-9|]+)\] ]] || {
        printf '0'
        return 0
    }
    ids=${BASH_REMATCH[1]}
    while [[ $ids == *'|'* ]]; do
        count=$((count + 1))
        ids=${ids#*|}
    done
    printf '%s' "$count"
}

stage initial-enable
enable_session_1

stage new-tab
xdotool_qa key ctrl+shift+t
sleep 0.5
enable_session_2

stage initial-split
view_layout=$(qdbus6 "$service" /Windows/1 org.kde.konsole.Window.viewHierarchy | tail -n 1)
[[ $view_layout =~ \[([0-9]+)\] ]] || fail "не удалось определить активный view: $view_layout"
qdbus6 "$service" /Windows/1 org.kde.konsole.Window.createSplit "${BASH_REMATCH[1]}" true >/dev/null
sleep 0.5
enable_session_3
if [[ $MODE == plugin ]]; then
    start_out "$RUNTIME_ROOT/3" "$TMP_DIR/out-initial-3.jsonl"
fi
xdotool_qa mousemove 650 200 click 1
sleep "$ACTION_DELAY"
xdotool_qa mousemove 895 123 click 1
if [[ $MODE == plugin ]]; then
    wait_for_bye "$TMP_DIR/out-initial-3.jsonl"
    stop_out
    wait_for_missing "$RUNTIME_ROOT/3"
else
    wait_dbus_closed 3
fi

stage detach
if [[ $MODE == plugin ]]; then
    start_out "$RUNTIME_ROOT/2" "$TMP_DIR/out-2.jsonl"
fi
xdotool_qa mousemove 150 92 click 3
sleep "$ACTION_DELAY"
xdotool_qa mousemove 220 110 click 1
sleep 1
mapfile -t windows < <(xdotool_qa search --onlyvisible --class konsole)
[[ ${#windows[@]} -ge 2 ]] || fail "detach не создал второе окно"
session_command 2 "touch $TMP_DIR/detach-input-ok"
wait_for_path "$TMP_DIR/detach-input-ok"

original_window=${windows[0]}
detached_window=${windows[1]}
xdotool_qa windowmove "$original_window" 0 0
xdotool_qa windowmove "$detached_window" 0 300

stage source-split
source_layout=$(qdbus6 "$service" /Windows/1 org.kde.konsole.Window.viewHierarchy | tail -n 1)
[[ $source_layout =~ \[([0-9]+)\] ]] || fail "не удалось определить source view: $source_layout"
qdbus6 "$service" /Windows/1 org.kde.konsole.Window.createSplit "${BASH_REMATCH[1]}" true >/dev/null
sleep 0.5
xdotool_qa windowfocus "$original_window"
enable_session_3

stage target-split
xdotool_qa windowfocus "$detached_window"
sleep "$ACTION_DELAY"
target_layout=$(qdbus6 "$service" /Windows/2 org.kde.konsole.Window.viewHierarchy | tail -n 1)
[[ $target_layout =~ \[([0-9]+)\] ]] || fail "не удалось определить target view: $target_layout"
qdbus6 "$service" /Windows/2 org.kde.konsole.Window.createSplit "${BASH_REMATCH[1]}" true >/dev/null
sleep 0.5

stage drag-drop
xdotool_qa mousemove 50 92 mousedown 1
sleep "$ACTION_DELAY"
xdotool_qa mousemove 100 120
sleep "$ACTION_DELAY"
xdotool_qa mousemove 800 550
sleep 0.5
xdotool_qa mouseup 1
sleep 0.5
source_count=$(view_count 1)
target_count=$(view_count 2)
printf 'DROP_COUNTS source=%s target=%s\n' "$source_count" "$target_count"
[[ $source_count == 0 && $target_count == 2 ]] || fail "drop не дал ожидаемой раскладки"
if [[ $MODE == plugin ]]; then
    [[ -S $RUNTIME_ROOT/1/in && -S $RUNTIME_ROOT/3/in ]] || fail "перенесённая вкладка потеряла сокеты"
fi
# Без предварительной активации открытие меню после cross-window drag
# приводит к upstream SIGSEGV в QToolBarAreaLayoutInfo при закрытии сессий.
if [[ ${QA_UPSTREAM_CRASH:-0} != 1 ]]; then
    xdotool_qa windowfocus "$detached_window"
    xdotool_qa mousemove 650 500 click 1
    sleep "$ACTION_DELAY"
fi

stage verify-drag-menu
case ${QA_CONTROL_MENU:-default} in
    open-close)
        xdotool_qa mousemove 650 500 click 3
        sleep "$ACTION_DELAY"
        xdotool_qa key Escape
        sleep "$ACTION_DELAY"
        ;;
    stock-readonly)
        [[ $MODE == stock ]] || fail "QA_CONTROL_MENU=stock-readonly требует QA_MODE=stock"
        for _ in 1 2; do
            xdotool_qa mousemove 650 500 click 3
            sleep "$ACTION_DELAY"
            xdotool_qa mousemove 735 655 click 1
            sleep "$ACTION_DELAY"
        done
        ;;
    default)
        if [[ $MODE == plugin && ${QA_SKIP_DRAG_MENU:-0} != 1 ]]; then
            xdotool_qa mousemove 650 500 click 3
            sleep "$ACTION_DELAY"
            xdotool_qa key End
            sleep "$ACTION_DELAY"
            xdotool_qa key Return
            wait_for_missing "$RUNTIME_ROOT/3"
            xdotool_qa mousemove 650 500 click 3
            sleep "$ACTION_DELAY"
            xdotool_qa key End
            sleep "$ACTION_DELAY"
            xdotool_qa key Return
            wait_for_path "$RUNTIME_ROOT/3/in"
        fi
        ;;
esac

stage close-moved-3
close_session 3

stage close-detached-2
close_session 2
if [[ $MODE == plugin ]]; then
    stop_out
fi

stage close-detached-4
xdotool_qa windowfocus "$detached_window"
xdotool_qa mousemove 50 392 click 1
xdotool_qa mousemove 650 500 click 1
xdotool_qa type --window "$detached_window" exit
xdotool_qa key --window "$detached_window" Return
sleep 0.5

stage close-original-1
if [[ $MODE == plugin ]]; then
    start_out "$RUNTIME_ROOT/1" "$TMP_DIR/out-1.jsonl"
fi
close_session 1
if [[ $MODE == plugin ]]; then
    stop_out
fi
for _ in {1..50}; do
    kill -0 "$KONSOLE_PID" 2>/dev/null || break
    sleep 0.1
done
if kill -0 "$KONSOLE_PID" 2>/dev/null; then
    fail "Konsole не завершился"
fi
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'REPRO_OK mode=%s\n' "$MODE"
