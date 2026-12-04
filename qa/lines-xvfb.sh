#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# QA opt-in потока lines: упорядоченные строки без дублей, новый
# читатель без старой history, gap+update на resize/clear/alternate screen,
# медленный клиент без молчаливой потери и без блокировки GUI.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" lines-xvfb
fi

MODE=plugin
QA_LABEL=LINES
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar

stage initial-enable
qa_enable_session 1 1 450 200

stage basic
python3 "$SCRIPT_DIR/lines_check.py" basic "$(session_dir 1)"

stage new-reader
python3 "$SCRIPT_DIR/lines_check.py" new-reader "$(session_dir 1)"

stage gap-resize
python3 "$SCRIPT_DIR/lines_check.py" gap-resize "$(session_dir 1)"

stage gap-clear
python3 "$SCRIPT_DIR/lines_check.py" gap-clear "$(session_dir 1)"

stage gap-reset
python3 "$SCRIPT_DIR/lines_check.py" gap-reset "$(session_dir 1)"

stage alternate
python3 "$SCRIPT_DIR/lines_check.py" alternate "$(session_dir 1)"

stage slow-client
python3 "$SCRIPT_DIR/lines_check.py" slow "$(session_dir 1)" "$TMP_DIR/slow-input-ok"

stage close
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'LINES QA OK: ordered lines, new reader at head, gap on resize/clear/alternate, slow client resync\n'
