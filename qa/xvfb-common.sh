#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

QA_LABEL=${QA_LABEL:-QA}
MODE=${MODE:-plugin}
TMP_DIR=${QA_RUN_DIR:-$(mktemp -d)}
if [[ ${QA_RUN_CHILD:-0} == 1 ]]; then
    RUNTIME_DIR=$(mktemp -d /tmp/konsole-qa-runtime.XXXXXX)
    QA_EXTERNAL_RUNTIME=1
else
    RUNTIME_DIR=$TMP_DIR/runtime
    QA_EXTERNAL_RUNTIME=0
fi
RUNTIME_ROOT=$RUNTIME_DIR/konsole-agent
XVFB_PID=

# Помощники очистки потомков и D-Bus-активированных процессов (KPLS-58).
QA_COMMON_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=qa/dbus-cleanup.sh
source "$QA_COMMON_DIR/dbus-cleanup.sh"

# Discovery directory of a Konsole session id. New plugins name directories
# <session-base>-<hash>; older layouts used <konsolePid>-<sessionId> or the
# bare session id. Always fall back to meta.json's session id.
session_dir() {
    local id=$1 entry meta_id
    if [[ -d $RUNTIME_ROOT ]]; then
        for entry in "$RUNTIME_ROOT"/*; do
            [[ -d $entry ]] || continue
            if [[ ${entry##*/} == "$id" || ${entry##*/} == *-"$id" ]]; then
                printf '%s\n' "$entry"
                return 0
            fi
            [[ -f $entry/meta.json ]] || continue
            meta_id=$(python3 -c 'import json, sys
try:
    print(json.load(open(sys.argv[1])).get("id", ""))
except Exception:
    pass' "$entry/meta.json" 2>/dev/null) || meta_id=
            if [[ $meta_id == "$id" ]]; then
                printf '%s\n' "$entry"
                return 0
            fi
        done
    fi
    printf '%s\n' "$RUNTIME_ROOT/$id"
}
KONSOLE_PID=
OUT_PID=
WINDOW_ID=
STAGE_NAME=launch
QA_DISPLAY=${QA_DISPLAY:-}
QA_FAILED=0
read -r -a KONSOLE_LAUNCHER <<< "${KONSOLE_LAUNCHER:-}"

stage() {
    STAGE_NAME=$1
    printf '%s\n' "$STAGE_NAME" > "$TMP_DIR/stage"
    printf 'STAGE %s mode=%s pid=%s\n' "$STAGE_NAME" "$MODE" "${KONSOLE_PID:-none}"
}

qa_category() {
    case $1 in
        *xvfb*|*sigabrt*) printf 'start-xvfb-sigabrt' ;;
        *window-wait*|*launch*) printf 'window-wait' ;;
        *menu*|*enable*) printf 'context-menu' ;;
        *drag*|*drop*) printf 'drag' ;;
        *close*) printf 'closing' ;;
        *) printf 'other' ;;
    esac
}

qa_capture_failure() {
    [[ -n ${QA_DISPLAY:-} ]] || return 0
    if command -v import >/dev/null && DISPLAY=$QA_DISPLAY import -window root "$TMP_DIR/failure.png" 2>/dev/null; then
        :
    elif command -v xwd >/dev/null && DISPLAY=$QA_DISPLAY xwd -root -silent > "$TMP_DIR/failure.xwd" 2>/dev/null; then
        :
    fi
}

qa_fail() {
    trap - ERR
    QA_FAILED=1
    local reason=$*
    printf '%s\n' "$STAGE_NAME" > "$TMP_DIR/failure-stage"
    qa_category "$STAGE_NAME" > "$TMP_DIR/failure-category"
    printf '%s\n' "$reason" > "$TMP_DIR/failure-reason"
    qa_capture_failure
    printf '%s FAILED: %s\n' "$QA_LABEL" "$reason" >&2
    exit 1
}

qa_handle_error() {
    local rc=$1 line=$2 command=$3
    qa_fail "команда завершилась с rc=$rc на строке $line: $command"
}

qa_cleanup() {
    local status=$?
    # Во время очистки сигналы игнорируем: второй TERM не должен убить
    # cleanup посреди sweep (TERM по default disposition завершил бы bash).
    trap - ERR
    trap '' INT TERM HUP QUIT
    if [[ $status -ne 0 && $QA_FAILED -eq 0 ]]; then
        qa_capture_failure
    fi
    # Потомки сценария (шеллы Konsole, socat, python-проверки, фоновые
    # помощники): по отдельности известные PID ниже могут не покрыть всё,
    # что сценарий успел породить. D-Bus-активированные демоны потомками не
    # являются, их добивает sweep по точному адресу временной шины; сам
    # скрипт и предки (dbus-run-session/timeout/раннер) исключены — их гасит
    # внешняя очистка в run-xvfb.sh.
    local -a descendants=() bus_exclude=()
    mapfile -t descendants < <(qa_descendant_pids $$)
    if (( ${#descendants[@]} > 0 )); then
        qa_terminate_pids 2 "${descendants[@]}" || true
    fi
    # Sweep по шине — только с доказанным происхождением адреса: файл,
    # записанный run-child.sh именно для этого запуска, должен совпадать с
    # текущим адресом, а сам адрес обязан походить на временную шину.
    # Иначе ручной запуск сценария в живой сессии убил бы user bus.
    if [[ -n ${DBUS_SESSION_BUS_ADDRESS:-} && -n ${QA_DBUS_ADDRESS_FILE:-} && -f $QA_DBUS_ADDRESS_FILE ]]; then
        local recorded_bus=''
        recorded_bus=$(<"$QA_DBUS_ADDRESS_FILE")
        if [[ $recorded_bus == "$DBUS_SESSION_BUS_ADDRESS" ]] \
            && qa_address_is_safe_to_sweep "$DBUS_SESSION_BUS_ADDRESS" "${QA_USER_DBUS_ADDRESS:-}"; then
            mapfile -t bus_exclude < <(qa_ancestor_pids $$)
            qa_terminate_bus_processes "$DBUS_SESSION_BUS_ADDRESS" 2 "${bus_exclude[@]}" || true
        else
            printf 'QA_CLEANUP: inner sweep отклонён, адрес не подтверждён файлом прогона\n' >&2
        fi
    elif [[ -n ${DBUS_SESSION_BUS_ADDRESS:-} ]]; then
        printf 'QA_CLEANUP: inner sweep пропущен, нет файла адреса прогона\n' >&2
    fi
    if [[ -n $OUT_PID ]]; then
        kill "$OUT_PID" 2>/dev/null || true
        wait "$OUT_PID" 2>/dev/null || true
    fi
    if [[ -n $KONSOLE_PID ]]; then
        kill "$KONSOLE_PID" 2>/dev/null || true
        wait "$KONSOLE_PID" 2>/dev/null || true
    fi
    if [[ -n $XVFB_PID ]]; then
        kill "$XVFB_PID" 2>/dev/null || true
        wait "$XVFB_PID" 2>/dev/null || true
    fi
    if [[ $QA_EXTERNAL_RUNTIME == 1 ]]; then
        rm -rf "$RUNTIME_DIR"
    fi
    if [[ ${QA_RUN_CHILD:-0} != 1 && ${QA_KEEP_TMP:-0} != 1 ]]; then
        rm -rf "$TMP_DIR"
    else
        printf '%s files: %s\n' "$QA_LABEL" "$TMP_DIR"
    fi
    return "$status"
}

qa_init() {
    mkdir -p "$TMP_DIR"
    trap 'qa_handle_error $? $LINENO "$BASH_COMMAND"' ERR
    trap qa_cleanup EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
    set -E
    for command in Xvfb xdotool xwininfo xprop socat konsole qdbus6 realpath python3 comm; do
        command -v "$command" >/dev/null || qa_fail "не найдена команда $command"
    done
    if [[ $MODE == plugin ]]; then
        qa_require_menu_ocr
    fi
    mkdir -p "$TMP_DIR/home" "$TMP_DIR/config" "$TMP_DIR/data" "$TMP_DIR/cache" "$TMP_DIR/state" "$TMP_DIR/work" "$RUNTIME_DIR"
    chmod 700 "$RUNTIME_DIR"
    # Минимальный rc подавляет first-run мастер zsh/bash: он съедает ввод из
    # сокета и ломает сценарии ввода в терминал. combiningchars нужен, чтобы
    # combining-символ попадал в снимок как есть, а не как <0301>.
    printf "setopt combiningchars\n" > "$TMP_DIR/home/.zshrc"
    : > "$TMP_DIR/home/.bashrc"
    printf '[KonsoleWindow]\nEnableSecuritySensitiveDBusAPI=true\n' > "$TMP_DIR/config/konsolerc"
    printf 'QA_GIT_HEAD=%s\n' "$(git -C "$REPO_ROOT" rev-parse HEAD)"
}

qa_prepare_build() {
    stage build-check
    if [[ $MODE != plugin ]]; then
        BUILD_DIR=
        return 0
    fi
    [[ -n ${QA_BUILD_DIR:-} ]] || qa_fail "QA_BUILD_DIR обязателен для plugin-режима"
    BUILD_DIR=$(realpath "$QA_BUILD_DIR")
    EXPECTED_PLUGIN=$BUILD_DIR/konsoleplugins/konsole_agentsocketsplugin.so
    [[ -f $EXPECTED_PLUGIN ]] || qa_fail "плагин не собран в $BUILD_DIR"
    local source_mtime plugin_mtime
    source_mtime=$(git -C "$REPO_ROOT" log -1 --format=%ct -- src)
    plugin_mtime=$(stat -c %Y "$EXPECTED_PLUGIN")
    printf 'QA_PLUGIN_PATH=%s\n' "$EXPECTED_PLUGIN"
    printf 'QA_PLUGIN_MTIME=%s\n' "$(stat -c %y "$EXPECTED_PLUGIN")"
    printf 'QA_PLUGIN_SHA256=%s\n' "$(sha256sum "$EXPECTED_PLUGIN" | awk '{print $1}')"
    [[ $plugin_mtime -ge $source_mtime ]] || qa_fail "плагин старше последнего коммита src/: $EXPECTED_PLUGIN"
}

xdotool_qa() {
    DISPLAY=$QA_DISPLAY xdotool "$@"
}

qa_check_processes() {
    if [[ -n $XVFB_PID ]] && ! kill -0 "$XVFB_PID" 2>/dev/null; then
        qa_fail "Xvfb завершился на этапе $STAGE_NAME"
    fi
    if [[ -n $KONSOLE_PID ]] && ! kill -0 "$KONSOLE_PID" 2>/dev/null; then
        qa_fail "Konsole завершился на этапе $STAGE_NAME"
    fi
}

qa_wait_until() {
    local description=$1
    shift
    for _ in $(seq 1 "${QA_WAIT_ATTEMPTS:-100}"); do
        if "$@"; then
            return 0
        fi
        qa_check_processes
        sleep 0.1
    done
    qa_fail "таймаут: $description"
}

qa_start_xvfb() {
    stage xvfb-start
    if [[ -n $QA_DISPLAY ]]; then
        Xvfb "$QA_DISPLAY" -screen 0 1280x800x24 -nolisten tcp -noreset > "$TMP_DIR/xvfb.log" 2>&1 &
    else
        Xvfb -displayfd 3 -screen 0 1280x800x24 -nolisten tcp -noreset 3> "$TMP_DIR/display" > "$TMP_DIR/xvfb.log" 2>&1 &
    fi
    XVFB_PID=$!
    if [[ -z $QA_DISPLAY ]]; then
        qa_wait_until "Xvfb не сообщил displayfd" test -s "$TMP_DIR/display"
        QA_DISPLAY=:$(<"$TMP_DIR/display")
    fi
    export QA_DISPLAY
    printf 'QA_DISPLAY=%s\n' "$QA_DISPLAY"
    qa_wait_until "Xvfb не принимает соединения" xdotool_qa getdisplaygeometry
}

qa_dbus() {
    qdbus6 "org.kde.konsole-$KONSOLE_PID" "$@"
}

qa_session_alive() {
    local result
    result=$(qa_dbus "/Sessions/$1" org.kde.konsole.Session.processId 2>/dev/null || true)
    [[ $result =~ ^[0-9]+$ ]]
}

qa_session_closed() {
    ! qa_session_alive "$1"
}

qa_foreground_is_shell() {
    local shell_pid foreground_pid
    shell_pid=$(qa_dbus "/Sessions/$1" org.kde.konsole.Session.processId 2>/dev/null || true)
    foreground_pid=$(qa_dbus "/Sessions/$1" org.kde.konsole.Session.foregroundProcessId 2>/dev/null || true)
    [[ $shell_pid =~ ^[0-9]+$ && $foreground_pid == "$shell_pid" ]]
}

qa_window_exists() {
    qa_dbus "/Windows/$1" org.kde.konsole.Window.sessionCount >/dev/null 2>&1
}

qa_main_window_id() {
    qa_dbus "/konsole/MainWindow_$1" org.kde.KMainWindow.winId
}

qa_verify_user_bus_absent() {
    local user_bus=${QA_USER_DBUS_ADDRESS:-unix:path=/run/user/$(id -u)/bus} service owner
    service=org.kde.konsole-$KONSOLE_PID
    DBUS_SESSION_BUS_ADDRESS=$user_bus qdbus6 org.freedesktop.DBus / org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1 \
        || qa_fail "не удалось проверить пользовательскую D-Bus шину"
    owner=$(DBUS_SESSION_BUS_ADDRESS=$user_bus qdbus6 org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.NameHasOwner "$service" 2>/dev/null) \
        || qa_fail "не удалось запросить NameHasOwner на пользовательской шине"
    [[ $owner == false ]] || qa_fail "тестовый сервис $service найден на пользовательской шине"
    printf 'QA_USER_BUS_SERVICE=absent\n'
}

qa_verify_loaded_plugins() {
    mapfile -t loaded_plugins < <(awk '$6 ~ /konsole_agentsocketsplugin[.]so$/ {print $6}' "/proc/$KONSOLE_PID/maps" | sort -u)
    printf 'LOADED_PLUGINS mode=%s count=%s paths=%s\n' "$MODE" "${#loaded_plugins[@]}" "${loaded_plugins[*]:-}"
    if [[ $MODE == plugin ]]; then
        [[ ${#loaded_plugins[@]} -eq 1 ]] || qa_fail "ожидалась одна загруженная копия плагина"
        [[ ${loaded_plugins[0]} == "$EXPECTED_PLUGIN" ]] || qa_fail "загружена другая копия плагина: ${loaded_plugins[0]}"
        printf 'LOADED_PLUGIN_MTIME=%s\n' "$(stat -c %y "${loaded_plugins[0]}")"
    else
        [[ ${#loaded_plugins[@]} -eq 0 ]] || qa_fail "stock Konsole загрузил наш плагин"
    fi
}

qa_start_konsole() {
    stage window-wait
    local -a environment=(env -u WAYLAND_DISPLAY -u KONSOLE_AGENT_SESSION_NAME)
    if [[ $MODE != plugin ]]; then
        environment+=(-u QT_PLUGIN_PATH)
    fi
    environment+=(
        "DISPLAY=$QA_DISPLAY"
        "HOME=$TMP_DIR/home"
        "XDG_RUNTIME_DIR=$RUNTIME_DIR"
        "XDG_CONFIG_HOME=$TMP_DIR/config"
        "XDG_DATA_HOME=$TMP_DIR/data"
        "XDG_CACHE_HOME=$TMP_DIR/cache"
        "XDG_STATE_HOME=$TMP_DIR/state"
    )
    if [[ $MODE == plugin ]]; then
        environment+=("QT_PLUGIN_PATH=$BUILD_DIR")
    fi
    "${environment[@]}" "${KONSOLE_LAUNCHER[@]}" konsole --separate --builtin-profile --show-menubar --workdir "$TMP_DIR/work" "$@" \
        > "$TMP_DIR/konsole.log" 2>&1 &
    KONSOLE_PID=$!
    qa_wait_until "окно Konsole не появилось" bash -c 'DISPLAY=$1 xdotool search --onlyvisible --class konsole 2>/dev/null | head -n 1 | grep -q .' _ "$QA_DISPLAY"
    if [[ ${KONSOLE_PID_FROM_CHILD:-0} == 1 ]]; then
        read -r KONSOLE_PID < "/proc/$KONSOLE_PID/task/$KONSOLE_PID/children" || true
        [[ $KONSOLE_PID =~ ^[0-9]+$ ]] || qa_fail "не удалось определить PID Konsole"
    fi
    qa_wait_until "D-Bus Window/1 не появился" qa_window_exists 1
    qa_verify_user_bus_absent
    qa_verify_loaded_plugins
    WINDOW_ID=$(qa_main_window_id 1)
    qa_focus_window "$WINDOW_ID"
}

qa_window_is_focused() {
    [[ $(xdotool_qa getwindowfocus 2>/dev/null) == "$1" ]]
}

qa_focus_window() {
    xdotool_qa windowfocus "$1"
    qa_wait_until "фокус не перешёл на X11 window $1" qa_window_is_focused "$1"
}

qa_click_split_close() {
    local window_id=$1 geometry x y width close_x header_y
    geometry=$(xdotool_qa getwindowgeometry --shell "$window_id")
    x=$(awk -F= '$1 == "X" { print $2 }' <<< "$geometry")
    y=$(awk -F= '$1 == "Y" { print $2 }' <<< "$geometry")
    width=$(awk -F= '$1 == "WIDTH" { print $2 }' <<< "$geometry")
    [[ $x =~ ^-?[0-9]+$ && $y =~ ^-?[0-9]+$ && $width =~ ^[0-9]+$ ]] \
        || qa_fail "не удалось получить геометрию окна $window_id: $geometry"
    close_x=$((x + width - 15))
    # При --hide-toolbars menubar и tab bar занимают по 31 px, центр split header — следующие 15 px.
    header_y=$((y + 31 + 31 + 15))
    printf 'SPLIT_CLOSE_CLICK window=%s x=%d y=%d\n' "$window_id" "$close_x" "$header_y"
    xdotool_qa mousemove "$close_x" "$header_y" click 1
}

qa_visible_windows() {
    {
        xdotool_qa search --onlyvisible --class konsole 2>/dev/null || true
        DISPLAY=$QA_DISPLAY LC_ALL=C xwininfo -root -tree | awk '
            /^[[:space:]]+0x[[:xdigit:]]+/ { id = $1 }
            /Map State: IsViewable/ && id != "" { print id; id = "" }
        '
    } | sort -u
}

qa_require_menu_ocr() {
    local command lang langs
    for command in tesseract convert import; do
        command -v "$command" >/dev/null \
            || qa_fail "не найдена команда $command (нужна для выбора пункта меню по тексту)"
    done
    langs=$(tesseract --list-langs 2>/dev/null) \
        || qa_fail "tesseract --list-langs завершился с ошибкой"
    for lang in rus eng; do
        grep -qx "$lang" <<< "$langs" \
            || qa_fail "у tesseract нет языка $lang (нужен для OCR контекстного меню)"
    done
}

MENU_WINDOW_ID=
MENU_ITEM_X=
MENU_ITEM_Y=
MENU_ITEM_CONF=
MENU_ITEM_TEXT=
QA_MENU_CLICK_SEQ=0

# Ищет пункт открытого контекстного меню по тексту: скриншот окна меню,
# увеличение, OCR, пересчёт координат строки в экранные. Результат — в
# MENU_ITEM_X/Y/CONF/TEXT. Ровно одно вхождение, иначе qa_fail.
# С аргументом soft при нуле/нескольких совпадениях возвращает 1/2 без qa_fail.
qa_menu_item_coordinates() {
    local needle=$1 soft=${2:-} base shot scaled tsv geometry win_x win_y result
    QA_MENU_CLICK_SEQ=$((QA_MENU_CLICK_SEQ + 1))
    base=$TMP_DIR/menu-click-$(printf '%02d' "$QA_MENU_CLICK_SEQ")
    shot=$base.png
    scaled=$base-3x.png
    tsv=$base.tsv
    sleep "${QA_ACTION_DELAY:-0.2}"
    DISPLAY=$QA_DISPLAY import -window "$MENU_WINDOW_ID" "$shot" \
        || qa_fail "не удалось снять скриншот меню $MENU_WINDOW_ID"
    convert "$shot" -resize 300% "$scaled" \
        || qa_fail "не удалось увеличить скриншот меню $shot"
    tesseract "$scaled" "$base" -l rus+eng tsv 2>/dev/null \
        || qa_fail "tesseract не смог распознать скриншот меню $scaled"
    geometry=$(xdotool_qa getwindowgeometry --shell "$MENU_WINDOW_ID")
    win_x=$(awk -F= '$1 == "X" { print $2 }' <<< "$geometry")
    win_y=$(awk -F= '$1 == "Y" { print $2 }' <<< "$geometry")
    [[ $win_x =~ ^-?[0-9]+$ && $win_y =~ ^-?[0-9]+$ ]] \
        || qa_fail "не удалось получить позицию меню $MENU_WINDOW_ID: $geometry"
    result=$(awk -F'\t' -v needle="$needle" -v win_x="$win_x" -v win_y="$win_y" '
        NR == 1 || $1 != 5 { next }
        {
            key = $3 SUBSEP $4 SUBSEP $5
            word = $12
            for (i = 13; i <= NF; i++) word = word "\t" $i
            right = $7 + $9
            bottom = $8 + $10
            if (key in seen) {
                text[key] = text[key] " " word
                if ($7 < left[key]) left[key] = $7
                if ($8 < top[key]) top[key] = $8
                if (right > rgt[key]) rgt[key] = right
                if (bottom > bot[key]) bot[key] = bottom
                conf[key] += $11
                words[key]++
            } else {
                seen[key] = 1
                text[key] = word
                left[key] = $7; top[key] = $8; rgt[key] = right; bot[key] = bottom
                conf[key] = $11
                words[key] = 1
            }
        }
        END {
            total = 0
            for (key in seen) {
                rest = text[key]
                while ((pos = index(rest, needle)) > 0) {
                    total++
                    fx = int((left[key] + rgt[key]) / 2)
                    fy = int((top[key] + bot[key]) / 2)
                    fconf = conf[key] / words[key]
                    ftext = text[key]
                    rest = substr(rest, pos + length(needle))
                }
            }
            if (total == 1) {
                printf "%d %d %.0f %d %d %s\n", win_x + int(fx / 3), win_y + int(fy / 3), fconf, fx, fy, ftext
            } else {
                printf "matches=%d\n", total
            }
        }' "$tsv")
    if [[ $result == matches=* ]]; then
        printf 'needle=%s\nmatches=%s\n' "$needle" "${result#matches=}" > "$base.txt"
        if [[ $soft == soft ]]; then
            [[ ${result#matches=} == 0 ]] && return 1
            return 2
        fi
        qa_fail "пункт меню \"$needle\": ожидалось ровно одно вхождение, OCR нашёл ${result#matches=} (артефакты: $shot, $tsv)"
    fi
    local scaled_x scaled_y
    read -r MENU_ITEM_X MENU_ITEM_Y MENU_ITEM_CONF scaled_x scaled_y MENU_ITEM_TEXT <<< "$result"
    {
        printf 'needle=%s\n' "$needle"
        printf 'found=%s\n' "$MENU_ITEM_TEXT"
        printf 'confidence=%s\n' "$MENU_ITEM_CONF"
        printf 'scaled-center=%s,%s\n' "$scaled_x" "$scaled_y"
        printf 'screen=%s,%s\n' "$MENU_ITEM_X" "$MENU_ITEM_Y"
        printf 'menu-window=%s at %s,%s\n' "$MENU_WINDOW_ID" "$win_x" "$win_y"
        printf 'screenshot=%s\nscaled=%s\ntsv=%s\n' "$shot" "$scaled" "$tsv"
    } > "$base.txt"
    printf 'MENU_CLICK needle=%s seq=%d x=%s y=%s conf=%s\n' \
        "$needle" "$QA_MENU_CLICK_SEQ" "$MENU_ITEM_X" "$MENU_ITEM_Y" "$MENU_ITEM_CONF"
}

# Проверяет наличие пункта в открытом меню: 0 — ровно один, 1 — нет,
# иначе (OCR сломан или несколько совпадений) qa_fail, а не молчаливый 1.
qa_menu_has_item() {
    local needle=$1 rc=0
    qa_menu_item_coordinates "$needle" soft >/dev/null 2>&1 || rc=$?
    case $rc in
        0) return 0 ;;
        1) return 1 ;;
        *) qa_fail "проверка пункта меню \"$needle\" не удалась: rc=$rc (ожидалось 0 или 1)" ;;
    esac
}

qa_click_menu_item() {
    qa_menu_item_coordinates "$1"
    xdotool_qa mousemove "$MENU_ITEM_X" "$MENU_ITEM_Y" click 1
}

qa_open_context_menu() {
    local x=$1 y=$2 before=$TMP_DIR/menu-before.txt after=$TMP_DIR/menu-after.txt
    qa_visible_windows > "$before"
    xdotool_qa mousemove "$x" "$y" click 3
    MENU_WINDOW_ID=
    for _ in $(seq 1 "${QA_WAIT_ATTEMPTS:-100}"); do
        qa_visible_windows > "$after"
        MENU_WINDOW_ID=$(comm -13 "$before" "$after" | head -n 1)
        [[ -n $MENU_WINDOW_ID ]] && return 0
        qa_check_processes
        sleep 0.1
    done
    qa_fail "контекстное меню не появилось"
}

qa_menu_closed() {
    [[ -z ${MENU_WINDOW_ID:-} ]] && return 0
    qa_visible_windows | awk -v id="$MENU_WINDOW_ID" '$0 == id { found=1 } END { exit found ? 1 : 0 }'
}

qa_close_menu() {
    xdotool_qa key Escape
    qa_wait_until "контекстное меню не закрылось" qa_menu_closed
}

qa_wait_for_path() {
    qa_wait_until "не появился путь $1" test -e "$1"
}

qa_wait_for_missing() {
    qa_wait_until "путь не удалён: $1" test ! -e "$1"
}

qa_file_has_bye() {
    [[ -f $1 && $(<"$1") == *'{"type":"bye"}'* ]]
}

qa_wait_for_bye() {
    qa_wait_until "bye не получен в $1" qa_file_has_bye "$1"
}

start_out() {
    : > "$2"
    socat -u UNIX-CONNECT:"$1/out" CREATE:"$2" &
    OUT_PID=$!
    qa_wait_until "out-клиент не получил начальный snapshot из $1/out" test -s "$2"
}

stop_out() {
    wait "$OUT_PID"
    OUT_PID=
}

send_text() {
    printf '{"type":"text","text":"%s"}\n' "$2" | socat -t 0.2 - UNIX-CONNECT:"$1/in"
}

send_enter() {
    printf '%s\n' '{"type":"key","key":"enter"}' | socat -t 0.2 - UNIX-CONNECT:"$1/in"
}

send_command() {
    send_text "$1" "$2"
    send_enter "$1"
}

qa_session_command() {
    if [[ $MODE == plugin && -S $(session_dir "$1")/in ]]; then
        send_command "$(session_dir "$1")" "$2"
    else
        qa_dbus "/Sessions/$1" org.kde.konsole.Session.runCommand "$2"
    fi
}

qa_session_in_ready() {
    [[ -S $(session_dir "$1")/in ]]
}

qa_enable_session() {
    local window=$1 session=$2 x=$3 y=$4
    qa_dbus "/Windows/$window" org.kde.konsole.Window.setCurrentSession "$session"
    qa_open_context_menu "$x" "$y"
    qa_click_menu_item "Agent sockets"
    qa_wait_until "не появился путь in сессии $session" qa_session_in_ready "$session"
    qa_wait_until "меню не закрылось после включения" qa_menu_closed
}

qa_disable_session() {
    local window=$1 session=$2 x=$3 y=$4 directory
    directory=$(session_dir "$session")
    qa_dbus "/Windows/$window" org.kde.konsole.Window.setCurrentSession "$session"
    qa_open_context_menu "$x" "$y"
    qa_click_menu_item "Agent sockets"
    qa_wait_for_missing "$directory"
    qa_wait_until "меню не закрылось после выключения" qa_menu_closed
}

qa_new_session() {
    local window=$1 expected=$2 actual
    actual=$(qa_dbus "/Windows/$window" org.kde.konsole.Window.newSession)
    [[ $actual == "$expected" ]] || qa_fail "newSession вернул $actual вместо $expected"
    qa_wait_until "D-Bus session $actual не появилась" qa_session_alive "$actual"
}

qa_view_count() {
    local text ids count=1
    text=$(qa_dbus "/Windows/$1" org.kde.konsole.Window.viewHierarchy 2>/dev/null | tail -n 1 || true)
    [[ $text =~ \[([0-9|]+)\] ]] || {
        printf '0'
        return 0
    }
    ids=${BASH_REMATCH[1]}
    while [[ $ids == *'|'* ]]; do
        count=$((count + 1))
        ids=${ids#*|}
    done
    printf '%s' "$count"
}

qa_view_count_is() {
    [[ $(qa_view_count "$1") == "$2" ]]
}

qa_current_view() {
    local layout
    layout=$(qa_dbus "/Windows/$1" org.kde.konsole.Window.viewHierarchy | tail -n 1)
    [[ $layout =~ \[([0-9]+)\] ]] || qa_fail "не удалось определить активный view: $layout"
    printf '%s' "${BASH_REMATCH[1]}"
}

qa_create_split() {
    local window=$1 expected=$2 view_id result
    view_id=$(qa_current_view "$window")
    result=$(qa_dbus "/Windows/$window" org.kde.konsole.Window.createSplit "$view_id" true)
    [[ $result == true ]] || qa_fail "createSplit завершился: $result"
    qa_wait_until "D-Bus session $expected не появилась" qa_session_alive "$expected"
    qa_wait_until "split не дал два view" qa_view_count_is "$window" 2
}

qa_close_session() {
    local directory=
    if [[ $MODE == plugin ]]; then
        directory=$(session_dir "$1")
    fi
    qa_session_command "$1" exit
    qa_wait_until "D-Bus session $1 не закрылась" qa_session_closed "$1"
    if [[ $MODE == plugin ]]; then
        qa_wait_for_missing "$directory"
    fi
}

qa_detach_tab() {
    local result
    result=$(qa_dbus /konsole/MainWindow_1 org.kde.KMainWindow.activateAction detach-tab)
    [[ $result == true ]] || qa_fail "detach-tab завершился: $result"
    qa_wait_until "detach не создал Window/2" qa_window_exists 2
    DETACHED_WINDOW_ID=$(qa_main_window_id 2)
}

qa_wait_process_exit() {
    for _ in $(seq 1 "${QA_WAIT_ATTEMPTS:-100}"); do
        kill -0 "$KONSOLE_PID" 2>/dev/null || return 0
        sleep 0.1
    done
    qa_fail "Konsole не завершился"
}
