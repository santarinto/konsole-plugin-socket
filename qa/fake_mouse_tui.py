#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Minimal TUI stub with xterm mouse tracking (DECSET 1000/1002/1006).

Used by qa/menu-toggle-xvfb.sh to verify that Plugins -> Agent sockets works
while the foreground program captures right clicks.
"""
import os
import sys
import termios
import time
import tty

log_path = sys.argv[1]
log = open(log_path, "ab", buffering=0)
start = time.time()


def note(data: bytes) -> None:
    log.write(b"%.3f " % (time.time() - start) + repr(data).encode() + b"\n")


def data(chunk: bytes) -> None:
    log.write(b"%.3f DATA " % (time.time() - start) + chunk.hex().encode() + b"\n")


fd = sys.stdin.fileno()
old = termios.tcgetattr(fd)
tty.setraw(fd)
out = sys.stdout.buffer
# 1000: button press/release, 1002: button-event tracking, 1006: SGR coords.
out.write(b"\x1b[?1000h\x1b[?1002h\x1b[?1006hFAKE-OPENCODE mouse-tracking\r\n")
out.flush()
note(b"<ready>")
try:
    while True:
        chunk = os.read(fd, 65536)
        if not chunk:
            break
        data(chunk)
        if chunk == b"\x03":
            break
finally:
    termios.tcsetattr(fd, termios.TCSADRAIN, old)
    out.write(b"\x1b[?1006l\x1b[?1002l\x1b[?1000lFAKE-OPENCODE exit\r\n")
    out.flush()
