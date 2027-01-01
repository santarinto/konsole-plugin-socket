<!-- SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com> -->
<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Agent quickstart

Prefer the MCP server when it is available. It already implements session
discovery, NDJSON framing, bounded reads, input errors, command completion and
scrollback tails. Install it separately from the Konsole plugin with `uvx` or
`pip` (Python 3.11+):

```sh
uvx konsole-agent-mcp
# or
pip install konsole-agent-mcp && konsole-agent-mcp
```

From a checkout:

```sh
uv run --project /absolute/path/to/konsole-plugin-socket/mcp konsole-agent-mcp
```

See [Install](https://github.com/santarinto/konsole-plugin-socket/blob/main/docs/mcp.md#install)
for Arch, Debian/Ubuntu and Fedora notes.

Use `list_sessions`, then `read_screen`, `send_text`, `send_key`, `run_command`,
`wait_for` or `tail_lines`. `create_session` creates a tab with Agent sockets in
an existing session's window, with an absolute cwd and an optional command. The
tools accept a discovery directory, session id, `instanceId` or human-readable
session name. `list_sessions` and `read_screen` expose the protocol docs,
input hints and current `bracketedPaste` state from `meta.json`; MCP uses
`ok`/`id` acknowledgements when the plugin advertises them. See the
[MCP server documentation](https://github.com/santarinto/konsole-plugin-socket/blob/main/docs/mcp.md)
for client configuration.

## Find a session

Enable **Agent sockets** for the active pane from **Plugins → Agent sockets**
(also available in the hamburger menu; the checkmark follows the active pane)
or from the session context menu. The Plugins action can be given a shortcut
in **Settings → Configure Keyboard Shortcuts**; none is assigned by default.
When a TUI has xterm mouse tracking enabled and captures right clicks, open
the Konsole context menu with **Shift+right-click** or the **Context Menu /
Menu** key, or use **Shift+F10** for the hamburger menu and **Plugins → Agent
sockets**. Its discovery directory is
`${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/konsole-agent/<session-base>-<hash>`,
for example `my-project-a1b2c3d4`: the slug of the working-directory name (or
`KONSOLE_AGENT_SESSION_NAME`), else the slug of the title, else `session` (leading dots
stripped, capped at 32 characters and shortened further when needed so the full
`/out` socket path fits), plus an 8-hex-character per-lifetime hash.
Inside it, `in`, `out` and `meta.json` keep their fixed names. Set it once:

```sh
ROOT="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/konsole-agent/my-project-a1b2c3d4"  # replace with the real directory
test -f "$ROOT/meta.json" && python3 -m json.tool "$ROOT/meta.json"
```

`meta.json` describes the protocol and contains local and GitHub documentation
paths under `docs`. The `in` and `out` files are Unix stream sockets carrying
**NDJSON**: one complete JSON object per line, not raw terminal bytes. `in`
accepts `text`, `key`, `snapshot` and `lines`; `out` first sends `snapshot`, then
updates and other enabled events.

To tell tabs apart without reading screens, set explicit labels in the session
environment before enabling Agent sockets (for example in the Konsole profile
or the environment Konsole was started with): `KONSOLE_AGENT_PROJECT`,
`KONSOLE_AGENT_ROLE`, `KONSOLE_AGENT_AGENT`. They appear as an optional
`labels` object in `meta.json` for that socket lifetime only. MCP
`list_sessions(project="ai-server", agent="deepseek")` filters by them; the JSON
CLI `konsole-agent-discover list|resolve --project ... --role ... --agent ...`
uses the same code: `list` returns duplicate matches as separate entries, while
`resolve` refuses ambiguous matches. Replacement detection
(`session-changed`) applies to repeated calls on one `AgentSockets` client
instance; the CLI is one-shot, so use the returned `instanceId` when addressing
that exact socket lifetime. See
[Explicit discovery labels](https://github.com/santarinto/konsole-plugin-socket/blob/main/docs/protocol.md#explicit-discovery-labels).

To list all enabled sessions without connecting to sockets or reading terminal
contents (for example from a tray applet), use the read-only inventory:

```sh
konsole-agent-discover inventory
konsole-agent-discover revalidate --path "$PATH" --identity "$IDENTITY"
```

It returns an `inventoryVersion: 1` envelope with each session's validated
absolute `path`, stable `identity`, nullable `animal`, explicit nullable
`project`/`role`/`agent` labels (`null` when unknown) and `present`/`stale`
status with a reason; `model` is always `null` and no busy/context state is
invented. Revalidate a path and identity immediately before copying or
reusing it. See [Read-only session inventory contract](session-inventory.md).
The plugin also writes the additive nullable `animal` field in `meta.json`;
read it from metadata instead of parsing the title.

## socat

Read the initial visible snapshot (one NDJSON frame):

```sh
timeout 2 socat -u UNIX-CONNECT:"$ROOT/out" - | head -n 1 | python3 -m json.tool
```

Request a snapshot with up to 200 completed lines before the current incomplete
line. The optional `history` response contains absolute line indices and does
not change the visible `lines` array:

```sh
printf '%s\n' '{"type":"snapshot","id":"snap-1","history":200}' \
    | socat - UNIX-CONNECT:"$ROOT/in"
```

Send text and Enter as separate frames. An `id` opts into an `ok` response;
without it, successful `text` and `key` frames remain silent. Send the text
first and read the reply before Enter:

```sh
printf '%s\n' '{"type":"text","text":"echo hello","id":"text-1"}' \
    | socat - UNIX-CONNECT:"$ROOT/in"
```

Send `{"type":"key","key":"enter","id":"key-1"}` only when that reply is
`{"type":"ok","id":"text-1"}`. If the reply is an error, including
`paste-unavailable`, stop: Enter would submit text already in the terminal.

When the plugin advertises `{submit:true}` in its `meta.json` hints, prefer
one atomic frame for a TUI prompt:
`{"type":"text","text":"...","submit":true,"id":"text-1"}` inserts the text
and presses Enter as one unit (after the paste terminator when bracketed
paste applies); an error reply means nothing was typed or submitted. Older
plugins ignore `submit` and never press Enter for it, so check the hint first
and fall back to the two-frame flow otherwise. Text is one `text` frame. When `in:snapshot` reports
`"bracketedPaste":true`, the plugin delivers it as one bracketed paste
(single-line included); otherwise single-line text is typed directly and
multiline text returns `paste-unavailable` with nothing typed.

## Python

```python
import json
import os
import socket

root = os.path.join(
    os.environ.get("XDG_RUNTIME_DIR", f"/run/user/{os.getuid()}"),
    "konsole-agent",
    "my-project-a1b2c3d4",  # replace with the discovery directory name
)


def connect(channel):
    connection = socket.socket(socket.AF_UNIX)
    connection.settimeout(3)
    connection.connect(os.path.join(root, channel))
    return connection


buffers = {}


def read_frame(connection):
    data = buffers.setdefault(connection, bytearray())
    while b"\n" not in data:
        chunk = connection.recv(65536)
        if not chunk:
            raise RuntimeError("socket closed before an NDJSON frame")
        data.extend(chunk)
    frame, _, remainder = bytes(data).partition(b"\n")
    buffers[connection] = bytearray(remainder)
    return json.loads(frame)


def send_frame(connection, frame):
    connection.sendall(json.dumps(frame).encode() + b"\n")


out = connect("out")
snapshot = read_frame(out)
print("visible:", snapshot["lines"])

in_socket = connect("in")
send_frame(in_socket, {"type": "text", "text": "echo hello", "id": "text-1"})
text_reply = read_frame(in_socket)
if text_reply.get("type") != "ok" or text_reply.get("id") != "text-1":
    raise SystemExit(f"text was not delivered, Enter was not sent: {text_reply}")
print(text_reply)
send_frame(in_socket, {"type": "key", "key": "enter", "id": "key-1"})
print(read_frame(in_socket))  # ok for key-1
print("next output:", read_frame(out))

in_socket.close()
out.close()
```

For a tail that is already above the visible screen, request
`{"type":"snapshot","history":200}` on `in`, or call MCP `tail_lines`. The
`lines` stream is for **new** completed lines after it is enabled; it does not
replay old scrollback.

## Errors and verification

Errors arrive on `in` as `{"type":"error","code":"..."}`:

- `bad-request`: malformed NDJSON/JSON, invalid fields or rejected control
  characters;
- `unknown-key`: unsupported key name;
- `paste-unavailable`: multiline text while the terminal application has not
  enabled bracketed paste;
- `not-ready`: a `text` or `key` frame arrived while the session has no
  terminal emulation, so nothing was typed;
- `busy`: another client already owns the single `in` writer.

`bye` means sockets were disabled. An `ok` confirms that the plugin accepted the
input frame, not that the shell command finished.

Verify the result by correlating `ok`/`error` replies and watching the screen or
command events, not by looking for the literal inserted text. TUI applications
such as opencode may collapse a paste to `[Pasted ~N lines]`, so the
original text never appears verbatim. Use `run_command`/`wait_for` through MCP
when you need command completion rather than only input acceptance.
