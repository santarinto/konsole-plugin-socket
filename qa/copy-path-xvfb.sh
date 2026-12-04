#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# QA пункта меню «Copy socket path» (KPLS-16): пункт доступен при
# включённых сокетах, копирует точный путь (проверяется настоящей вставкой
# ctrl+shift+v) и исчезает после выключения.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" copy-path-xvfb
fi

MODE=plugin
QA_LABEL=COPYPATH
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar

stage initial-state
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
qa_open_context_menu 450 200
if qa_menu_has_item "Copy socket path"; then
    qa_close_menu
    qa_fail "пункт копирования виден до включения сокетов"
fi
qa_close_menu

stage initial-enable
qa_enable_session 1 1 450 200

stage copy-path
# Открываем меню и выбираем пункт копирования, затем вставляем буфер в терминал.
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
qa_open_context_menu 450 200
qa_click_menu_item "Copy socket path"
qa_wait_until "меню не закрылось после копирования" qa_menu_closed
qa_focus_window "$WINDOW_ID"
python3 "$SCRIPT_DIR/command_check.py" clipboard "$RUNTIME_ROOT/1"

stage disable
qa_disable_session 1 1 450 200
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
qa_open_context_menu 450 200
if qa_menu_has_item "Copy socket path"; then
    qa_close_menu
    qa_fail "пункт копирования остался после выключения сокетов"
fi
qa_close_menu

stage re-enable
qa_enable_session 1 1 450 200
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
qa_open_context_menu 450 200
qa_menu_has_item "Copy socket path" || qa_fail "пункт копирования не вернулся после повторного включения"
qa_close_menu
[[ -S $RUNTIME_ROOT/1/in && -S $RUNTIME_ROOT/1/out ]] || qa_fail "in/out пропали при работе с пунктом копирования"

stage close
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'COPYPATH QA OK: copy action visible while enabled, copies exact path, disappears when disabled\n'
