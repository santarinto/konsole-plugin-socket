#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Minimal Konsole Agent Sockets client.

Reads the initial snapshot from <root>/out and optionally sends a shell command
to <root>/in. <root> is the discovery directory of an enabled session, for
example $XDG_RUNTIME_DIR/konsole-agent/my-project-a1b2c3d4.
"""
import argparse
import json
import socket


def read_frame(connection):
    data = b""
    while b"\n" not in data:
        chunk = connection.recv(65536)
        if not chunk:
            raise SystemExit("socket closed before a frame")
        data += chunk
    frame, _, _ = data.partition(b"\n")
    return json.loads(frame)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", help="session discovery directory, e.g. $XDG_RUNTIME_DIR/konsole-agent/my-project-a1b2c3d4")
    parser.add_argument("--run", help="shell command to send to the session")
    args = parser.parse_args()

    output = socket.socket(socket.AF_UNIX)
    output.settimeout(3)
    output.connect(args.root + "/out")
    snapshot = read_frame(output)
    output.close()
    print(f"snapshot {snapshot['columns']}x{snapshot['rows']} seq={snapshot['seq']} epoch={snapshot['epoch']}")
    for line in snapshot["lines"]:
        if line.strip():
            print(f"  {line}")

    if args.run:
        terminal = socket.socket(socket.AF_UNIX)
        terminal.settimeout(3)
        terminal.connect(args.root + "/in")
        terminal.sendall(json.dumps({"type": "text", "text": args.run}).encode() + b"\n")
        terminal.sendall(b'{"type":"key","key":"enter"}\n')
        terminal.close()
        print(f"sent: {args.run}")


if __name__ == "__main__":
    main()
