#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# KPLS-51: Plugins -> Agent sockets toggle for the active pane, its checkmark
# sync, configurable shortcut (unassigned by default) and multi-window/pane
# isolation, with a mouse-tracking TUI in the foreground.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" menu-toggle-xvfb
fi

MODE=plugin
QA_LABEL=MENU-TOGGLE
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar

click_window_word() {
    local window=$1 needle=$2 base=$TMP_DIR/word-$RANDOM shot scaled tsv geometry win_x win_y coords
    shot=$base.png scaled=$base-3x.png tsv=$base
    DISPLAY=$QA_DISPLAY import -window "$window" "$shot"
    convert "$shot" -resize 300% "$scaled"
    tesseract "$scaled" "$tsv" -l rus+eng tsv 2>/dev/null
    geometry=$(xdotool_qa getwindowgeometry --shell "$window")
    win_x=$(awk -F= '$1 == "X" { print $2 }' <<< "$geometry")
    win_y=$(awk -F= '$1 == "Y" { print $2 }' <<< "$geometry")
    coords=$(python3 - "$tsv.tsv" "$needle" "$win_x" "$win_y" <<'PY'
import csv
import sys

path, needle, win_x, win_y = sys.argv[1:]
win_x, win_y = int(win_x), int(win_y)
with open(path, newline="") as handle:
    rows = list(csv.DictReader(handle, delimiter="\t", quoting=csv.QUOTE_NONE))
found = [row for row in rows if row["text"].strip().lower() == needle.lower() and row["text"].strip()]
if len(found) != 1:
    raise SystemExit(f"expected one {needle!r}, got {len(found)}")
row = found[0]
x = win_x + int((int(row["left"]) + int(row["width"]) / 2) / 3)
y = win_y + int((int(row["top"]) + int(row["height"]) / 2) / 3)
print(x, y)
PY
)
    xdotool_qa mousemove $coords click 1
}

open_plugins_menu() {
    local before after
    before=$(qa_visible_windows)
    click_window_word "$WINDOW_ID" "Plugins"
    MENU_WINDOW_ID=
    for _ in $(seq 1 "${QA_WAIT_ATTEMPTS:-100}"); do
        after=$(qa_visible_windows)
        MENU_WINDOW_ID=$(comm -13 <(printf '%s\n' "$before") <(printf '%s\n' "$after") | head -n 1)
        [[ -n $MENU_WINDOW_ID ]] && return 0
        qa_check_processes
        sleep 0.1
    done
    qa_fail "меню Plugins не открылось"
}

menu_agent_sockets_checked() {
    local base=$TMP_DIR/checked-$RANDOM shot scaled tsv coords crop_w crop_h crop_y dark
    shot=$base.png scaled=$base-3x.png tsv=$base
    sleep "${QA_ACTION_DELAY:-0.2}"
    DISPLAY=$QA_DISPLAY import -window "$MENU_WINDOW_ID" "$shot"
    convert "$shot" -resize 300% "$scaled"
    tesseract "$scaled" "$tsv" -l rus+eng tsv 2>/dev/null
    coords=$(python3 - "$tsv.tsv" <<'PY'
import csv
import sys

with open(sys.argv[1], newline="") as handle:
    rows = list(csv.DictReader(handle, delimiter="\t", quoting=csv.QUOTE_NONE))
agent = [row for row in rows if row["text"].strip() == "Agent" and row["text"].strip()]
sockets = [row for row in rows if row["text"].strip() == "sockets" and row["text"].strip()]
if len(agent) != 1 or not sockets:
    raise SystemExit(f"Agent sockets item not found: agent={len(agent)} sockets={len(sockets)}")
a = agent[0]
sl = int(a["left"])
st = int(a["top"])
sb = st + int(a["height"])
closest = min(sockets, key=lambda row: abs(int(row["top"]) - st))
sl = min(sl, int(closest["left"]))
st = min(st, int(closest["top"]))
sb = max(sb, int(closest["top"]) + int(closest["height"]))
crop_w = max(1, sl // 3 - 4)
crop_y = max(0, st // 3 - 3)
crop_h = max(1, (sb - st) // 3 + 8)
print(crop_w, crop_h, crop_y)
PY
)
    read -r crop_w crop_h crop_y <<< "$coords"
    dark=$(convert "$shot" -crop "${crop_w}x${crop_h}+0+${crop_y}" -colorspace Gray -threshold 60% -format '%[fx:1-mean]' info:)
    python3 -c 'import sys; print(1 if float(sys.argv[1]) > 0.01 else 0)' "$dark"
}

assert_menu_state() {
    local expected=$1 actual
    actual=$(menu_agent_sockets_checked)
    [[ $actual == "$expected" ]] || qa_fail "галочка Agent sockets: ожидалось $expected, получено $actual"
}

menu_toggle_active() {
    open_plugins_menu
    qa_click_menu_item "Agent sockets"
    qa_wait_until "меню не закрылось после Agent sockets" qa_menu_closed
}

existing_session_dir() {
    local id=$1 entry meta_id
    if [[ -d $RUNTIME_ROOT ]]; then
        for entry in "$RUNTIME_ROOT"/*; do
            [[ -d $entry ]] || continue
            [[ -f $entry/meta.json ]] || continue
            meta_id=$(python3 -c 'import json, sys
try:
    print(json.load(open(sys.argv[1])).get("id", ""))
except Exception:
    pass' "$entry/meta.json" 2>/dev/null) || meta_id=
            if [[ $meta_id == "$id" ]]; then
                printf '%s\n' "$entry"
                return 0
            fi
        done
    fi
}

wait_session_enabled() {
    local session=$1
    qa_wait_until "сокеты сессии $session не включились" qa_session_in_ready "$session"
}

press_hotkey() {
    local window=$1
    qa_focus_window "$window"
    xdotool_qa key --clearmodifiers ctrl+alt+a
}

right_click_count() {
    python3 - "$TMP_DIR/work/fake-tui.log" <<'PY'
import re
import sys

raw = bytearray()
try:
    with open(sys.argv[1], "rb") as handle:
        for line in handle:
            parts = line.rstrip(b"\n").split(b" ", 2)
            if len(parts) == 3 and parts[1] == b"DATA":
                raw.extend(bytes.fromhex(parts[2].decode()))
except FileNotFoundError:
    pass
print(len(re.findall(rb"\x1b\[<2;\d+;\d+M", raw)))
PY
}

# Phase 1: no saved shortcut, mouse-tracking TUI, Plugins menu and split panes.
stage initial-menu
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
qa_session_command 1 "python3 $SCRIPT_DIR/fake_mouse_tui.py $TMP_DIR/work/fake-tui.log"
qa_wait_until "fake TUI не написал ready" sh -c 'grep -q "<ready>" "$1" 2>/dev/null' _ "$TMP_DIR/work/fake-tui.log"
sleep 0.3
open_plugins_menu
qa_menu_has_item "Agent sockets" || qa_fail "в Plugins нет Agent sockets"
assert_menu_state 0
qa_close_menu

stage default-shortcut-unassigned
before_count=$(right_click_count)
xdotool_qa mousemove 450 200 click 3
sleep 0.4
after_count=$(right_click_count)
[[ $after_count -gt $before_count ]] || qa_fail "обычный правый клик не дошёл до mouse-tracking TUI"
[[ -z $(existing_session_dir 1) ]] || qa_fail "TUI right click открыл меню или включил сокеты"
xdotool_qa key --clearmodifiers ctrl+alt+a
sleep 0.5
[[ -z $(existing_session_dir 1) ]] || qa_fail "Ctrl+Alt+A сработал без назначенного хоткея"

stage menu-enable-with-tui
qa_focus_window "$WINDOW_ID"
menu_toggle_active
wait_session_enabled 1
[[ -f $(session_dir 1)/meta.json ]] || qa_fail "meta.json не создан"
open_plugins_menu
assert_menu_state 1
dir1=$(existing_session_dir 1)
[[ -n $dir1 ]] || qa_fail "не найден каталог сессии 1 перед выключением"
qa_click_menu_item "Agent sockets"
qa_wait_until "меню не закрылось после выключения" qa_menu_closed
qa_wait_for_missing "$dir1"
[[ ! -e $dir1 ]] || qa_fail "каталог не удалён после выключения"
open_plugins_menu
assert_menu_state 0
qa_click_menu_item "Agent sockets"
qa_wait_until "меню не закрылось после повторного включения" qa_menu_closed
wait_session_enabled 1
[[ -f $(session_dir 1)/meta.json ]] || qa_fail "meta.json не создан после повторного включения"
[[ -S $(session_dir 1)/in && -S $(session_dir 1)/out ]] || qa_fail "in/out не созданы после повторного включения"
open_plugins_menu
assert_menu_state 1
qa_close_menu

stage stop-fake-tui
printf '%s\n' '{"type":"key","key":"ctrl-c"}' | socat -t 0.2 - UNIX-CONNECT:"$(session_dir 1)/in"
qa_wait_until "fake TUI не завершился" qa_foreground_is_shell 1

stage split-focus-status
qa_create_split 1 2
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 2
sleep 0.2
open_plugins_menu
assert_menu_state 0
qa_close_menu
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
sleep 0.2
open_plugins_menu
assert_menu_state 1
qa_close_menu

stage split-toggle-isolation
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 2
sleep 0.2
menu_toggle_active
wait_session_enabled 2
[[ -S $(session_dir 1)/in ]] || qa_fail "включение панели 2 затронуло панель 1"
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
sleep 0.2
open_plugins_menu
assert_menu_state 1
dir1=$(existing_session_dir 1)
[[ -n $dir1 ]] || qa_fail "не найден каталог панели 1 перед выключением"
qa_click_menu_item "Agent sockets"
qa_wait_until "меню не закрылось после выключения панели 1" qa_menu_closed
qa_wait_for_missing "$dir1"
[[ -S $(session_dir 2)/in ]] || qa_fail "выключение панели 1 затронуло панель 2"

stage phase1-close
qa_close_session 2
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

# Phase 2: the saved KXMLGUI local rc assigns Ctrl+Alt+A (Configure Shortcuts
# persists the same ActionProperties shortcut attribute).
mkdir -p "$TMP_DIR/data/kxmlgui5/konsole"
cat > "$TMP_DIR/data/kxmlgui5/konsole/konsoleui.rc" <<'EOF'
<?xml version="1.0"?>
<!DOCTYPE gui>
<gui name="konsole" translationDomain="kxmlgui6" version="20">
 <ActionProperties scheme="Default">
  <Action name="agent-sockets-toggle" shortcut="Ctrl+Alt+A"/>
 </ActionProperties>
</gui>
EOF
qa_start_konsole --show-tabbar

stage configured-hotkey-tui
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
qa_session_command 1 "python3 $SCRIPT_DIR/fake_mouse_tui.py $TMP_DIR/work/fake-tui-hotkey.log"
qa_wait_until "fake TUI (hotkey) не написал ready" sh -c 'grep -q "<ready>" "$1" 2>/dev/null' _ "$TMP_DIR/work/fake-tui-hotkey.log"
sleep 0.3
press_hotkey "$WINDOW_ID"
wait_session_enabled 1
[[ -f $(session_dir 1)/meta.json ]] || qa_fail "хоткей не создал meta.json при mouse tracking TUI"
printf '%s\n' '{"type":"key","key":"ctrl-c"}' | socat -t 0.2 - UNIX-CONNECT:"$(session_dir 1)/in"
qa_wait_until "fake TUI (hotkey) не завершился" qa_foreground_is_shell 1
dir1=$(existing_session_dir 1)
[[ -n $dir1 ]] || qa_fail "не найден каталог сессии 1 перед выключением хоткеем"
press_hotkey "$WINDOW_ID"
qa_wait_for_missing "$dir1"
[[ ! -e $dir1 ]] || qa_fail "хоткей не выключил сессию с mouse tracking TUI"

stage configured-hotkey-split
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
qa_create_split 1 2
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
sleep 0.2
press_hotkey "$WINDOW_ID"
wait_session_enabled 1
[[ -z $(existing_session_dir 2) ]] || qa_fail "хоткей включил не активную панель"
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 2
sleep 0.2
press_hotkey "$WINDOW_ID"
wait_session_enabled 2
[[ -S $(session_dir 1)/in ]] || qa_fail "хоткей панели 2 затронул панель 1"
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
sleep 0.2
dir1=$(existing_session_dir 1)
[[ -n $dir1 ]] || qa_fail "не найден каталог панели 1 перед выключением хоткеем"
press_hotkey "$WINDOW_ID"
qa_wait_for_missing "$dir1"
[[ ! -e $dir1 && -S $(session_dir 2)/in ]] || qa_fail "хоткей панели 1 затронул панель 2"

stage configured-hotkey-two-windows
qa_new_session 1 3
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 3
qa_wait_until "shell вкладки 3 не готов" qa_foreground_is_shell 3
qa_detach_tab
WINDOW2_ID=$DETACHED_WINDOW_ID
qa_focus_window "$WINDOW2_ID"
sleep 0.2
press_hotkey "$WINDOW2_ID"
wait_session_enabled 3
[[ -S $(session_dir 2)/in ]] || qa_fail "хоткей окна 2 затронул окно 1"
qa_focus_window "$WINDOW_ID"
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 2
sleep 0.2
dir2=$(existing_session_dir 2)
[[ -n $dir2 ]] || qa_fail "не найден каталог окна 1 перед выключением хоткеем"
press_hotkey "$WINDOW_ID"
qa_wait_for_missing "$dir2"
[[ ! -e $dir2 && -S $(session_dir 3)/in ]] || qa_fail "хоткей окна 1 затронул окно 2"
press_hotkey "$WINDOW_ID"
wait_session_enabled 2
[[ -S $(session_dir 3)/in ]] || qa_fail "повторное включение в окне 1 затронуло окно 2"
qa_focus_window "$WINDOW2_ID"
sleep 0.2
dir3=$(existing_session_dir 3)
[[ -n $dir3 ]] || qa_fail "не найден каталог окна 2 перед выключением хоткеем"
press_hotkey "$WINDOW2_ID"
qa_wait_for_missing "$dir3"
[[ ! -e $dir3 && -S $(session_dir 2)/in ]] || qa_fail "окно 2 затронуло окно 1"

stage phase2-close
qa_close_session 3
qa_close_session 2
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'MENU-TOGGLE QA OK: Plugins toggle, checkmark focus sync, configurable shortcut and pane/window isolation\n'
