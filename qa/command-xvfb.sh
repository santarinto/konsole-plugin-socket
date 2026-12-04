#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# QA command-кадров жизненного цикла оболочки (KPLS-15): OSC 777, OSC 133,
# silence, новый читатель. Пользовательские monitor-настройки не меняются.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" command-xvfb
fi

MODE=plugin
QA_LABEL=COMMAND
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar

konsole_rc_hash() {
    sha256sum "$TMP_DIR/config/konsolerc" | awk '{print $1}'
}

stage initial-enable
qa_enable_session 1 1 450 200
rc_before=$(konsole_rc_hash)

stage osc777
python3 "$SCRIPT_DIR/command_check.py" osc777 "$RUNTIME_ROOT/1"

stage osc133
python3 "$SCRIPT_DIR/command_check.py" osc133 "$RUNTIME_ROOT/1"

stage alternate
python3 "$SCRIPT_DIR/command_check.py" alternate "$RUNTIME_ROOT/1"

stage silence
python3 "$SCRIPT_DIR/command_check.py" silence "$RUNTIME_ROOT/1"

stage new-reader
python3 "$SCRIPT_DIR/command_check.py" new-reader "$RUNTIME_ROOT/1"

stage monitor-settings
[[ $(konsole_rc_hash) == "$rc_before" ]] || qa_fail "konsolerc изменился во время command-событий"

stage close
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'COMMAND QA OK: osc777 lifecycle, osc133 fallback, silence, new reader, monitor settings unchanged\n'
