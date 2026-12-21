#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

set -uo pipefail
trap 'exit 130' INT
trap 'exit 143' TERM

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
SCENARIO=$1
case $SCENARIO in
    stock-konsole-xvfb|repro-drag-close|readiness-xvfb|command-xvfb|copy-path-xvfb|lines-xvfb|examples-xvfb|mcp-xvfb|tui-submit-xvfb|discovery-xvfb|menu-toggle-xvfb|agent-icon-xvfb) ;;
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
    start=$SECONDS
    QA_RUN_CHILD=1 \
    QA_RUN_DIR="$run_dir" \
    QA_USER_DBUS_ADDRESS="$USER_DBUS" \
        timeout --signal=TERM --kill-after=5s "$TIMEOUT" \
        dbus-run-session -- "$SCRIPT_DIR/$SCENARIO.sh" > "$log" 2>&1
    rc=$?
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
