# MCP server

`mcp/` is a stdio [MCP](https://modelcontextprotocol.io) server that lets an AI agent drive Konsole tabs with Agent sockets enabled. It is published on PyPI as [`konsole-agent-mcp`](https://pypi.org/project/konsole-agent-mcp/). It is written in Python (3.11+) and managed with `uv`; it uses the official `mcp` SDK and never links or imports Konsole, only the socket protocol described in the [socket protocol](protocol.md).

## Install

The Konsole plugin is installed separately; the Python package contains only the MCP server and the `konsole-agent-discover` CLI, and installs the console script `konsole-agent-mcp`. Python 3.11 or newer is required.

Start without a separate install with `uvx`:

```sh
uvx konsole-agent-mcp
```

Or install with `pip` and run the console script:

```sh
pip install konsole-agent-mcp
konsole-agent-mcp
```

On PEP 668 systems (Debian/Ubuntu/Fedora), use a virtual environment:

```sh
python3 -m venv ~/.venvs/konsole-agent-mcp
~/.venvs/konsole-agent-mcp/bin/pip install konsole-agent-mcp
~/.venvs/konsole-agent-mcp/bin/konsole-agent-mcp
```

Distribution notes:

- **Arch Linux:** Python 3.11+ is the default `python`; install `uv` and/or `python-pip` (`sudo pacman -S uv python python-pip`), or use a venv. `uv` is also available from https://docs.astral.sh/uv/.
- **Debian / Ubuntu:** `sudo apt install python3 python3-pip python3-venv` (Debian 12 and Ubuntu 24.04+ provide Python 3.11+); prefer a venv for pip, and install `uv` separately for `uvx`.
- **Fedora:** `sudo dnf install python3 python3-pip` (Fedora 40+ provides Python 3.11+); use a venv if pip refuses the system environment, and install `uv` separately for `uvx`.

From a checkout, the server also runs directly without installing:

```sh
uv sync --project mcp
uv run --project mcp konsole-agent-mcp
```

For a standalone local install from the checkout:

```sh
python3 -m venv .venv-mcp
.venv-mcp/bin/pip install ./mcp
.venv-mcp/bin/konsole-agent-mcp
```

Tools:

- `list_sessions(project=None, role=None, agent=None)` - walks `$XDG_RUNTIME_DIR/konsole-agent/*/meta.json` and returns the discovery directory, absolute `path`, session id, `instanceId`, `startedAt`, the human-readable `name`, explicit `labels`, nullable `animal`, title, cwd, terminal size, `windowId` and whether the `out` socket answers (`live`); stale directories are marked with a reason. `path` and `animal` are additive fields; existing fields are unchanged. Optional `project`, `role` and `agent` filters match explicit labels from `meta.json` (trimmed exact match, all given filters must agree). Filtering does not inspect screen text or history (liveness probing still discards the initial `out` snapshot frame, as before); metadata without labels never matches a filter. Duplicate live matches are returned as separate entries and nothing is chosen automatically; disabled tabs are never listed or enabled by discovery. For a read-only metadata-only listing that never connects to a socket, use the inventory contract below instead.
- `create_session(session, cwd, command="", profile="")` - creates a tab in the parent session's Konsole window through D-Bus, enables Agent sockets and waits for discovery. The optional command is submitted through the new `in` socket after it is ready; `commandSent` does not mean completion. Returns `sessionId`, `instanceId`, the discovery session/path, name and cwd. Requires `qdbus6` and a numeric `windowId` in the parent `meta.json`; a missing or malformed id is rejected before D-Bus instead of assuming `/Windows/1`. The absolute cwd must already exist. `qdbus6` inherits the server environment; when `DBUS_SESSION_BUS_ADDRESS` is unset it defaults to `unix:path=$XDG_RUNTIME_DIR/bus` (or `/run/user/<uid>/bus`).
- `read_screen(session)` - reads the current `snapshot` from `out`. `bracketedPaste` comes from that snapshot when the plugin sends it, and from `meta.json` otherwise. Protocol docs and input hints still come from `meta.json`; `list_sessions` exposes the same discovery metadata.
- `send_text(session, text, enter=false)` - types text through `in` as one frame, multi-line text included (see [Text input](protocol.md#text-input)). When the terminal application enabled bracketed paste, non-empty text (single-line included) is delivered as one bracketed paste; without it, single-line text is typed directly and multiline text is refused with `paste-unavailable`. Control characters are rejected; a trailing newline is content, and `enter=true` submits. With a plugin advertising atomic submit (`{submit:true}` in its meta hints) the Enter rides inside the same text frame as one unit; older plugins get the text frame followed by a separate `enter` key event. Advertised `ok`/`id` acknowledgements are used when available, with a snapshot-barrier fallback for older plugins.
- `send_key(session, key)` - presses one named key through `in`; `ctrl-c`, `ctrl-d` and `ctrl-z` are never sent implicitly.
- `run_command(session, command, timeout_s)` - sends a command plus Enter and enables the lines stream, then waits for a shell-integration `finished` event, a silence frame or a quiet period. The result names how completion was detected (`event`, `silence` or `timeout`), includes the new output, and always carries `status`/`exitCode` fields (`null` when the terminal supplied none; Konsole's OSC 133/777 give only an error bit, so `exitCode` is `null` on Konsole and the absence of an error is not reported as success).
- `wait_for(session, pattern|silence, timeout_s)` - waits for a regular expression on screen, or until output has been quiet for `quiet_s`.
- `tail_lines(session, n)` - returns up to 2,000 existing completed lines, including scrollback, through `in:snapshot` history. With an older plugin it briefly enables the lines stream for new lines and falls back to the visible snapshot.

`session` is the discovery directory name (for example `my-project-a1b2c3d4`), its full path, the session id from `meta.json`, the `instanceId`, or the human-readable `name`. If a bare session id or a name matches several Konsole processes the server refuses with `ambiguous-session` and lists the directories. When a remembered name now resolves to another instance (Konsole restarted, sockets re-enabled), the server answers `session-changed` instead of silently driving the new session.

Explicit labels (`KONSOLE_AGENT_PROJECT`, `KONSOLE_AGENT_ROLE` and
`KONSOLE_AGENT_AGENT` in the session environment at enable time) let a client
find the right tab without reading screens, even when two tabs run the same
agent in different projects or the tab is an SSH session with an unrelated
local cwd. Discovery by labels is available in two forms over the same code:

- MCP `list_sessions(project=..., role=..., agent=...)` returns the matching
  entries with `name`, `instanceId`, `live` and `labels`; multiple matches stay
  visible as separate entries.
- `konsole-agent-discover` is a JSON CLI for clients without MCP:

```sh
uv run --project /absolute/path/to/konsole-plugin-socket/mcp \
    konsole-agent-discover list --project ai-server --agent deepseek
uv run --project /absolute/path/to/konsole-plugin-socket/mcp \
    konsole-agent-discover resolve --project ai-server --agent deepseek
```

`resolve` requires at least one of `--project`, `--role` or `--agent`, returns
one live session object (with `name`, `session`, `instanceId`, `live`,
`labels`, `animal`, `path`) only when the match is unique, and exits non-zero with
`ambiguous-session` and a `candidates` list when several live tabs match. The
CLI is one-shot and does not remember previous choices between invocations. Use
the returned `instanceId` when an operation must target that exact
enabled-socket lifetime; a directory name, session id or human-readable `name`
is a reusable alias that can point to a replacement after sockets are re-enabled
or Konsole restarts. The MCP server accepts both forms: `instanceId` names one
lifetime, while other handles are resolved on first use and the server remembers
the resolved identity for later calls on that server instance (a replacement
then answers `session-changed`).
The module helper `AgentSockets.resolve_labels()` keeps a `session-changed`
guard for repeated calls on one client instance (a session closed, re-enabled
or replaced by a Konsole restart is refused instead of silently switching);
existing MCP session operations keep the same guard for a remembered `name` or
`instanceId`. `list_sessions` remains a pure listing and never picks one match.
Labels in `meta.json` are documented in
[Socket protocol](protocol.md#explicit-discovery-labels).

## Read-only session inventory

External consumers such as a Plasma status tray or dashboard can read a
metadata-only inventory without connecting to `in` or `out` or reading terminal
contents:

```sh
konsole-agent-discover inventory
konsole-agent-discover revalidate --path "$PATH" --identity "$IDENTITY"
```

`inventory` returns `inventoryVersion: 1`, a UTC `generatedAt`,
`availabilityBasis: "metadata-only"` and a `sessions` array. Each row has a stable shape with
`session`, validated absolute `path`, `id`, `sessionId`, `instanceId`, stable
`identity`, `startedAt`, `name`, `title`, nullable structured `animal`,
explicit nullable `project`/`role`/`agent` (unknown values are `null`, never
inferred), `model` always `null`, `labels`, existing metadata fields, and
`status` (`present`/`stale`) with a `reason`. `present` is a metadata-only
judgement (owned regular metadata within the 1 MiB limit, live `konsolePid`,
owned `in`/`out` socket nodes, no symlinks, valid `instanceId` shape, stable
identity/labels/animal); validation uses no-follow root/child directory fds
and fd-relative metadata/socket stats plus a final pathname/inode check, and it
does not connect to or probe the sockets. An absent or `null` `instanceId` is
legacy and uses the documented `legacy-pid:<konsolePid>` fallback; a malformed
present `instanceId` yields a stale row with null `instanceId`/`identity`,
never a coerced string, and every resolve/list lookup enforces the same
validation. Surrogate code points in metadata/path/error strings are sanitized
or escaped so CLI JSON stays valid UTF-8 while normal Unicode is preserved; an
inaccessible runtime root raises an error while an actually missing root still
yields an empty inventory. The contract deliberately reports no model, busy
state or context usage. `list_sessions` remains the interactive
listing and still probes `out` for `live`; its `path` and `animal` fields are
additive.

Before copying a path or reusing one from earlier, run `revalidate` with the
row's `path` and `identity`: it performs the same metadata-only checks,
compares the live identity (a reused/replaced directory yields `valid: false`
and `identityMatches: false`), and exits `0` only for a valid present session
(or `1` for stale/mismatched/error JSON). The path must be the exact absolute
path returned by `inventory`. The CLI and `AgentSockets.inventory()` /
`AgentSockets.revalidate_path()` return the same contract. Full field and
revalidation documentation is in
[Read-only session inventory contract](session-inventory.md).

The server only opens sessions of the current uid under the runtime root and validates that no path escapes it. It creates tabs only when `create_session` is explicitly called, always in the parent session's window and with Agent sockets enabled. Responses are capped (200 000 characters, 2 000 lines) and marked when truncated. A transient `busy` while the plugin processes the previous connection's disconnect is retried for up to 500 ms; an actual concurrent writer is still refused.

Client configuration for the published package with `uvx`:

```json
{
  "mcpServers": {
    "konsole": {
      "command": "uvx",
      "args": ["konsole-agent-mcp"]
    }
  }
}
```

With a `pip` install use `"command": "konsole-agent-mcp"` and no arguments (or the absolute path to the venv's console script).

From a checkout (clients start the server from their own working directory, so use an absolute path to `mcp/`):

`.mcp.json`:

```json
{
  "mcpServers": {
    "konsole": {
      "command": "uv",
      "args": ["run", "--project", "/absolute/path/to/konsole-plugin-socket/mcp", "konsole-agent-mcp"]
    }
  }
}
```

opencode (`opencode.json`):

```json
{
  "mcp": {
    "konsole": {
      "type": "local",
      "command": ["uv", "run", "--project", "/absolute/path/to/konsole-plugin-socket/mcp", "konsole-agent-mcp"],
      "enabled": true
    }
  }
}
```

ZCode (`~/.zcode/cli/config.json`, or `.zcode/config.json` for one workspace):

```json
{
  "mcp": {
    "servers": {
      "konsole": {
        "type": "stdio",
        "command": "uv",
        "args": ["run", "--project", "/absolute/path/to/konsole-plugin-socket/mcp", "konsole-agent-mcp"]
      }
    }
  }
}
```

`uv` must be on `PATH` for `uvx`/checkout installs; `create_session` also needs `qdbus6` on `PATH`. When `XDG_RUNTIME_DIR` is unset, the server and the plugin both use `/run/user/<uid>`.
