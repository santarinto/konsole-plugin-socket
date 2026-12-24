#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# Регрессионный сценарий KPLS-58: процессы прогона не должны переживать
# ни обычный выход, ни simulated timeout.
#
# Сценарий намеренно:
# - пробует активировать секреты/portal через временную шину (в hermetic
#   конфиге активация подавлена, результат пишется в dbus-activations.txt);
# - порождает detached keeper (setsid sleep) и обычный фоновый sleep —
#   keeper имитирует D-Bus-активированного демона, ушедшего из группы и
#   потомков тестового процесса, но сохранившего DBUS_SESSION_BUS_ADDRESS
#   прогона в environ;
# - записывает pid всех процессов временной шины «во время прогона»
#   (bus-pids-during.txt), чтобы проверка qa/dbus-cleanup-check.sh не была
#   вакуумной.
#
# QA_DBUS_CLEANUP_HANG: 0 — выйти сразу; 1 — зависнуть в sleep (мягкий
# timeout: TERM доходит до trap); hard — игнорировать TERM и висеть, пока
# timeout не убьёт группу по kill-after (SIGKILL): в этом случае inner
# cleanup физически не может выполниться и выживших должен убрать только
# внешний sweep в run-xvfb.sh.

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
if [[ ${QA_RUN_CHILD:-0} != 1 ]]; then
    exec "$SCRIPT_DIR/run-xvfb.sh" dbus-cleanup-xvfb
fi

MODE=stock
QA_LABEL=DBUS-CLEANUP
# shellcheck source=qa/xvfb-common.sh
source "$SCRIPT_DIR/xvfb-common.sh"
qa_init
command -v gdbus >/dev/null || qa_fail "не найдена команда gdbus"
qa_start_xvfb

stage activate-daemons
: > "$TMP_DIR/dbus-activations.txt"
for dest in org.kde.secretservicecompat org.freedesktop.impl.portal.desktop.kde org.freedesktop.portal.Desktop; do
    if timeout 10 gdbus call --session --dest "$dest" --object-path / \
        --method org.freedesktop.DBus.Introspectable.Introspect >/dev/null 2>&1; then
        printf 'activated %s\n' "$dest" >> "$TMP_DIR/dbus-activations.txt"
    else
        printf 'not-activated %s\n' "$dest" >> "$TMP_DIR/dbus-activations.txt"
    fi
done

stage spawn-keepers
setsid sleep 300 >/dev/null 2>&1 &
printf '%s\n' "$!" > "$TMP_DIR/dbus-keeper.pid"
# Упорный keeper: игнорирует TERM, его может убрать только KILL-эскалация.
setsid bash -c 'trap "" TERM; while :; do sleep 1; done' >/dev/null 2>&1 &
printf '%s\n' "$!" > "$TMP_DIR/dbus-stubborn.pid"
sleep 300 &
printf '%s\n' "$!" > "$TMP_DIR/dbus-plain-sleeper.pid"
sleep 0.2

local_pids=()
mapfile -t local_pids < <(qa_bus_pids "${DBUS_SESSION_BUS_ADDRESS:-}" $$)
: > "$TMP_DIR/bus-pids-during.txt"
if (( ${#local_pids[@]} > 0 )); then
    printf '%s\n' "${local_pids[@]}" > "$TMP_DIR/bus-pids-during.txt"
fi

case ${QA_DBUS_CLEANUP_HANG:-0} in
    0)
        stage finished
        ;;
    hard)
        stage hang-hard
        trap '' TERM
        while :; do sleep 2; done
        ;;
    *)
        stage hang
        sleep 300
        ;;
esac

printf 'DBUS-CLEANUP SCENARIO OK\n'
