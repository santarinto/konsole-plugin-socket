#!/usr/bin/env sh
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
# Read one snapshot from a session and optionally send a shell command.
# Usage: ROOT=/run/user/1000/konsole-agent/my-project-a1b2c3d4 examples/socat.sh ["echo hello"]
set -eu

ROOT=${ROOT:?set ROOT to the session discovery directory}
TIMEOUT=${TIMEOUT:-2}

timeout "$TIMEOUT" socat -u UNIX-CONNECT:"$ROOT/out" - 2>/dev/null | head -n 1 || true

if [ "$#" -gt 0 ]; then
    text=$(printf '%s' "$1" | python3 -c 'import json, sys; print(json.dumps(sys.stdin.read()))')
    printf '{"type":"text","text":%s}\n{"type":"key","key":"enter"}\n' "$text" \
        | socat - UNIX-CONNECT:"$ROOT/in"
    echo "sent: $1"
fi
