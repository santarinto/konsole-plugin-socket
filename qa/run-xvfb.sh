#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

set -uo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=qa/dbus-cleanup.sh
source "$SCRIPT_DIR/dbus-cleanup.sh"

# Состояние текущего прогона для очистки по EXIT/INT/TERM и после wait.
CURRENT_LAUNCH_PID=
CURRENT_LAUNCH_PGID=
CURRENT_PGID_FILE=
CURRENT_BUS_FILE=
CURRENT_LOG=
CLEANUP_IN_PROGRESS=0

cleanup_current_run() {
    (( CLEANUP_IN_PROGRESS == 0 )) || return 0
    if [[ -z $CURRENT_PGID_FILE && -z $CURRENT_BUS_FILE && -z $CURRENT_LAUNCH_PID ]]; then
        return 0
    fi
    CLEANUP_IN_PROGRESS=1
    # B2: второй сигнал во время очистки не должен бросать sweep посредине:
    # на время очистки сигналы игнорируются, затем восстанавливаются.
    trap '' INT TERM HUP QUIT
    local cleanup_failed=0 address='' pgid='' survivors_count=0
    if [[ -n $CURRENT_PGID_FILE && -f $CURRENT_PGID_FILE ]]; then
        pgid=$(<"$CURRENT_PGID_FILE")
    fi
    if [[ -n $CURRENT_BUS_FILE && -f $CURRENT_BUS_FILE ]]; then
        address=$(<"$CURRENT_BUS_FILE")
    fi
    # 1. Группа запуска: timeout является её лидером и все потомки прогона
    #    (включая активированных dbus-daemon демонов) наследуют этот pgid.
    if [[ -n $pgid ]]; then
        qa_terminate_pgroup "$pgid" 3 || cleanup_failed=1
    fi
    if [[ -n $CURRENT_LAUNCH_PGID && $CURRENT_LAUNCH_PGID != "$pgid" ]]; then
        qa_terminate_pgroup "$CURRENT_LAUNCH_PGID" 3 || cleanup_failed=1
    fi
    # 1b. Окно запуска: CURRENT_LAUNCH_PID известен сразу после setsid, ещё
    # до того, как run-child.sh запишет pgid/адрес шины. Если сигнал пришёл
    # в этом окне, записанных группы и адреса может ещё не быть — тогда
    # сессию находим по ребёнку wrapper'а (timeout, лидер сессии, pgid=pid),
    # а wrapper дополнительно гасим по pid, чтобы прогон не жил дальше.
    if [[ -n $CURRENT_LAUNCH_PID ]]; then
        if [[ -z $pgid && -z $CURRENT_LAUNCH_PGID ]]; then
            for _attempt in $(seq 1 20); do
                launch_child=$(pgrep -P "$CURRENT_LAUNCH_PID" 2>/dev/null | head -n 1)
                if [[ -n $launch_child ]]; then
                    qa_terminate_pgroup "$launch_child" 3 || cleanup_failed=1
                    break
                fi
                qa_pid_alive "$CURRENT_LAUNCH_PID" || break
                sleep 0.05
            done
        fi
        if qa_pid_alive "$CURRENT_LAUNCH_PID"; then
            kill -TERM "$CURRENT_LAUNCH_PID" 2>/dev/null || true
            local waited=0
            while (( waited < 20 )) && qa_pid_alive "$CURRENT_LAUNCH_PID"; do
                sleep 0.1
                waited=$((waited + 1))
            done
            if qa_pid_alive "$CURRENT_LAUNCH_PID"; then
                kill -KILL "$CURRENT_LAUNCH_PID" 2>/dev/null || true
            fi
        fi
    fi
    # 2. Sweep по точному DBUS_SESSION_BUS_ADDRESS прогона: ловит демонов,
    #    ушедших в свою сессию/группу или переродившихся на subreaper.
    #    Адрес из файла в run_dir сверяется с белым списком временных шин и
    #    с захваченным до запуска адресом пользовательской шины: подмена
    #    файла сценарием не должна нацелить sweep на живую сессию.
    if [[ -n $address ]]; then
        if qa_address_is_safe_to_sweep "$address" "${USER_DBUS:-}"; then
            qa_terminate_bus_processes "$address" 3 "$$" || cleanup_failed=1
            local -a remaining=()
            mapfile -t remaining < <(qa_bus_pids "$address" "$$")
            survivors_count=${#remaining[@]}
        else
            cleanup_failed=1
            printf 'QA_CLEANUP: адрес %s отклонён как не принадлежащий временной шине\n' "$address" >&2
        fi
    fi
    local note
    note=$(printf 'QA_DBUS_CLEANUP pgid=%s bus_survivors=%s failed=%s' \
        "${pgid:-none}" "$survivors_count" "$cleanup_failed")
    printf '%s\n' "$note" >&2
    if [[ -n $CURRENT_LOG ]]; then
        printf '%s\n' "$note" >> "$CURRENT_LOG" || true
    fi
    CLEANUP_IN_PROGRESS=0
    trap 'exit 130' INT
    trap 'exit 143' TERM
    trap 'exit 129' HUP
    trap 'exit 131' QUIT
    return "$cleanup_failed"
}

run_exit_trap() {
    local rc=$?
    trap - EXIT INT TERM HUP QUIT
    if ! cleanup_current_run && [[ $rc -eq 0 ]]; then
        rc=1
    fi
    exit "$rc"
}
trap run_exit_trap EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
trap 'exit 131' QUIT

SCENARIO=${1:-}
case $SCENARIO in
    stock-konsole-xvfb|repro-drag-close|readiness-xvfb|command-xvfb|copy-path-xvfb|lines-xvfb|examples-xvfb|mcp-xvfb|tui-submit-xvfb|discovery-xvfb|menu-toggle-xvfb|agent-icon-xvfb|dbus-cleanup-xvfb) ;;
    *) printf 'Неизвестный QA-сценарий: %s\n' "$SCENARIO" >&2; exit 2 ;;
esac

RUNS=${QA_RUNS:-3}
[[ $RUNS =~ ^[1-9][0-9]*$ ]] || { printf 'QA_RUNS должен быть положительным целым\n' >&2; exit 2; }
TIMEOUT=${QA_TIMEOUT:-120}
USER_DBUS=${DBUS_SESSION_BUS_ADDRESS:-unix:path=/run/user/$(id -u)/bus}
if [[ -n ${QA_ARTIFACT_DIR:-} ]]; then
    REPORT_DIR=$QA_ARTIFACT_DIR
    mkdir -p "$REPORT_DIR"
else
    REPORT_DIR=$(mktemp -d "/tmp/konsole-qa-${SCENARIO}.XXXXXX") || exit 1
fi
REPORT_DIR=$(realpath "$REPORT_DIR")
RESULTS=$REPORT_DIR/results.tsv
printf 'scenario\trun\tstatus\trc\tseconds\tstage\tcategory\tlog\tscreenshot\tstages\n' > "$RESULTS"
printf 'QA_REPORT_DIR=%s\n' "$REPORT_DIR"

passed=0
failed=0
for run in $(seq 1 "$RUNS"); do
    run_dir=$(printf '%s/run-%03d' "$REPORT_DIR" "$run")
    mkdir -p "$run_dir"
    log=$run_dir/run.log
    # Hermetic временная шина: пустой servicedir подавляет активацию внешних
    # демонов (ksecretd, xdg-desktop-portal-kde, ...), см. qa/dbus-cleanup.sh.
    qa_write_dbus_session_config "$run_dir/dbus-session.conf" "$run_dir/dbus-services" \
        || { printf 'не удалось записать hermetic dbus session.conf в %s\n' "$run_dir" >&2; exit 1; }
    CURRENT_PGID_FILE=$run_dir/pgid
    CURRENT_BUS_FILE=$run_dir/dbus-address
    CURRENT_LOG=$log
    rm -f "$CURRENT_PGID_FILE" "$CURRENT_BUS_FILE"
    start=$SECONDS
    # setsid --wait даёт прогону собственную сессию/группу, которой внешний
    # раннер может управлять даже при INT/TERM самому себе: фон + wait
    # позволяет trap'ам сработать немедленно, а не после окончания
    # foreground-команды. --wait нужен, чтобы $! заведомо жил до конца
    # прогона и пробрасывал его rc: обычный setsid форкается, если успел
    # оказаться лидером группы, и тогда wait вернулся бы раньше времени.
    # Лидером группы прогона является timeout внутри новой сессии; его
    # pgid записывает run-child.sh в $CURRENT_PGID_FILE.
    QA_RUN_CHILD=1 \
    QA_RUN_DIR="$run_dir" \
    QA_USER_DBUS_ADDRESS="$USER_DBUS" \
    QA_DBUS_ADDRESS_FILE="$CURRENT_BUS_FILE" \
    QA_PGID_FILE="$CURRENT_PGID_FILE" \
    setsid --wait timeout --signal=TERM --kill-after=5s "$TIMEOUT" \
        dbus-run-session --config-file="$run_dir/dbus-session.conf" -- \
        "$SCRIPT_DIR/run-child.sh" "$SCRIPT_DIR/$SCENARIO.sh" > "$log" 2>&1 &
    CURRENT_LAUNCH_PID=$!
    # setsid --wait родитель остаётся в pgid раннера; лидер новой сессии —
    # его ребёнок (timeout, pgid = его pid). Захватываем pgid лидера как
    # групповой запасной путь очистки на случай, если run-child.sh не
    # успеет записать свои файлы.
    CURRENT_LAUNCH_PGID=
    for _attempt in $(seq 1 20); do
        launch_child=$(pgrep -P "$CURRENT_LAUNCH_PID" 2>/dev/null | head -n 1)
        if [[ -n $launch_child ]]; then
            CURRENT_LAUNCH_PGID=$(ps -o pgid= -p "$launch_child" 2>/dev/null | tr -d ' ') || CURRENT_LAUNCH_PGID=
            # Лидер новой сессии: pgid == pid ребёнка. В окне до setsid()
            # виден pgid раннера — такой захват не засчитываем, опрашиваем дальше.
            if [[ $CURRENT_LAUNCH_PGID == "$launch_child" ]]; then
                break
            fi
            CURRENT_LAUNCH_PGID=
        fi
        sleep 0.05
    done
    wait "$CURRENT_LAUNCH_PID"
    rc=$?
    CURRENT_LAUNCH_PID=
    CURRENT_LAUNCH_PGID=
    # Очистка после любого исхода (pass/fail/timeout): группа прогона и все
    # процессы временной шины. Утечка очистки сама является провалом прогона.
    if ! cleanup_current_run; then
        # Категорию самого сценария не затираем: dbus-cleanup пишем, только
        # если у прогона не было собственной причины отказа.
        if [[ ! -f $run_dir/failure-category ]]; then
            printf 'dbus-cleanup' > "$run_dir/failure-category"
        fi
        [[ $rc -ne 0 ]] || rc=1
    fi
    CURRENT_PGID_FILE=
    CURRENT_BUS_FILE=
    CURRENT_LOG=
    elapsed=$((SECONDS-start))
    stage_name=launch
    [[ ! -f $run_dir/stage ]] || stage_name=$(<"$run_dir/stage")
    category=other
    [[ ! -f $run_dir/failure-category ]] || category=$(<"$run_dir/failure-category")
    screenshot=-
    if [[ -f $run_dir/failure.png ]]; then
        screenshot=$run_dir/failure.png
    elif [[ -f $run_dir/failure.xwd ]]; then
        screenshot=$run_dir/failure.xwd
    fi
    stage_history=$(awk '/^STAGE / { print $2 }' "$log" | paste -sd, -)
    [[ -n $stage_history ]] || stage_history=-
    if [[ $rc -eq 0 ]]; then
        passed=$((passed + 1))
        printf 'PASS run=%d/%d seconds=%d\n' "$run" "$RUNS" "$elapsed"
        printf '%s\t%d\tpass\t0\t%d\t%s\t-\t-\t-\t%s\n' "$SCENARIO" "$run" "$elapsed" "$stage_name" "$stage_history" >> "$RESULTS"
        if [[ ${QA_KEEP_TMP:-0} != 1 ]]; then
            rm -rf "$run_dir"
        fi
    else
        failed=$((failed + 1))
        printf '%s\t%d\tfail\t%d\t%d\t%s\t%s\t%s\t%s\t%s\n' "$SCENARIO" "$run" "$rc" "$elapsed" "$stage_name" "$category" "$log" "$screenshot" "$stage_history" >> "$RESULTS"
        printf 'FAIL run=%d/%d stage=%s category=%s rc=%d\n' "$run" "$RUNS" "$stage_name" "$category" "$rc"
        printf '  log=%s\n' "$log"
        [[ $screenshot == - ]] || printf '  screenshot=%s\n' "$screenshot"
    fi
done

printf 'SUMMARY %s: %d/%d passed, %d failed\n' "$SCENARIO" "$passed" "$RUNS" "$failed"
printf 'RESULTS=%s\n' "$RESULTS"
[[ $failed -eq 0 ]]
