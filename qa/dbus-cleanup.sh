#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# Общие помощники очистки процессов QA-прогона (KPLS-58).
#
# Проблема: dbus-run-session внутри запускает dbus-daemon, а тот по D-Bus
# активирует сервисы (ksecretd, xdg-desktop-portal-kde и др.). Активированные
# демоны не являются потомками тестового скрипта (их родитель — ближайший
# subreaper, обычно systemd --user), поэтому обычный выход, failure и даже
# graceful выход dbus-daemon их не убивают: они остаются orphaned с чужим
# (уже мёртвым) DBUS_SESSION_BUS_ADDRESS в environ.
#
# Защита в три слоя, все слои нужны:
# 1. Hermetic session.conf (qa_write_dbus_session_config): у временной шины
#    нет стандартных service dirs, поэтому ksecretd/portal/keyring и прочие
#    внешние сервисы не активируются вовсе. Работает, даже если внешний
#    раннер убьют SIGKILL.
# 2. Outer sweep в run-xvfb.sh: процессная группа запуска (setsid) и все
#    процессы с точным DBUS_SESSION_BUS_ADDRESS прогона в environ получают
#    TERM, затем KILL. Ловит и ушедших в свою сессию/группу, и переродившихся
#    на subreaper демонов.
# 3. Inner cleanup в xvfb-common.sh: потомки тестового скрипта и процессы
#    его шины (кроме самого скрипта и предков) перед выходом.
#
# Функции только определяют поведение; библиотека ничего не запускает при
# source. Она рассчитана на Linux с /proc и python3.

qa_pid_alive() {
    local pid=$1 stat state
    [[ $pid =~ ^[0-9]+$ ]] || return 1
    kill -0 "$pid" 2>/dev/null || return 1
    [[ -r /proc/$pid/stat ]] || return 1
    stat=$(</proc/"$pid"/stat)
    stat=${stat##*) }
    read -r state _ <<< "$stat"
    [[ $state != Z ]]
}

qa_pgroup_alive() {
    local pgid=$1
    [[ $pgid =~ ^[0-9]+$ ]] || return 1
    python3 - "$pgid" <<'PY'
import glob, sys
pgid = sys.argv[1]
for path in glob.glob('/proc/[0-9]*/stat'):
    try:
        fields = open(path).read().rsplit(') ', 1)[1].split()
    except Exception:
        continue
    # fields: state ppid pgrp session ...
    if len(fields) > 2 and fields[0] != 'Z' and fields[2] == pgid:
        raise SystemExit(0)
raise SystemExit(1)
PY
}

qa_current_pgid() {
    ps -o pgid= -p "$$" | tr -d ' '
}

# qa_bus_pids <exact DBUS_SESSION_BUS_ADDRESS> [exclude-pid ...]
# Печатает по одному pid в строке: процессы, у которых в environ есть точная
# запись DBUS_SESSION_BUS_ADDRESS=<address>. Сканер (python3) и его родитель
# (подшелл process substitution, унаследовавший environ вызывающего) исключаются сами.
qa_bus_pids() {
    local address=$1
    shift
    [[ -n $address ]] || return 0
    python3 - "$address" "$@" <<'PY'
import glob, os, sys
address = sys.argv[1].encode()
exclude = {os.getpid(), os.getppid()}
for arg in sys.argv[2:]:
    try:
        exclude.add(int(arg))
    except ValueError:
        pass
needle = b'DBUS_SESSION_BUS_ADDRESS=' + address
for path in glob.glob('/proc/[0-9]*/environ'):
    pid = int(path.split('/')[2])
    if pid in exclude:
        continue
    try:
        with open(path, 'rb') as fh:
            entries = fh.read().split(b'\0')
    except OSError:
        continue
    if needle not in entries:
        continue
    try:
        fields = open(f'/proc/{pid}/stat').read().rsplit(') ', 1)[1].split()
        if fields[0] == 'Z':
            continue
    except Exception:
        continue
    print(pid)
PY
}

# Потомки корня (без самого корня), каждый pid в отдельной строке.
qa_descendant_pids() {
    local root=$1
    python3 - "$root" <<'PY'
import glob, sys
root = int(sys.argv[1])
children = {}
for path in glob.glob('/proc/[0-9]*/stat'):
    try:
        pid = int(path.split('/')[2])
        ppid = int(open(path).read().rsplit(') ', 1)[1].split()[1])
    except Exception:
        continue
    children.setdefault(ppid, []).append(pid)
queue = list(children.get(root, []))
seen = set(queue)
out = []
while queue:
    pid = queue.pop(0)
    out.append(pid)
    for child in children.get(pid, []):
        if child not in seen:
            seen.add(child)
            queue.append(child)
for pid in out:
    print(pid)
PY
}

# Предки pid, включая сам pid, от корня вверх.
qa_ancestor_pids() {
    local pid=$1
    python3 - "$pid" <<'PY'
import sys
pid = int(sys.argv[1])
seen = set()
while pid > 1 and pid not in seen:
    seen.add(pid)
    print(pid)
    try:
        pid = int(open(f'/proc/{pid}/stat').read().rsplit(') ', 1)[1].split()[1])
    except Exception:
        break
PY
}

# qa_terminate_pids <grace-seconds> <pid...>
# TERM всем, ожидание до grace, затем KILL выжившим. rc=1, если кто-то остался.
qa_terminate_pids() {
    local grace=$1
    shift
    local -a pids=("$@")
    (( ${#pids[@]} > 0 )) || return 0
    kill -TERM "${pids[@]}" 2>/dev/null || true
    local waited=0 pid alive
    while (( waited < grace * 10 )); do
        alive=0
        for pid in "${pids[@]}"; do
            qa_pid_alive "$pid" && alive=1
        done
        (( alive == 0 )) && break
        sleep 0.1
        waited=$((waited + 1))
    done
    local -a survivors=()
    for pid in "${pids[@]}"; do
        qa_pid_alive "$pid" && survivors+=("$pid")
    done
    (( ${#survivors[@]} > 0 )) || return 0
    kill -KILL "${survivors[@]}" 2>/dev/null || true
    waited=0
    while (( waited < 20 )); do
        alive=0
        for pid in "${survivors[@]}"; do
            qa_pid_alive "$pid" && alive=1
        done
        (( alive == 0 )) && break
        sleep 0.1
        waited=$((waited + 1))
    done
    for pid in "${survivors[@]}"; do
        if qa_pid_alive "$pid"; then
            printf 'QA_CLEANUP: процесс %s не завершился после TERM/KILL\n' "$pid" >&2
            return 1
        fi
    done
    return 0
}

# qa_terminate_pgroup <pgid> [grace-seconds]
# Убивает группу целиком. Отказывается трогать собственную группу вызывающего
# (страховка от самоубийства inner cleanup) и pgid <= 1.
qa_terminate_pgroup() {
    local pgid=$1 grace=${2:-3}
    [[ $pgid =~ ^[0-9]+$ ]] || return 0
    (( pgid > 1 )) || return 0
    [[ $pgid != "$(qa_current_pgid)" ]] || return 0
    qa_pgroup_alive "$pgid" || return 0
    kill -TERM -- "-$pgid" 2>/dev/null || true
    local waited=0
    while (( waited < grace * 10 )); do
        qa_pgroup_alive "$pgid" || break
        sleep 0.1
        waited=$((waited + 1))
    done
    if qa_pgroup_alive "$pgid"; then
        kill -KILL -- "-$pgid" 2>/dev/null || true
        waited=0
        while (( waited < 20 )); do
            qa_pgroup_alive "$pgid" || break
            sleep 0.1
            waited=$((waited + 1))
        done
    fi
    if qa_pgroup_alive "$pgid"; then
        printf 'QA_CLEANUP: процессная группа %s не завершилась после TERM/KILL\n' "$pgid" >&2
        return 1
    fi
    return 0
}

# qa_address_is_safe_to_sweep <address> [user-bus-address]
# Sweep по адресу в environ — это TERM/KILL процессов, поэтому адрес обязан
# доказуемо принадлежать временной шине прогона: dbus-daemon из hermetic
# конфига с listen unix:tmpdir=/tmp всегда создаёт unix:path=/tmp/dbus-*.
# Всё остальное (user bus /run/user/<uid>/bus и любые иные адреса) отклоняется:
# иначе ручной запуск сценария в десктопном окружении убил бы живую сессию.
qa_address_is_safe_to_sweep() {
    local address=$1 user_address=${2:-}
    [[ $address == unix:path=/tmp/dbus-* ]] || return 1
    [[ -z $user_address || $address != "$user_address" ]] || return 1
    return 0
}

# qa_terminate_bus_processes <address> [grace-seconds] [exclude-pid ...]
# Убивает все процессы с точным адресом временной шины в environ и проверяет,
# что после этого никого не осталось (второй проход ловит вновь появившихся).
# rc=1, если выжившие остались.
qa_terminate_bus_processes() {
    local address=$1 grace=${2:-3}
    shift 2
    [[ -n $address ]] || return 0
    if ! qa_address_is_safe_to_sweep "$address"; then
        printf 'QA_CLEANUP: адрес %s не похож на временную шину прогона, sweep отклонён\n' "$address" >&2
        return 1
    fi
    for _pass in 1 2; do
        local -a pids=()
        mapfile -t pids < <(qa_bus_pids "$address" "$@")
        (( ${#pids[@]} > 0 )) || break
        qa_terminate_pids "$grace" "${pids[@]}" || true
    done
    local -a survivors=()
    mapfile -t survivors < <(qa_bus_pids "$address" "$@")
    if (( ${#survivors[@]} > 0 )); then
        printf 'QA_CLEANUP: остались процессы временной D-Bus шины %s: %s\n' \
            "$address" "${survivors[*]}" >&2
        return 1
    fi
    return 0
}

# qa_write_dbus_session_config <config-path> <services-dir>
# Конфиг временной сессии без стандартных service dirs: единственная
# разрешённая директория сервисов — пустой QA-каталог прогона. Поэтому
# D-Bus не может активировать ksecretd, xdg-desktop-portal*,
# gnome-keyring и подобные демоны внутри теста (они отвечают ошибкой
# "name not provided", которую вызывающие стороны обрабатывают штатно).
# Политика и лимиты повторяют стандартный session.conf в объёме, нужном QA.
qa_write_dbus_session_config() {
    local config=$1 servicedir=$2
    mkdir -p "$servicedir" || return 1
    local escaped=$servicedir
    escaped=${escaped//&/&amp;}
    escaped=${escaped//</&lt;}
    escaped=${escaped//>/&gt;}
    escaped=${escaped//\"/&quot;}
    cat > "$config" <<EOF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" "http://www.freedesktop.org/bus/busconfig.dtd">
<busconfig>
  <type>session</type>
  <keep_umask/>
  <listen>unix:tmpdir=/tmp</listen>
  <auth>EXTERNAL</auth>
  <servicedir>$escaped</servicedir>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
  <limit name="max_incoming_bytes">1000000000</limit>
  <limit name="max_incoming_unix_fds">250000000</limit>
  <limit name="max_outgoing_bytes">1000000000</limit>
  <limit name="max_outgoing_unix_fds">250000000</limit>
  <limit name="max_message_size">1000000000</limit>
  <limit name="service_start_timeout">120000</limit>
  <limit name="auth_timeout">240000</limit>
  <limit name="pending_fd_timeout">150000</limit>
  <limit name="max_completed_connections">100000</limit>
  <limit name="max_incomplete_connections">10000</limit>
  <limit name="max_connections_per_user">100000</limit>
  <limit name="max_pending_service_starts">10000</limit>
  <limit name="max_names_per_connection">50000</limit>
  <limit name="max_match_rules_per_connection">50000</limit>
  <limit name="max_replies_per_connection">50000</limit>
</busconfig>
EOF
}
