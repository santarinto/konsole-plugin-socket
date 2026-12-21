#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# KPLS-40: the tab icon follows the supported AI agent running in the
# foreground. The test drives fake agents with real process names, checks the
# icon pixels in the tab bar, re-applies after a profile switch, and checks the
# icon is restored when the agent exits.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" agent-icon-xvfb
fi

MODE=plugin
QA_LABEL=AGENTICON
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar

ICON_X=4
ICON_Y=60
ICON_W=22
ICON_H=60
ICON_DIFF_PRESENT=60
ICON_DIFF_ABSENT=15
BASELINE=$TMP_DIR/baseline.png
SHOT=$TMP_DIR/shot.png
mkdir -p "$TMP_DIR/work/bin"

snapshot() {
    DISPLAY=$QA_DISPLAY import -window "$WINDOW_ID" "$1"
}

icon_diff() {
    python3 "$SCRIPT_DIR/agent_icon_check.py" diff "$BASELINE" "$1" \
        "$ICON_X" "$ICON_Y" "$ICON_W" "$ICON_H" 18
}

icon_present() {
    if ! snapshot "$SHOT"; then
        return 1
    fi
    local count
    if ! count=$(icon_diff "$SHOT"); then
        return 1
    fi
    [[ $count =~ ^[0-9]+$ ]] || return 1
    [[ $count -gt $ICON_DIFF_PRESENT ]]
}

icon_absent() {
    if ! snapshot "$SHOT"; then
        return 1
    fi
    local count
    if ! count=$(icon_diff "$SHOT"); then
        return 1
    fi
    [[ $count =~ ^[0-9]+$ ]] || return 1
    [[ $count -le $ICON_DIFF_ABSENT ]]
}

wait_icon_present() {
    local description=$1
    for _ in $(seq 1 "${QA_WAIT_ATTEMPTS:-100}"); do
        if icon_present; then
            return 0
        fi
        qa_check_processes
        sleep 0.1
    done
    qa_fail "иконка агента не появилась: $description"
}

wait_icon_absent() {
    local description=$1
    for _ in $(seq 1 "${QA_WAIT_ATTEMPTS:-100}"); do
        if icon_absent; then
            return 0
        fi
        qa_check_processes
        sleep 0.1
    done
    qa_fail "иконка агента не вернулась к исходной: $description"
}

sleep_pid() {
    local shell_pid
    shell_pid=$(qa_dbus /Sessions/1 org.kde.konsole.Session.processId 2>/dev/null || true)
    for _ in $(seq 1 "${QA_WAIT_ATTEMPTS:-100}"); do
        local foreground
        foreground=$(qa_dbus /Sessions/1 org.kde.konsole.Session.foregroundProcessId 2>/dev/null || true)
        if [[ $foreground =~ ^[0-9]+$ && $foreground != "$shell_pid" ]]; then
            printf '%s' "$foreground"
            return 0
        fi
        sleep 0.1
    done
    qa_fail "foreground-процесс не отделился от shell"
}

shell_quote() {
    printf '"%s"' "$1"
}

run_fake_agent() {
    local slug=$1
    ln -sf /bin/sleep "$TMP_DIR/work/bin/$slug"
    qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
    qa_session_command 1 "$(shell_quote "$TMP_DIR/work/bin/$slug") 30"
}

icon_has_color() {
    local color=$1 tolerance=$2 minimum=$3 count
    count=$(python3 "$SCRIPT_DIR/agent_icon_check.py" color "$SHOT" \
        "$ICON_X" "$ICON_Y" "$ICON_W" "$ICON_H" "$color" "$tolerance")
    [[ $count -ge $minimum ]]
}

stop_fake_agent() {
    local pid
    pid=$(sleep_pid)
    kill -TERM "$pid"
    qa_wait_until "shell не вернулся в foreground" qa_foreground_is_shell 1
}

stage baseline
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
qa_focus_window "$WINDOW_ID"
snapshot "$BASELINE"
[[ $(icon_diff "$BASELINE") == 0 ]] || qa_fail "исходный скриншот не совпадает сам с собой"

stage unrelated-process
ln -sf /bin/sleep "$TMP_DIR/work/bin/plain-sleep"
qa_session_command 1 "$(shell_quote "$TMP_DIR/work/bin/plain-sleep") 30"
sleep_pid > /dev/null
sleep 0.8
icon_absent || qa_fail "иконка появилась для постороннего процесса sleep"
stop_fake_agent
wait_icon_absent "после постороннего процесса"

stage background-job-ignored
ln -sf /bin/sleep "$TMP_DIR/work/bin/claude"
qa_session_command 1 "$(shell_quote "$TMP_DIR/work/bin/claude") 30 & echo \$! > $(shell_quote "$TMP_DIR/work/bg.pid")"
qa_wait_for_path "$TMP_DIR/work/bg.pid"
sleep 1
icon_absent || qa_fail "фоновая работа дала иконку вкладке"
bg_pid=$(cat "$TMP_DIR/work/bg.pid")
[[ $bg_pid =~ ^[0-9]+$ ]] || qa_fail "не удалось получить PID фоновой работы"
kill -TERM "$bg_pid" 2>/dev/null || true

for slug in claude codex opencode gemini kimi grok hermes; do
    stage "agent-$slug"
    run_fake_agent "$slug"
    wait_icon_present "$slug"

    case $slug in
        claude)   icon_has_color "#D97757" 45 5 || qa_fail "нет цвета иконки Claude в области вкладки" ;;
        gemini)   icon_has_color "#8E75B2" 45 3 || qa_fail "нет цвета иконки Gemini в области вкладки" ;;
        hermes)   icon_has_color "#000000" 60 3 || qa_fail "нет цвета иконки Hermes в области вкладки" ;;
        *)        icon_has_color "#111827" 45 3 || qa_fail "нет тёмного глифа иконки $slug в области вкладки" ;;
    esac

    if [[ $slug == claude ]]; then
        stage profile-reapply
        profile=$(qa_dbus /Sessions/1 org.kde.konsole.Session.profile)
        [[ -n $profile ]] || qa_fail "не удалось прочитать текущий профиль"
        qa_dbus /Sessions/1 org.kde.konsole.Session.setProfile "$profile"
        sleep 0.15
        snapshot "$SHOT"
        count=$(icon_diff "$SHOT")
        [[ $count -gt $ICON_DIFF_PRESENT ]] || qa_fail "после setProfile иконка агента не переустановлена (diff=$count)"
        icon_has_color "#D97757" 45 5 || qa_fail "после setProfile пропал цвет иконки Claude"
    fi

    stop_fake_agent
    wait_icon_absent "$slug"
done

stage interpreter-wrapper
cat > "$TMP_DIR/work/codex.js" <<'PY'
#!/usr/bin/env python3
import time
time.sleep(30)
PY
chmod +x "$TMP_DIR/work/codex.js"
qa_session_command 1 "$(shell_quote "$TMP_DIR/work/codex.js")"
wait_icon_present "codex.js через python-интерпретатор"
icon_has_color "#111827" 45 3 || qa_fail "нет глифа иконки Codex из interpreter-обёртки"
stop_fake_agent
wait_icon_absent "codex.js через python-интерпретатор"

stage job-control-off
qa_session_command 1 "set +m"
sleep 0.2
ln -sf /bin/sleep "$TMP_DIR/work/bin/codex"
qa_session_command 1 "timeout --foreground 4 $(shell_quote "$TMP_DIR/work/bin/codex") 30"
wait_icon_present "codex в одной process group с shell (set +m)"
icon_has_color "#111827" 45 3 || qa_fail "нет глифа иконки Codex при set +m"
wait_icon_absent "codex в одной process group с shell (set +m)"
qa_session_command 1 "set -m"

stage close
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'AGENTICON QA OK: tab icons follow claude, codex, opencode, gemini, kimi, grok, hermes; profile switch re-applies; exit restores\n'
