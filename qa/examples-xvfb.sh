#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
# Проверка примеров клиента из examples/ на живой сессии в изолированном Xvfb.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" examples-xvfb
fi

MODE=plugin
QA_LABEL=EXAMPLES
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar

stage initial-enable
qa_enable_session 1 1 450 200

stage python-client
python3 "$REPO_ROOT/examples/python_client.py" "$(session_dir 1)" --run "touch $TMP_DIR/python-example-ok" > "$TMP_DIR/python-client.log"
qa_wait_for_path "$TMP_DIR/python-example-ok"
grep -q '^snapshot ' "$TMP_DIR/python-client.log" || qa_fail "python-клиент не напечатал snapshot"

stage socat-client
ROOT="$(session_dir 1)" "$REPO_ROOT/examples/socat.sh" "touch $TMP_DIR/socat-example-ok" > "$TMP_DIR/socat-client.log"
qa_wait_for_path "$TMP_DIR/socat-example-ok"
grep -q '"type":"snapshot"' "$TMP_DIR/socat-client.log" || qa_fail "socat-хелпер не прочитал snapshot"

stage close
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'EXAMPLES QA OK: python client and socat helper read a snapshot and drive the session\n'
