#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
# Agent discovery QA: explicit labels from the live plugin, MCP/CLI filters,
# duplicate ambiguity, re-enable with changed labels, and Konsole restart.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" discovery-xvfb
fi

MODE=plugin
QA_LABEL=DISCOVERY
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
command -v uv >/dev/null || qa_fail "не найдена команда uv"
command -v dbus-send >/dev/null || qa_fail "не найдена команда dbus-send"
qa_prepare_build
qa_start_xvfb
# Inherited labels must not leak into the initial launch; the restart stage
# exports its own labels explicitly below.
unset KONSOLE_AGENT_PROJECT KONSOLE_AGENT_ROLE KONSOLE_AGENT_AGENT
qa_start_konsole --show-tabbar

discovery_check() {
    XDG_RUNTIME_DIR="$RUNTIME_DIR" uv run --project "$REPO_ROOT/mcp" \
        python "$SCRIPT_DIR/discovery_check.py" "$@"
}

meta_field() {
    local directory=$1 field=$2
    python3 - "$directory/meta.json" "$field" <<'PY'
import json, sys
path, field = sys.argv[1:]
value = json.load(open(path)).get(field)
print(json.dumps(value, ensure_ascii=False, separators=(",", ":")))
PY
}

set_labels() {
    local session=$1 entry values=
    shift
    for entry in "$@"; do
        [[ -z $values ]] || values+=","
        values+="$entry"
    done
    dbus-send --session --type=method_call --print-reply \
        --dest="org.kde.konsole-$KONSOLE_PID" "/Sessions/$session" \
        org.kde.konsole.Session.setEnvironment "array:string:$values" >/dev/null
}

stage labeled-tabs
qa_dbus /Windows/1 org.kde.konsole.Window.setCurrentSession 1
set_labels 1 KONSOLE_AGENT_PROJECT=benchmark KONSOLE_AGENT_ROLE=deepseek KONSOLE_AGENT_AGENT=deepseek
qa_enable_session 1 1 450 200
dir1=$(session_dir 1)
[[ $(meta_field "$dir1" labels) == '{"agent":"deepseek","project":"benchmark","role":"deepseek"}' ]] \
    || qa_fail "метки первой вкладки не попали в meta.json: $(meta_field "$dir1" labels)"
instance1=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["instanceId"])' "$dir1/meta.json")

qa_new_session 1 2
set_labels 2 KONSOLE_AGENT_PROJECT=ai-server KONSOLE_AGENT_ROLE=deepseek KONSOLE_AGENT_AGENT=deepseek
qa_enable_session 1 2 450 200
dir2=$(session_dir 2)
[[ $(meta_field "$dir2" labels) == '{"agent":"deepseek","project":"ai-server","role":"deepseek"}' ]] \
    || qa_fail "метки второй вкладки не попали в meta.json: $(meta_field "$dir2" labels)"
instance2=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["instanceId"])' "$dir2/meta.json")

qa_new_session 1 3
set_labels 3 KONSOLE_AGENT_PROJECT=ai-server KONSOLE_AGENT_ROLE=astra KONSOLE_AGENT_AGENT=astra
qa_enable_session 1 3 450 200
dir3=$(session_dir 3)
[[ $(meta_field "$dir3" labels) == '{"agent":"astra","project":"ai-server","role":"astra"}' ]] \
    || qa_fail "метки третьей вкладки не попали в meta.json: $(meta_field "$dir3" labels)"
instance3=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["instanceId"])' "$dir3/meta.json")

discovery_check verify "$RUNTIME_ROOT" "$instance2" "$instance3"

stage duplicate-ambiguity
qa_new_session 1 4
set_labels 4 KONSOLE_AGENT_PROJECT=ai-server KONSOLE_AGENT_ROLE=deepseek KONSOLE_AGENT_AGENT=deepseek
qa_enable_session 1 4 450 200
discovery_check ambiguous "$RUNTIME_ROOT"
dir4=$(session_dir 4)
qa_close_session 4
qa_wait_until "сессия 4 закрылась" qa_session_closed 4
[[ ! -e $dir4 ]] || qa_fail "каталог закрытой вкладки 4 остался"

stage re-enable-labels
qa_disable_session 1 1 450 200
[[ ! -e $dir1 ]] || qa_fail "каталог вкладки 1 остался после выключения"
set_labels 1 KONSOLE_AGENT_PROJECT=benchmark-v2 KONSOLE_AGENT_AGENT=deepseek
qa_enable_session 1 1 450 200
dir1b=$(session_dir 1)
instance1b=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["instanceId"])' "$dir1b/meta.json")
[[ $(meta_field "$dir1b" labels) == '{"agent":"deepseek","project":"benchmark-v2"}' ]] \
    || qa_fail "после re-enable метки не перечитаны: $(meta_field "$dir1b" labels)"
discovery_check after-reenable "$RUNTIME_ROOT" "$instance1" "$instance1b"

stage restart
qa_close_session 1
qa_close_session 2
qa_close_session 3
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=
# Restart with labels supplied through the Konsole process environment
# (the session-environment path was covered by set_labels above).
export KONSOLE_AGENT_PROJECT=after-restart KONSOLE_AGENT_ROLE=astra KONSOLE_AGENT_AGENT=astra
qa_start_konsole --show-tabbar
qa_enable_session 1 1 450 200
dir1c=$(session_dir 1)
instance1c=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["instanceId"])' "$dir1c/meta.json")
[[ $(meta_field "$dir1c" labels) == '{"agent":"astra","project":"after-restart","role":"astra"}' ]] \
    || qa_fail "после рестарта метки неверны: $(meta_field "$dir1c" labels)"
discovery_check after-restart "$RUNTIME_ROOT" "$instance1b" "$instance1c"

stage close
qa_close_session 1
qa_wait_process_exit
wait "$KONSOLE_PID"
KONSOLE_PID=

printf 'DISCOVERY QA OK: labels, filter, ambiguity, re-enable and restart on isolated Xvfb\n'
