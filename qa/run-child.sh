#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

# Внутренняя обёртка одного QA-прогона (KPLS-58).
#
# run-xvfb.sh запускает dbus-run-session, который порождает этот скрипт.
# До exec сценария записываем во внешние файлы точный адрес временной шины
# и pgid запуска: после завершения прогона внешняя очистка в run-xvfb.sh
# убьёт группу и все процессы с этим адресом в environ, включая
# D-Bus-активированные демоны, ушедшие от родителя тестового скрипта.

set -uo pipefail

scenario=${1:?run-child.sh требует путь к сценарию}

if [[ -n ${QA_DBUS_ADDRESS_FILE:-} && -n ${DBUS_SESSION_BUS_ADDRESS:-} ]]; then
    printf '%s' "$DBUS_SESSION_BUS_ADDRESS" > "$QA_DBUS_ADDRESS_FILE"
fi
if [[ -n ${QA_PGID_FILE:-} ]]; then
    ps -o pgid= -p "$$" | tr -d ' ' > "$QA_PGID_FILE"
fi

exec "$scenario"
