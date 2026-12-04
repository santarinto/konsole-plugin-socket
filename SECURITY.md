<!-- SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com> -->
<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Security Policy

## Supported versions

Security fixes are made on the latest release line (`1.0.x`) on `main`.

## Reporting a vulnerability

Please do not open a public issue for a security problem.

- Use GitHub private vulnerability reporting on
  <https://github.com/santarinto/konsole-plugin-socket/security/advisories/new>,
  or
- email <santarinto@gmail.com> with the affected version, a description, reproduction
  steps and any proof of concept.

You can expect an acknowledgement within a few days. Please give us a chance to
fix the issue before publishing details.

## Threat model

The Agent Sockets design is a local convenience feature, not a security
boundary.

- The discovery root is `${XDG_RUNTIME_DIR:-/run/user/<uid>}/konsole-agent`, the
  session directory is `0700`, and `in`, `out` and `meta.json` are `0600`.
  Everything is owned by the user running Konsole.
- There is no authentication or capability check beyond Unix file permissions.
  Any process running as the same user (including any agent the user starts)
  can connect, read the screen, type into a session and inspect `meta.json`.
  It cannot be distinguished from another process of the same user.
- The sockets do not protect against untrusted code running as the same user.
  Run untrusted programs as another user, in a sandbox or in a container.
- Frames from the terminal are untrusted hints from whatever program runs in
  the session. This includes command events derived from `OSC 777`/`OSC 133`
  and the text captured in snapshots and the lines stream. Treat them as data,
  never as a trusted process state.
- The plugin does not create tabs, sessions or processes for a client, and the
  MCP server refuses paths outside the current user's runtime root.

Reports that matter for this project include: a path escaping the runtime
root, a permission or symlink check bypass, a same-uid client crashing or
blocking Konsole, and a parser bug reachable from socket input. "Another
process of my user can read my terminal" is expected by design.
