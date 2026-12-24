#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# Верификация KPLS-58: после QA-прогона не остаётся процессов временной
# D-Bus шины — ни после нормального выхода, ни после simulated timeout
# (soft: TERM до trap сценария; hard: TERM игнорируется, группа убивается
# по kill-after, inner cleanup не выполняется — работает только внешний
# sweep в run-xvfb.sh).
#
# Проверка не вакуумна: сценарий dbus-cleanup-xvfb порождает detached
# keeper и записывает состав шины во время прогона; чекер требует, чтобы
# keeper и plain sleeper присутствовали в этой записи и отсутствовали
# среди живых после прогона.
#
# Запуск: bash qa/dbus-cleanup-check.sh

set -uo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=qa/dbus-cleanup.sh
source "$SCRIPT_DIR/dbus-cleanup.sh"

WORK_DIR=$(mktemp -d /tmp/konsole-qa-dbus-cleanup-check.XXXXXX) || exit 1
printf 'DBUS_CLEANUP_CHECK_WORK=%s\n' "$WORK_DIR"
failures=0

record() {
    # record <case> <check> <ok|fail> <detail...>
    local case_name=$1 check=$2 result=$3
    shift 3
    printf '%s case=%s check=%s %s\n' "$result" "$case_name" "$check" "$*"
    [[ $result == PASS ]] || failures=$((failures + 1))
}

run_case() {
    local name=$1 hang=$2 expected_rc=$3
    local report_dir=$WORK_DIR/$name-report
    local stdout_log=$WORK_DIR/$name.stdout
    QA_RUNS=1 \
    QA_KEEP_TMP=1 \
    QA_ARTIFACT_DIR="$report_dir" \
    QA_TIMEOUT=20 \
    QA_DBUS_CLEANUP_HANG=$hang \
        "$SCRIPT_DIR/run-xvfb.sh" dbus-cleanup-xvfb > "$stdout_log" 2>&1
    local rc=$?
    if [[ $expected_rc == 0 ]]; then
        if [[ $rc -eq 0 ]]; then
            record "$name" exit-code PASS "rc=0"
        else
            record "$name" exit-code FAIL "rc=$rc ожидался 0; лог: $stdout_log"
        fi
    else
        if [[ $rc -ne 0 ]]; then
            record "$name" exit-code PASS "rc=$rc (timeout ожидаем)"
        else
            record "$name" exit-code FAIL "rc=0 при зависшем сценарии; лог: $stdout_log"
        fi
    fi

    local run_dir=$report_dir/run-001 address=
    if [[ -f $run_dir/dbus-address ]]; then
        address=$(<"$run_dir/dbus-address")
    fi
    if [[ -n $address ]]; then
        record "$name" bus-recorded PASS "address=${address%%,*}"
    else
        record "$name" bus-recorded FAIL "run-child не записал dbus-address"
        return
    fi

    local keeper='' plain='' stubborn=''
    [[ -f $run_dir/dbus-keeper.pid ]] && keeper=$(<"$run_dir/dbus-keeper.pid")
    [[ -f $run_dir/dbus-stubborn.pid ]] && stubborn=$(<"$run_dir/dbus-stubborn.pid")
    [[ -f $run_dir/dbus-plain-sleeper.pid ]] && plain=$(<"$run_dir/dbus-plain-sleeper.pid")
    local during=$run_dir/bus-pids-during.txt
    if [[ -s $during ]] && grep -qx "$keeper" "$during" 2>/dev/null; then
        record "$name" keeper-was-present PASS "keeper=$keeper в составе шины во время прогона"
    else
        record "$name" keeper-was-present FAIL "keeper=$keeper нет в bus-pids-during.txt"
    fi
    if [[ -s $during ]] && grep -qx "$plain" "$during" 2>/dev/null; then
        record "$name" plain-was-present PASS "plain sleeper=$plain в составе шины во время прогона"
    else
        record "$name" plain-was-present FAIL "plain sleeper=$plain нет в bus-pids-during.txt"
    fi
    if [[ -s $during ]] && grep -qx "$stubborn" "$during" 2>/dev/null; then
        record "$name" stubborn-was-present PASS "упорный keeper=$stubborn в составе шины во время прогона"
    else
        record "$name" stubborn-was-present FAIL "упорный keeper=$stubborn нет в bus-pids-during.txt"
    fi
    # Hermetic слой обязан быть доказан, а не просто записан: ни одна из
    # трёх активаций не должна удаться внутри временной шины.
    local act_file=$run_dir/dbus-activations.txt act_ok=0 act_activated=0 act_not=0
    if [[ -f $act_file ]]; then
        act_activated=$(grep -c '^activated ' "$act_file" || true)
        act_not=$(grep -c '^not-activated ' "$act_file" || true)
        [[ $act_activated == 0 && $act_not == 3 ]] && act_ok=1
        if (( act_ok == 1 )); then
            record "$name" activations-suppressed PASS "$(paste -sd ';' "$act_file")"
        else
            record "$name" activations-suppressed FAIL "activated=$act_activated not-activated=$act_not; $(paste -sd ';' "$act_file")"
        fi
    else
        record "$name" activations-suppressed FAIL "нет dbus-activations.txt"
    fi
    local launch_pgid=''
    [[ -f $run_dir/pgid ]] && launch_pgid=$(<"$run_dir/pgid")
    if [[ -n $launch_pgid ]] && ! qa_pgroup_alive "$launch_pgid"; then
        record "$name" launch-pgid-gone PASS "pgid=$launch_pgid мёртв"
    else
        record "$name" launch-pgid-gone FAIL "pgid=$launch_pgid ещё жив или не записан"
    fi

    local -a remaining=()
    mapfile -t remaining < <(qa_bus_pids "$address")
    if (( ${#remaining[@]} == 0 )); then
        record "$name" no-bus-survivors PASS "ноль процессов временной шины"
    else
        record "$name" no-bus-survivors FAIL "остались pid: ${remaining[*]}"
    fi
    if [[ -n $keeper ]] && ! qa_pid_alive "$keeper"; then
        record "$name" keeper-gone PASS "keeper=$keeper завершён"
    else
        record "$name" keeper-gone FAIL "keeper=$keeper ещё жив"
    fi
    if [[ -n $plain ]] && ! qa_pid_alive "$plain"; then
        record "$name" plain-gone PASS "plain sleeper=$plain завершён"
    else
        record "$name" plain-gone FAIL "plain sleeper=$plain ещё жив"
    fi
    if [[ -n $stubborn ]] && ! qa_pid_alive "$stubborn"; then
        record "$name" stubborn-gone PASS "упорный keeper=$stubborn завершён (TERM не помог, сработал KILL)"
    else
        record "$name" stubborn-gone FAIL "упорный keeper=$stubborn ещё жив"
    fi
}

run_case normal 0 0
run_case timeout-soft 1 nonzero
run_case timeout-hard hard nonzero

if (( failures == 0 )); then
    rm -rf "$WORK_DIR"
    printf 'DBUS-CLEANUP CHECK OK\n'
else
    printf 'DBUS-CLEANUP CHECK FAILED: %d checks failed, work dir kept: %s\n' \
        "$failures" "$WORK_DIR" >&2
fi
[[ $failures -eq 0 ]]
