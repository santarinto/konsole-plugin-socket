#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# Проверка атомарного text+submit (KPLS-49) на живой сессии в изолированном
# Xvfb: fake-TUI с bracketed paste получает промпт одним кадром submit:true.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" tui-submit-xvfb
fi

MODE=plugin
QA_LABEL=TUI-SUBMIT
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar

stage initial-enable
qa_enable_session 1 1 450 200

stage tui-submit
python3 "$SCRIPT_DIR/tui_submit_check.py" check "$(session_dir 1)" "$TMP_DIR/work/tui-fake.log" "$SCRIPT_DIR/tui_submit_check.py"

stage close
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'TUI-SUBMIT QA OK: atomic submit, multiline submit, enter-only, refusal without typing\n'
