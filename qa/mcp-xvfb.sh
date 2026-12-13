#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
# Интеграционная проверка MCP-сервера на живой сессии Konsole в изолированном Xvfb.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" mcp-xvfb
fi

MODE=plugin
QA_LABEL=MCP
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
command -v uv >/dev/null || qa_fail "не найдена команда uv"
qa_prepare_build
qa_start_xvfb
qa_start_konsole --show-tabbar

stage initial-enable
qa_enable_session 1 1 450 200

stage metadata-warning
if grep -Eiq 'kf[.]coreaddons.*[Ii]d|KPlugin.*[Ii]d.*(match|mismatch)' "$TMP_DIR/konsole.log"; then
    qa_fail "Konsole предупреждает о несовпадении Id плагина: $(grep -Ei 'kf[.]coreaddons.*[Ii]d|KPlugin.*[Ii]d.*(match|mismatch)' "$TMP_DIR/konsole.log" | head -n 3)"
fi

stage mcp-integration
if ! XDG_RUNTIME_DIR="$RUNTIME_DIR" uv run --project "$REPO_ROOT/mcp" \
    python "$REPO_ROOT/mcp/tests/integration_xvfb.py" "$RUNTIME_ROOT" \
    > "$TMP_DIR/mcp-integration.log" 2>&1; then
    cat "$TMP_DIR/mcp-integration.log" >&2
    qa_fail "MCP-интеграция завершилась с ошибкой (лог: $TMP_DIR/mcp-integration.log)"
fi
cat "$TMP_DIR/mcp-integration.log"

stage close
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'MCP QA OK: discovery, create, screen, command, wait, tail, keys and MCP stdio on a live session\n'
