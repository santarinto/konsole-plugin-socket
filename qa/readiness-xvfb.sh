#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# Readiness-QA существующего поведения плагина в изолированном Xvfb.
# Покрывает отсутствие runtime/err до и во всех состояниях, xdotool-ввод, update
# при прокрутке с изоляцией сессий, wire-ошибки, busy, конкурентное чтение
# meta.json, подметание мёртвых PID после kill -9 и отказ загрузчика при
# несовпадении версии. Каждый этап именован; сбой сохраняет stage/log/screenshot.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" readiness-xvfb
fi

MODE=plugin
QA_LABEL=READINESS
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
qa_prepare_build
qa_start_xvfb

assert_no_err_socket() {
    local session=$1 directory
    directory=$(session_dir "$session")
    [[ ! -e "$directory/err" ]] || qa_fail "сокет err появился в сессии $session"
    [[ -S "$directory/in" ]] || qa_fail "нет сокета in в сессии $session"
    [[ -S "$directory/out" ]] || qa_fail "нет сокета out в сессии $session"
}

ui_rename_session() {
    local session=$1 marker=$2 dialog=
    qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession "$session"
    qa_focus_window "$WINDOW_ID"
    xdotool_qa mousemove 450 200 click 1
    xdotool_qa key --clearmodifiers ctrl+alt+s
    for _ in $(seq 1 50); do
        dialog=$(xdotool_qa getwindowfocus 2>/dev/null || true)
        if [[ -n $dialog && $dialog != "$WINDOW_ID" ]]; then
            break
        fi
        sleep 0.1
    done
    [[ -n $dialog && $dialog != "$WINDOW_ID" ]] \
        || qa_fail "диалог переименования вкладки не открылся"
    sleep 0.2
    xdotool_qa key --clearmodifiers ctrl+a
    xdotool_qa type --delay 20 "$marker"
    xdotool_qa key Return
    sleep 0.2
}

qa_start_konsole --show-tabbar

stage runtime-absent
[[ ! -e "$(session_dir 1)" ]] || qa_fail "runtime-каталог сессии существует до enable"

stage initial-enable
qa_enable_session 1 1 450 200
assert_no_err_socket 1
stage disable-enable
dir1=$(session_dir 1)
qa_disable_session 1 1 450 200
[[ ! -e "$dir1" ]] || qa_fail "runtime-каталог остался после disable"
qa_enable_session 1 1 450 200
assert_no_err_socket 1

stage xdotool-type
qa_focus_window "$WINDOW_ID"
xdotool_qa mousemove 450 200 click 1
xdotool_qa type --delay 30 "touch $TMP_DIR/xdotool-ok"
xdotool_qa key Return
qa_wait_for_path "$TMP_DIR/xdotool-ok"

stage scroll-isolation
qa_new_session 1 2
qa_enable_session 1 2 450 200
assert_no_err_socket 2
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
python3 "$SCRIPT_DIR/readiness_check.py" scroll-isolation "$(session_dir 1)" "$(session_dir 2)"

stage wire-errors
python3 "$SCRIPT_DIR/readiness_check.py" errors "$(session_dir 1)"

stage multiline-paste
python3 "$SCRIPT_DIR/readiness_check.py" paste "$(session_dir 1)"
assert_no_err_socket 1

stage busy-writer
python3 "$SCRIPT_DIR/readiness_check.py" busy "$(session_dir 1)" "$TMP_DIR/busy-first-ok"
assert_no_err_socket 1

stage protocol-extensions
python3 "$SCRIPT_DIR/readiness_check.py" protocol-extensions "$(session_dir 1)"
assert_no_err_socket 1

stage animal-title
python3 "$SCRIPT_DIR/readiness_check.py" animal-title "$(session_dir 1)" on
python3 "$SCRIPT_DIR/readiness_check.py" animal-title "$(session_dir 1)" pair "$(session_dir 2)"

stage animal-manual-ui-write-failure
dir2=$(session_dir 2)
old_animal=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["animal"])' "$dir2/meta.json")
# A read-only session directory makes metadata publication fail. Renaming the
# live tab through Konsole's Rename Tab dialog must retain the intended released
# animal state and republish once the directory becomes writable again.
chmod 0500 "$dir2"
ui_rename_session 2 "MANUAL_UI_RENAME"
python3 "$SCRIPT_DIR/readiness_check.py" wait-displayed-title \
    "org.kde.konsole-$KONSOLE_PID" 2 "MANUAL_UI_RENAME"
sleep 0.8
python3 "$SCRIPT_DIR/readiness_check.py" check-meta-rename-failed \
    "$dir2" "$old_animal" "MANUAL_UI_RENAME"
chmod 0700 "$dir2"
python3 "$SCRIPT_DIR/readiness_check.py" wait-meta-rename \
    "$dir2" "MANUAL_UI_RENAME" none
python3 "$SCRIPT_DIR/readiness_check.py" wait-displayed-title \
    "org.kde.konsole-$KONSOLE_PID" 2 "MANUAL_UI_RENAME"

printf '\n[AgentSockets]\nAnimalTabTitles=false\n' >> "$TMP_DIR/config/konsolerc"
qa_new_session 1 3
qa_enable_session 1 3 450 200
python3 "$SCRIPT_DIR/readiness_check.py" animal-title "$(session_dir 3)" off
qa_disable_session 1 3 450 200
# Back to session 1: its hidden view would not track window resizes in meta-watch.
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
printf '[KonsoleWindow]\nEnableSecuritySensitiveDBusAPI=true\n' > "$TMP_DIR/config/konsolerc"

stage animal-manual-before-enable
qa_new_session 1 4
ui_rename_session 4 "MANUAL_BEFORE_ENABLE"
python3 "$SCRIPT_DIR/readiness_check.py" wait-displayed-title \
    "org.kde.konsole-$KONSOLE_PID" 4 "MANUAL_BEFORE_ENABLE"
qa_enable_session 1 4 450 200
python3 "$SCRIPT_DIR/readiness_check.py" before-enable-manual-title \
    "$(session_dir 4)" "org.kde.konsole-$KONSOLE_PID" 4 "MANUAL_BEFORE_ENABLE"
qa_disable_session 1 4 450 200
qa_close_session 4
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1

# Visible-title check on a freshly enabled session, before any input to it:
# the displayed title and the window caption must already carry the animal.
# Session 4 was just closed; Konsole reuses the lowest free session id.
qa_new_session 1 4
qa_enable_session 1 4 450 200
python3 "$SCRIPT_DIR/readiness_check.py" animal-displayed "$(session_dir 4)" "org.kde.konsole-$KONSOLE_PID" "$WINDOW_ID"

stage animal-manual-dbus
python3 "$SCRIPT_DIR/readiness_check.py" animal-rename-dbus \
    "$(session_dir 4)" "org.kde.konsole-$KONSOLE_PID" 4 "MANUAL_DBUS_RENAME"
qa_disable_session 1 4 450 200
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
assert_no_err_socket 1

stage animal-manual-dbus-format
python3 "$SCRIPT_DIR/readiness_check.py" animal-rename-dbus-format \
    "$(session_dir 1)" "org.kde.konsole-$KONSOLE_PID" 1 "MANUAL_DBUS_FORMAT"
assert_no_err_socket 1

stage meta-concurrent
python3 "$SCRIPT_DIR/readiness_check.py" meta-watch "$(session_dir 1)" "$WINDOW_ID" "org.kde.konsole-$KONSOLE_PID"
assert_no_err_socket 1

stage kill-restart
for _ in $(seq 1 10); do
    dead_pid=$(bash -c 'sleep 0.05 & echo $!; wait')
    kill -0 "$dead_pid" 2>/dev/null || break
done
kill -0 "$dead_pid" 2>/dev/null && qa_fail "не удалось получить мёртвый PID"
mkdir -p "$RUNTIME_ROOT/999999" "$RUNTIME_ROOT/888888"
printf '{"konsolePid": %s}' "$dead_pid" > "$RUNTIME_ROOT/999999/meta.json"
printf '{"konsolePid": %s}' "$$" > "$RUNTIME_ROOT/888888/meta.json"
kill -9 "$KONSOLE_PID"
wait "$KONSOLE_PID" 2>/dev/null || true
KONSOLE_PID=
qa_start_konsole --show-tabbar
[[ ! -e "$RUNTIME_ROOT/999999" ]] || qa_fail "запись мёртвого PID не подметена"
[[ -e "$RUNTIME_ROOT/888888" ]] || qa_fail "запись живого PID удалена"
rm -rf "$RUNTIME_ROOT/888888"
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

stage version-mismatch
MISMATCH_DIR=$TMP_DIR/mismatch
mkdir -p "$MISMATCH_DIR/konsoleplugins"
MISMATCH_PLUGIN=$MISMATCH_DIR/konsoleplugins/konsole_agentsocketsplugin.so
cp "$EXPECTED_PLUGIN" "$MISMATCH_PLUGIN"
KONSOLE_VERSION=$(konsole --version | awk '{print $2}')
python3 - "$MISMATCH_PLUGIN" "$KONSOLE_VERSION" <<'PY'
import sys
path, version = sys.argv[1:]
data = bytearray(open(path, "rb").read())
needle = b"Versiong" + version.encode()
count = data.count(needle)
assert count >= 1, (needle, count)
data = data.replace(needle, b"Versiong99.99.9")
open(path, "wb").write(data)
print(f"MISMATCH_PATCHED version={version} occurrences={count}")
PY
env -u WAYLAND_DISPLAY \
    "DISPLAY=$QA_DISPLAY" \
    "HOME=$TMP_DIR/home" \
    "XDG_RUNTIME_DIR=$RUNTIME_DIR" \
    "XDG_CONFIG_HOME=$TMP_DIR/config" \
    "XDG_DATA_HOME=$TMP_DIR/data" \
    "XDG_CACHE_HOME=$TMP_DIR/cache" \
    "XDG_STATE_HOME=$TMP_DIR/state" \
    "QT_PLUGIN_PATH=$MISMATCH_DIR" \
    "QT_FORCE_STDERR_LOGGING=1" \
    konsole --separate --builtin-profile --show-menubar --workdir "$TMP_DIR/work" \
    > "$TMP_DIR/konsole-mismatch.log" 2>&1 &
KONSOLE_PID=$!
qa_wait_until "окно Konsole с mismatch-плагином не появилось" \
    bash -c 'DISPLAY=$1 xdotool search --onlyvisible --class konsole 2>/dev/null | head -n 1 | grep -q .' _ "$QA_DISPLAY"
kill -0 "$KONSOLE_PID" || qa_fail "Konsole упал при несовпадении версии"
mapfile -t loaded_plugins < <(awk '$6 ~ /konsole_agentsocketsplugin[.]so$/ {print $6}' "/proc/$KONSOLE_PID/maps" | sort -u)
[[ ${#loaded_plugins[@]} -eq 0 ]] || qa_fail "mismatch-плагин всё равно загружен: ${loaded_plugins[*]}"
grep -qi "doesn't match release version" "$TMP_DIR/konsole-mismatch.log" \
    || { cat "$TMP_DIR/konsole-mismatch.log" >&2; qa_fail "в журнале нет отказа загрузчика при несовпадении версии"; }
kill "$KONSOLE_PID" 2>/dev/null || true
wait "$KONSOLE_PID" 2>/dev/null || true
KONSOLE_PID=

printf 'READINESS QA OK: runtime/err absent, xdotool input, scroll update+isolation, wire errors, busy, protocol extensions, animal manual rename/UI/DBus/write-retry/before-enable, concurrent meta.json, stale PID sweep, version mismatch refusal\n'
