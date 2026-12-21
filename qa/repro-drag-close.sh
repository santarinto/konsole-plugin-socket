#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# Регрессионный сценарий: cross-window drag и последовательное закрытие сессий.
# QA_BUILD_DIR обязателен в plugin-режиме; QA_MODE=stock запускает контроль без плагина.
# QA_RUNS задаёт число изолированных прогонов (по умолчанию 3).
# QA_UPSTREAM_CRASH=1 отключает предварительную активацию для репро upstream SIGSEGV.
# QA_CONTROL_MENU=open-close открывает меню и закрывает его через Esc.
# QA_MODE=stock QA_CONTROL_MENU=stock-readonly дважды переключает штатный Read-Only.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" repro-drag-close
fi

MODE=${QA_MODE:-plugin}
[[ $MODE == plugin || $MODE == stock ]] || { printf 'QA_MODE должен быть plugin или stock\n' >&2; exit 2; }
QA_LABEL=REPRO
ACTION_DELAY=${QA_ACTION_DELAY:-0.2}
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar --hide-toolbars

stage initial-enable
if [[ $MODE == plugin ]]; then
    qa_enable_session 1 1 450 200
fi

stage new-tab
qa_new_session 1 2
if [[ $MODE == plugin ]]; then
    qa_enable_session 1 2 450 200
fi

stage initial-split
qa_create_split 1 3
if [[ $MODE == plugin ]]; then
    qa_enable_session 1 3 650 200
    dir3=$(session_dir 3)
    start_out "$dir3" "$TMP_DIR/out-initial-3.jsonl"
fi

stage initial-split-close
qa_click_split_close "$WINDOW_ID"
qa_wait_until "GUI close не удалил split view" qa_view_count_is 1 1
qa_wait_until "GUI close не закрыл D-Bus session 3" qa_session_closed 3
if [[ $MODE == plugin ]]; then
    qa_wait_for_bye "$TMP_DIR/out-initial-3.jsonl"
    stop_out
    qa_wait_for_missing "$dir3"
fi

stage detach
if [[ $MODE == plugin ]]; then
    start_out "$(session_dir 2)" "$TMP_DIR/out-2.jsonl"
fi
qa_detach_tab
ORIGINAL_WINDOW_ID=$WINDOW_ID
qa_session_command 2 "touch $TMP_DIR/detach-input-ok"
qa_wait_for_path "$TMP_DIR/detach-input-ok"
xdotool_qa windowmove "$ORIGINAL_WINDOW_ID" 0 0
xdotool_qa windowmove "$DETACHED_WINDOW_ID" 0 300

stage source-split
qa_focus_window "$ORIGINAL_WINDOW_ID"
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
qa_create_split 1 3
if [[ $MODE == plugin ]]; then
    qa_enable_session 1 3 650 200
fi

stage target-split
qa_focus_window "$DETACHED_WINDOW_ID"
qa_dbus /Windows/2 org.kde.konsole.Window.setCurrentSession 2
qa_create_split 2 4

drop_complete() {
    [[ $(qa_view_count 1) == 0 && $(qa_view_count 2) == 2 ]]
}

stage drag-drop
qa_focus_window "$ORIGINAL_WINDOW_ID"
xdotool_qa mousemove 50 45 mousedown 1
sleep "$ACTION_DELAY"
xdotool_qa mousemove 100 120
sleep "$ACTION_DELAY"
xdotool_qa mousemove 800 550
sleep "$ACTION_DELAY"
xdotool_qa mouseup 1
qa_wait_until "drop не дал ожидаемой раскладки" drop_complete
printf 'DROP_COUNTS source=%s target=%s\n' "$(qa_view_count 1)" "$(qa_view_count 2)"
if [[ $MODE == plugin ]]; then
    [[ -S $(session_dir 1)/in && -S $(session_dir 3)/in ]] || qa_fail "перенесённая вкладка потеряла сокеты"
fi
# Без предварительной активации меню после cross-window drag может вызвать upstream SIGSEGV.
if [[ ${QA_UPSTREAM_CRASH:-0} != 1 ]]; then
    qa_focus_window "$DETACHED_WINDOW_ID"
    xdotool_qa mousemove 650 500 click 1
fi

stage verify-drag-menu
case ${QA_CONTROL_MENU:-default} in
    open-close)
        qa_open_context_menu 650 500
        qa_close_menu
        ;;
    stock-readonly)
        [[ $MODE == stock ]] || qa_fail "QA_CONTROL_MENU=stock-readonly требует QA_MODE=stock"
        for _ in 1 2; do
            qa_open_context_menu 650 500
            xdotool_qa mousemove 735 655 click 1
            qa_wait_until "меню Read-Only не закрылось" qa_menu_closed
        done
        ;;
    default)
        if [[ $MODE == plugin && ${QA_SKIP_DRAG_MENU:-0} != 1 ]]; then
            qa_disable_session 2 3 650 500
            qa_enable_session 2 3 650 500
        fi
        ;;
esac

stage close-moved-3
qa_close_session 3

stage close-detached-2
qa_close_session 2
if [[ $MODE == plugin ]]; then
    stop_out
fi

stage close-detached-4
qa_close_session 4

stage close-original-1
if [[ $MODE == plugin ]]; then
    start_out "$(session_dir 1)" "$TMP_DIR/out-1.jsonl"
fi
qa_close_session 1
if [[ $MODE == plugin ]]; then
    stop_out
fi
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'REPRO_OK mode=%s\n' "$MODE"
