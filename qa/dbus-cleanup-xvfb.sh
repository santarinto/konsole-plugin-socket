#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# Регрессионный сценарий KPLS-58: процессы прогона не должны переживать
# ни обычный выход, ни simulated timeout.
#
# Сценарий намеренно:
# - пробует активировать секреты/portal через временную шину (в hermetic
#   конфиге обязателен именно ServiceUnknown; положительный контроль —
#   собственный сервис на отдельной контрольной шине; результат пишется
#   в dbus-activations.txt);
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
# Положительный контроль: собственный сервис, который гарантированно
# активируется на шине с непустым servicedir. Без него ServiceUnknown на
# hermetic шине не отличить от отсутствующих на хосте пакетов.
stage control-activation
if python3 -c 'from gi.repository import Gio' >/dev/null 2>&1; then
    mkdir -p "$TMP_DIR/control-services"
    cat > "$TMP_DIR/control-service.py" <<'PY'
from gi.repository import Gio, GLib

loop = GLib.MainLoop()
XML = """
<node>
  <interface name="org.kde.Kpls58Control">
    <method name="Ping"><arg type="s" direction="out"/></method>
  </interface>
</node>
"""

def on_bus_acquired(connection, _name):
    info = Gio.DBusNodeInfo.new_for_xml(XML)
    connection.register_object(
        "/org/kde/Kpls58Control", info.interfaces[0], on_method_call, None, None)

def on_method_call(_conn, _sender, _path, _iface, method, _params, invocation):
    if method == "Ping":
        invocation.return_value(GLib.Variant("(s)", ("pong",)))
    else:
        invocation.return_error_literal(
            Gio.dbus_error_quark(), Gio.DBusError.UNKNOWN_METHOD, method)

Gio.bus_own_name(
    Gio.BusType.SESSION, "org.kde.Kpls58Control", Gio.BusNameOwnerFlags.NONE,
    on_bus_acquired, lambda _c, _n: None, lambda _c, _n: loop.quit())
loop.run()
PY
    printf '[D-BUS Service]\nName=org.kde.Kpls58Control\nExec=/usr/bin/python3 %s/control-service.py\n' "$TMP_DIR" \
        > "$TMP_DIR/control-services/org.kde.Kpls58Control.service"
    cat > "$TMP_DIR/control-session.conf" <<EOF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" "http://www.freedesktop.org/bus/busconfig.dtd">
<busconfig>
  <type>session</type>
  <keep_umask/>
  <listen>unix:tmpdir=/tmp</listen>
  <auth>EXTERNAL</auth>
  <servicedir>$TMP_DIR/control-services</servicedir>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
    if timeout 15 dbus-run-session --config-file="$TMP_DIR/control-session.conf" -- \
        gdbus call --session --dest org.kde.Kpls58Control \
        --object-path /org/kde/Kpls58Control --method org.kde.Kpls58Control.Ping >/dev/null 2>&1; then
        printf 'control-activated org.kde.Kpls58Control\n' >> "$TMP_DIR/dbus-activations.txt"
    else
        printf 'control-failed org.kde.Kpls58Control\n' >> "$TMP_DIR/dbus-activations.txt"
    fi
else
    printf 'control-unavailable python3-gi\n' >> "$TMP_DIR/dbus-activations.txt"
fi

# Реальные сервисы hermetic шины: успехом считаем только доказанное
# ServiceUnknown (имя не выдано ни одним .service файлом). Голый провал
# Introspect ничего не доказывает: сервис мог стартовать и ответить ошибкой.
stage activate-daemons
for dest in org.kde.secretservicecompat org.freedesktop.impl.portal.desktop.kde org.freedesktop.portal.Desktop; do
    rc=0
    out=$(timeout 10 gdbus call --session --dest "$dest" --object-path / \
        --method org.freedesktop.DBus.Introspectable.Introspect 2>&1) || rc=$?
    if [[ $rc -eq 0 ]]; then
        printf 'activated %s\n' "$dest" >> "$TMP_DIR/dbus-activations.txt"
    elif [[ $out == *'org.freedesktop.DBus.Error.ServiceUnknown'* ]]; then
        printf 'service-unknown %s\n' "$dest" >> "$TMP_DIR/dbus-activations.txt"
    else
        printf 'other-error %s\n' "$dest" >> "$TMP_DIR/dbus-activations.txt"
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
