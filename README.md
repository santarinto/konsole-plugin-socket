# Konsole Agent Sockets

<p align="center"><img src="docs/logo.png" width="128" alt="Konsole Agent Sockets logo"></p>

<p align="center"><a href="https://github.com/santarinto/konsole-plugin-socket/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/santarinto/konsole-plugin-socket/ci.yml?branch=main&label=CI" alt="CI"></a> <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--2.0--or--later-blue" alt="License: GPL-2.0-or-later"></a> <a href="https://github.com/santarinto/konsole-plugin-socket/releases"><img src="https://img.shields.io/github/v/release/santarinto/konsole-plugin-socket" alt="Latest release"></a> <a href="https://www.opendesktop.org/p/2383462/"><img src="https://img.shields.io/badge/KDE%20Store-opendesktop-1d99f3" alt="KDE Store"></a> <img src="https://img.shields.io/badge/Qt%206-KF6-green" alt="Qt 6 / KF6"> <img src="https://img.shields.io/badge/Linux-KDE%20Plasma-1d99f3" alt="Linux / KDE Plasma"> <a href="mcp/README.md"><img src="https://img.shields.io/badge/MCP-server-purple" alt="MCP server"></a></p>
<!-- CodeRabbit badge: add it here when the app is enabled for the repository. -->

**Version 1.1.0.** This is the English version; the Russian one is [readme_ru.md](readme_ru.md). Get it on the [KDE Store](https://www.opendesktop.org/p/2383462/).

## What it is

Konsole Agent Sockets is an external plugin that lets a program read one Konsole session and type into it. Each enabled session gets a discovery directory with two Unix sockets and `meta.json`. An agent uses those sockets instead of scraping the window.

The plugin is written in C++20 and Qt 6. It subclasses the stock `IKonsolePlugin` and adds the menu through `SessionController::setContextMenuAdditionalActions`. It works with the installed Konsole. The build does not modify the Konsole source tree.

**Agent sockets** in the session context menu creates the directory, the `in` and `out` sockets and `meta.json`. **Copy socket path** copies that directory and is shown only while sockets are enabled. `in` accepts `text`, `key`, `snapshot` and the control frame `lines`. Every new `out` reader receives a `snapshot`. Disabling the sockets sends `bye`.

Prefer the MCP server. With only a session directory, start from [the agent quickstart](docs/agent-quickstart.md).

## How the pieces connect

```mermaid
flowchart LR
  agent[Agent]
  mcp[MCP server]
  sockets[Unix sockets in and out]
  session[Konsole session]
  agent <-->|stdio| mcp
  mcp <-->|NDJSON| sockets
  sockets <-->|screen and input| session
```

The agent speaks MCP over stdio. The server speaks NDJSON to the session. A direct `socat` or Python client uses the same sockets and skips the MCP server.

```mermaid
sequenceDiagram
  participant Agent
  participant MCP as MCP server
  participant InSock as in
  participant OutSock as out
  Agent->>MCP: list_sessions
  MCP-->>Agent: discovery directories
  Agent->>MCP: read_screen
  MCP->>OutSock: read one frame
  OutSock-->>MCP: snapshot or update
  MCP-->>Agent: screen
  Agent->>MCP: send_text or send_key
  alt plugin advertises ok
    MCP->>InSock: NDJSON text or key
    InSock-->>MCP: ok or error
  else no advertised ok
    MCP->>InSock: text or key without id
    InSock-->>MCP: snapshot, error, or silence
  end
  MCP-->>Agent: tool result
```

`read_screen` reads one `snapshot` or `update` from `out` and does not write `in`. On a plugin that advertises `ok`, `send_text` and `send_key` write `in` and wait for `ok` or an error from that socket. On a plugin that does not advertise `ok`, `send_text` confirms only the text with an `in:snapshot` barrier, then sends Enter, if requested, without confirming it, under the same 150 ms check. An empty `send_text` skips that barrier (`if text:`), so nothing is confirmed: only the 150 ms check, which covers Enter when it was requested. `send_key` sends the key and returns after 150 ms of silence without confirming delivery; an immediate error is still reported. Later screen updates are a separate `out` stream, not the tool reply.

## Quick start

Build the plugin for the Konsole that is installed, then start Konsole with that build on `QT_PLUGIN_PATH`. For Konsole 26.08.3:

```sh
git clone --depth 1 --branch v26.08.3 \
    https://invent.kde.org/utilities/konsole.git \
    "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake -S . -B build -G Ninja \
    -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
QT_PLUGIN_PATH="$PWD/build" konsole
```

Before building, confirm the cache `HEAD` is `5665f691b34991adf3edb1ef503b8cf36bac834e`. Another installed Konsole needs its own cache; see [Source cache](#source-cache). The Konsole tree must stay unmodified; that check is in [Build](#build). This path does not install the plugin and does not need root. User-prefix and system install are under [Installation](#installation).

In the new Konsole, open the session context menu and enable **Agent sockets**.

Connect an MCP client. `uv` must be on `PATH`. The path to `mcp/` has to be absolute, because the client starts the server from its own directory:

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

Call `list_sessions`, then `read_screen`, `send_text` or `send_key` on the session you enabled. `create_session` opens a tab in that window with sockets already on. The other tools and the opencode and ZCode configs are under [MCP server](#mcp-server).

The directory is `${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/konsole-agent/<konsolePid>-<sessionId>`. Any process of the same user can read the screen and type. These sockets are not a sandbox. See [Security](#security).

## Versions and plugin id

There are two versions. The product version (`1.1.0`, the `AGENT_SOCKETS_PRODUCT_VERSION` CMake variable and the release tag) describes this project. The `Version` field in the plugin metadata is the Konsole version (`@KONSOLE_PLUGIN_VERSION@`): Konsole's plugin loader compares the first five characters with its own release and silently ignores a mismatch. A plugin built for another Konsole release has to be rebuilt, and the product version is never written into that field.

The plugin id comes from the metadata file name: `konsole_agentsockets`. Earlier builds used `org.santarinto.konsole.agentsockets`. Configuration that names the old id has to be updated.

The sections below are the reference: how to build and install, what the sockets send, and how the checks are run.

## Source cache

You need CMake, extra-cmake-modules, Qt 6, KF6 CoreAddons, I18n and XmlGui, a Konsole source tree of the same version as the installed Konsole, and its versioned libraries.

For Konsole 26.08.3 the source cache is created with:

```sh
git clone --depth 1 --branch v26.08.3 \
    https://invent.kde.org/utilities/konsole.git \
    "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
git -C "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3" rev-parse HEAD
```

The pinned commit for v26.08.3 is `5665f691b34991adf3edb1ef503b8cf36bac834e` (the annotated tag object `32c8d5201a18` points at this commit). Check `HEAD` against this SHA before building; for another installed version use the matching tag and a separate cache directory.

## Build

```sh
cmake -S . -B build -G Ninja \
    -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
git -C "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3" status --short
```

The last command must print nothing. If the libraries are not in a standard directory, set `KONSOLE_LIBRARY_DIR`.

The plugin version defaults to `RELEASE_SERVICE_VERSION` from the Konsole tree. To test a loader refusal you can override only the metadata through `KONSOLE_PLUGIN_VERSION`.

## Running without installation

The build result is `build/konsoleplugins/konsole_agentsocketsplugin.so`. Konsole looks for plugins in the `konsoleplugins` directory along the Qt paths, including `QT_PLUGIN_PATH`:

```sh
QT_PLUGIN_PATH="$PWD/build" konsole
```

No installation into `/usr`, no `sudo` and no patched Konsole build are needed. Runtime directories are created under `${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/konsole-agent/<konsolePid>-<sessionId>`.

Each enabled session has its own discovery directory, named after the Konsole process and the session id (for example `4242-1`). The pid makes the path unique across Konsole processes, so a path remembered by a client never silently points at a session of a restarted Konsole. `meta.json` additionally carries `sessionId`, `instanceId` (a UUID of this enabled-socket lifetime), `startedAt` and `windowId` (the Konsole `/Windows/N` D-Bus object). The legacy `id` field keeps the Konsole session id for older clients; new clients should use `instanceId` when they need an unambiguous identity. At plugin start, discovery directories whose `konsolePid` is no longer running are removed.

On Unix, Qt's `QLocalServer::UserAccessOption` briefly creates a hidden `.XXXXXX/s` temporary socket and renames it into place. This plugin instead uses `NoOptions` inside the session directory (`0700`) and explicitly sets each final socket to `0600`, so those temporary discovery entries are not created. MCP discovery also ignores hidden entries.

**Compatibility.** The socket frames and `meta.json` version are unchanged; the new fields are additive and older clients ignore them. The directory name is no longer the bare session id, so a client that hard-coded `<id>` must discover directories (for example `$XDG_RUNTIME_DIR/konsole-agent/*/meta.json`) or use `list_sessions`. Legacy directories named with the bare session id are still discovered and read.

`meta.json` is self-describing: `framing` is `ndjson`, `docs` contains absolute local paths to this README and the quickstart plus their GitHub URLs, and `in.frames` lists `text`, `key`, `snapshot` and `lines`. `in.hints` summarizes separate Enter frames, one-frame bracketed paste, opt-in acknowledgements and error frames. `bracketedPaste` is refreshed with the other dynamic metadata. The metadata `version` remains `1` because these fields and the protocol additions below are backward-compatible.

### Session names

Every enabled session also gets a human-readable `name` in `meta.json`, so an agent can tell tabs apart without decoding `<konsolePid>-<sessionId>`:

- the base is the last component of the working directory (`my-project`), else the slug of the terminal title, else `session`;
- if another live session already uses that name, a numeric suffix is added (`my-project-2`, `my-project-3`);
- the environment variable `KONSOLE_AGENT_SESSION_NAME` (slugified) overrides the base. It is read from the session environment, that is a Konsole profile or the environment Konsole itself was started with; an export inside the tab's shell is not visible to the plugin. The value applies to every tab that inherits it, and the numeric suffix still keeps the names unique;
- the "Rename Agent session…" context menu item changes the name of a running session. The new name is written to `meta.json` immediately; if the write fails the old name is kept and the error is shown.

A name that would shadow an identity is never used: a `<pid>-<id>` directory name, a bare number or a UUID is replaced by `session` for an automatic name, and a manual rename is refused with an explanation. Otherwise a client that resolves the directory name first could address the wrong tab.

A name is assigned when the sockets are enabled and stays stable: renaming the tab or changing the directory does not rename it, and a restart assigns a fresh name from the current directory. The name is best effort across Konsole processes that start at the same instant; the MCP server refuses an ambiguous name instead of guessing. `list_sessions` returns it, and every MCP tool accepts it as `session` next to the directory name, the path, the session id and the `instanceId`.

## Installation

User-prefix installation (recommended, no root):

```sh
cmake -S . -B build -G Ninja \
    -DCMAKE_INSTALL_PREFIX="$HOME/.local" \
    -DKDE_INSTALL_USE_QT_SYS_PATHS=OFF \
    -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
cmake --install build
```

The install step prints the exact destinations. With the options above the plugin and its metadata go to `$HOME/.local/lib/plugins/konsoleplugins/` (check the printed path - it depends on the Qt/ECM layout). Konsole only finds them when that plugin directory is on `QT_PLUGIN_PATH`:

- for one shell: `QT_PLUGIN_PATH="$HOME/.local/lib/plugins" konsole`;
- for every new session through the systemd user environment:
  `systemctl --user set-environment QT_PLUGIN_PATH="$HOME/.local/lib/plugins"`,
  or a file `~/.config/environment.d/10-konsole-agents.conf` containing
  `QT_PLUGIN_PATH=$HOME/.local/lib/plugins`, then log in again;
- per launcher/desktop file: `Exec=env QT_PLUGIN_PATH="..." konsole`.

System-wide installation uses the Konsole plugin directory and needs root:

```sh
cmake -S . -B build -G Ninja -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
sudo cmake --install build
```

### Arch Linux

The Arch package is pinned to one Konsole version. Install from the AUR with
`yay -S konsole-plugin-socket` or `paru -S konsole-plugin-socket`, or install
the `pkg.tar.zst` attached to a GitHub release with `pacman -U`. The dependency
is `konsole=<exact version>`. Details are in [docs/arch.md](docs/arch.md).

## Client examples

`examples/` contains a minimal Python client and a socat helper. Both talk to the discovery directory of an enabled session (for example `$XDG_RUNTIME_DIR/konsole-agent/1234-1`).

```sh
python3 examples/python_client.py "$XDG_RUNTIME_DIR/konsole-agent/1234-1" --run "echo hello"
ROOT="$XDG_RUNTIME_DIR/konsole-agent/1234-1" examples/socat.sh "echo hello"
```

The Python client reads the initial `snapshot` from `out` and can send a shell command to `in` as `text` + `key:enter`. The socat helper does the same with `socat`. Both are exercised by `qa/examples-xvfb.sh`.

## MCP server

`mcp/` is a stdio [MCP](https://modelcontextprotocol.io) server that lets an AI agent drive Konsole tabs with Agent sockets enabled. It is written in Python (3.11+) and managed with `uv`; it uses the official `mcp` SDK and never links or imports Konsole, only the socket protocol described in this README.

```sh
uv sync --project mcp
uv run --project mcp konsole-agent-mcp
```

Tools:

- `list_sessions` - walks `$XDG_RUNTIME_DIR/konsole-agent/*/meta.json` and returns the discovery directory, session id, `instanceId`, `startedAt`, the human-readable `name`, title, cwd, terminal size, `windowId` and whether the `out` socket answers; stale directories are marked with a reason.
- `create_session(session, cwd, command="", profile="")` - creates a tab in the parent session's Konsole window through D-Bus, enables Agent sockets and waits for discovery. The optional command is submitted through the new `in` socket after it is ready; `commandSent` does not mean completion. Returns `sessionId`, `instanceId`, the discovery session/path, name and cwd. Requires `qdbus6` and a numeric `windowId` in the parent `meta.json`; a missing or malformed id is rejected before D-Bus instead of assuming `/Windows/1`. The absolute cwd must already exist.
- `read_screen(session)` - reads the current `snapshot` from `out`. `bracketedPaste` comes from that snapshot when the plugin sends it, and from `meta.json` otherwise. Protocol docs and input hints still come from `meta.json`; `list_sessions` exposes the same discovery metadata.
- `send_text(session, text, enter=false)` - types text through `in` as one frame, multi-line text included (see "Text input" below). Control characters are rejected; a trailing newline is content, and `enter=true` submits with a separate key event. Advertised `ok`/`id` acknowledgements are used when available, with a snapshot-barrier fallback for older plugins.
- `send_key(session, key)` - presses one named key through `in`; `ctrl-c`, `ctrl-d` and `ctrl-z` are never sent implicitly.
- `run_command(session, command, timeout_s)` - sends a command plus Enter and enables the lines stream, then waits for a shell-integration `finished` event, a silence frame or a quiet period. The result names how completion was detected (`event`, `silence` or `timeout`) and includes the new output.
- `wait_for(session, pattern|silence, timeout_s)` - waits for a regular expression on screen, or until output has been quiet for `quiet_s`.
- `tail_lines(session, n)` - returns up to 2,000 existing completed lines, including scrollback, through `in:snapshot` history. With an older plugin it briefly enables the lines stream for new lines and falls back to the visible snapshot.

`session` is the discovery directory name (for example `4242-1`), its full path, the session id from `meta.json`, the `instanceId`, or the human-readable `name`. If a bare session id or a name matches several Konsole processes the server refuses with `ambiguous-session` and lists the directories. When a remembered name now resolves to another instance (Konsole restarted, sockets re-enabled), the server answers `session-changed` instead of silently driving the new session.

The server only opens sessions of the current uid under the runtime root and validates that no path escapes it. It creates tabs only when `create_session` is explicitly called, always in the parent session's window and with Agent sockets enabled. Responses are capped (200 000 characters, 2 000 lines) and marked when truncated. A transient `busy` while the plugin processes the previous connection's disconnect is retried for up to 500 ms; an actual concurrent writer is still refused.

Client configuration (use an absolute path to `mcp/`; clients start the server from their own working directory):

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

`uv` must be on `PATH`; `create_session` also needs `qdbus6` on `PATH`. When `XDG_RUNTIME_DIR` is unset, the server and the plugin both use `/run/user/<uid>`.

## Security

The sockets rely on filesystem permissions, not authentication. The runtime root and each session directory are `0700`, `in`, `out` and `meta.json` are `0600`, all owned by the user running Konsole. Any process of the same user (including any agent the user starts) can connect, read the screen and type into the session; there is no capability to distinguish them, and no privilege boundary is intended. Do not rely on these sockets to contain untrusted code: run untrusted programs as another user or in a sandbox. Frames from the terminal (`OSC 777`/`OSC 133` command events in particular) are untrusted hints produced by whatever program runs in the session.

## Screenshots

<p align="center"><img src="docs/screenshots/agent-sockets-menu.png" alt="Session context menu with the Agent sockets path and Copy socket path"></p>

With sockets enabled, the session context menu shows the discovery directory under "Agent sockets" and the "Copy socket path" item.

<p align="center"><img src="docs/screenshots/context-menu-default.png" alt="Session context menu without the Agent sockets items"></p>

Without sockets the same menu has no "Agent sockets" item. The sources are in `docs/screenshots/`; `docs/logo-256.png` is a 256 px variant of the logo for places that need a small icon.

## Snapshot

Every new `out` reader immediately receives a `snapshot` frame; when the screen changes, full `update` frames follow with the same screen fields and `buffer` (`primary` or `alternate`). While the screen does not change, no further frames are sent. `seq` grows with every sent `update`, and `epoch` changes when the source changes and on primary/alternate switches. `snapshot` frames of the `out` channel and of `in:snapshot` also carry `seq` and `epoch` of the current bridge state. A `{"type":"snapshot","id":"..."}` request on `in` copies the optional request `id` into the reply. The initial `out` snapshot includes the live `bracketedPaste` boolean, and `in:snapshot` returns the same value: whether text can currently be delivered as one bracketed paste. The `in:snapshot` reply also carries `buffer` (`primary` or `alternate`). `buffer` is not part of the initial `out` snapshot; it is sent on `update` frames and on `in:snapshot`.

Updates are coalesced to at most 20 per second without starvation under continuous output; an unchanged state is not sent again. Each reader may have one active and one pending frame: a pending frame that has not started writing is replaced by a newer one, while a partially written frame is completed in full. A slow reader does not block the UI, input or other readers.

The snapshot shows the visible area of the current primary or alternate buffer. The source is the last focused view of the session, tracked through `TerminalDisplay::compositeFocusChanged`; it is kept when focus moves to another window or application. If no view has been focused yet, the first existing view of the session is used.

The `columns` and `rows` fields are the size of the visible area, and `lines` holds exactly `rows` lines, including empty ones. Trailing spaces are preserved and colors are not sent; a line's length may differ from `columns`. `cursor` holds zero-based `{row,column}` coordinates in terminal cells, not in characters of the line, or `null` when the cursor is outside the visible area.

To read output above the visible screen, send `{"type":"snapshot","history":N}` on `in`, where `N` is 1–2000. The reply keeps the visible `lines` unchanged and adds `history`: `{"dropped":D,"next":H,"lines":[{"index":N,"text":"...","wrapped":bool}]}`. It contains up to `N` completed lines immediately before absolute head `H`, including scrollback; the current incomplete line is excluded. Indices and `dropped` have the same meaning as in the lines stream. The optional `lines` stream itself still starts at the current head and never replays old history. MCP `tail_lines` uses this field when available and retains its old fallback for older plugins.

## Text input

The `in` frame `{"type":"text","text":"..."}` accepts newlines (LF, CR and CRLF; CR and CRLF are normalized to LF) as well as printable text. Every other control character and the bidi overrides are still rejected with `bad-request`; send them as `key` events.

Non-empty text is delivered as one bracketed paste whenever the application in the terminal enabled bracketed paste (DECSET 2004, `Emulation::programBracketedPasteMode()`): `ESC[200~`, the text, `ESC[201~`. This includes single-line text, so a separate `key` Enter frame afterwards is never mistaken for part of the paste by a TUI with paste-burst detection. Otherwise a multi-line text is refused with the wire error `paste-unavailable` and nothing is typed: splitting it into lines would press Enter between them and submit a half-written prompt, and typing it raw would run each line as a command. Single-line text without bracketed paste is sent directly. A `ESC[201~` sequence inside the text is stripped (repeatedly, until none is left) so a client cannot close the paste early.

The plugin never adds an Enter: the text is inserted as-is, and `{"type":"key","key":"enter"}` submits it.

Successful `text` and `key` frames stay silent by default for compatibility. Add a client-chosen `id` to either frame to opt into `{"type":"ok","id":...}` after the plugin accepts it. The acknowledgement covers input delivery to the terminal emulation, not shell command completion. A `text` or `key` frame with no emulation bound returns `not-ready` instead of `ok`. Errors are `{"type":"error","code":"..."}` on `in`: `bad-request`, `unknown-key`, `paste-unavailable`, `not-ready`, or `busy` for a second writer. Clients should correlate `ok`/`error` and then watch the screen or command events; a TUI may display a paste as `[Pasted ~N lines]` instead of its literal text.

## Command events

The `out` channel additionally publishes `{"type":"command","source":...,"event":...,"commandId":...,"status":...,"exitCode":...}` frames from shell integration. `source` is `osc777`, `osc133` or `silence`; `event` is `started`, `finished` or `silence`; `commandId` is an internal quint64, one per command. `status` is `error` or `unknown` (and `success` if integration ever supplies an explicit zero code); `exitCode` is always `null` while Konsole gives the plugin only the line's error bit rather than the exact code. The absence of an error is not turned into `success`: OSC 777 and stock OSC 133 usually yield `unknown`.

After output goes quiet, a `silence` frame arrives with the current `commandId` (or 0); it does not finish the command. Command frames go through a separate reliable FIFO per client and are not lost to update coalescing (if that queue overflows, the oldest events are dropped). The plugin does not enable the user's monitor prompt/silence settings and creates no desktop notifications. A new `out` reader receives only `snapshot` and no invented current command state, so it may see `finished` without having seen `started`. OSC 777/133 come from the program running in the terminal and are untrusted hints, not an exact process state.

## Lines stream

The optional stream of completed lines is enabled with an `in` frame: `{"type":"lines","enabled":true}` (or `false`). The reply on `in` is `{"type":"lines","enabled":...,"head":N,"epoch":E}`. The stream is disabled by default, and `out` behavior is unchanged until it is enabled.

With the stream enabled, `out` additionally publishes `{"type":"lines","epoch":E,"lines":[{"index":N,"text":"...","wrapped":bool}]}` frames. `index` is absolute relative to the start of the session: `index = dropped + line offset`, where `dropped` accumulates from `Emulation::updateDroppedLines`, so the indices of surviving lines do not change when history is dropped. Text is read through `Screen::text(..., PlainText)` in logical order (visual bidi reordering happens only at paint time) with trailing spaces preserved, and `wrapped` comes from `LineProperty`. The head position is `dropped + getHistLines() + getCursorY()`: the current incomplete line is not published.

Lost or reordered lines never happen silently: instead of a skip, a `{"type":"gap","epoch":E,"reason":"...","next":N}` frame arrives, immediately followed by a full `update` with a fresh `seq`. Reasons: `resize`, `screen-change`, `source-change`, `non-append`, `history-drop`, `reset`, `slow-client`. The `lines` flag is session-scoped (it enables the stream for all current and future readers of the session), and the `epoch` in `lines`/`gap` belongs to the line stream and is not the same as the `epoch` of snapshot/update. A new reader gets the current `snapshot` and starts at the current head, without old history. The alternate screen only produces full `update` frames; returning to primary is accompanied by a `gap`. Each reader has its own `next`/`epoch` and a bounded queue; a slow client gets a `gap` and a resync, and the GUI thread is not blocked.

## Unit tests

The protocol components and tests do not use Konsole, ECM or KF. They only need Qt 6 Core/Test:

```sh
cmake -S . -B build-tests -G Ninja -DBUILD_PLUGIN=OFF -DBUILD_TESTING=ON
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

## QA

`qa/stock-konsole-xvfb.sh` starts stock Konsole on a separate Xvfb and checks a new tab, split-session isolation, detach, `in:text/key/snapshot`, the initial `out:snapshot` (two readers, trailing spaces, Unicode, combining characters, scrollback, alternate-screen vim and the last focused view), `bye` and runtime directory cleanup. `qa/repro-drag-close.sh` checks closing a split through the GUI button, cross-window tab drag with split view, and sequential session closing. `qa/readiness-xvfb.sh` checks that the runtime directory and the `err` socket are absent before and after enable, `xdotool` input, an update on scroll with a second session staying isolated, wire errors `bad-request`/`unknown-key`, a `busy` second writer, opt-in acknowledgements, paste state and scrollback history, concurrent reads of a whole `meta.json` during title/cwd/resize, stale-PID sweeping after `kill -9`, and a loader refusal on a plugin version mismatch. `qa/command-xvfb.sh` checks command frames: the OSC 777 lifecycle, the OSC 133 fallback without an invented exit code, `silence` instead of `finished`, no invented state for a new reader, and unchanged monitor settings. `qa/copy-path-xvfb.sh` checks the "Copy socket path" menu item: it is available while sockets are enabled, pasting with `ctrl+shift+v` yields the exact path without extra whitespace, the item disappears after disabling, and `in`/`out` keep working. `qa/lines-xvfb.sh` checks the lines stream: ordered lines without duplicates, a new reader without old history, `gap`+`update` on resize/clear/alternate screen, and slow-client resync without blocking the GUI. `qa/examples-xvfb.sh` runs the clients from `examples/` against a live session. `qa/mcp-xvfb.sh` runs the MCP server from `mcp/` against a live session: discovery, tab creation with enabled sockets, screen snapshot, `run_command`, `wait_for`, `tail_lines`, explicit `ctrl-c`, an unknown key, MCP stdio, and the absence of a KPlugin id warning.

You need Xvfb, xdotool, xwininfo, socat, qdbus6, dbus-run-session, python3, vim, ImageMagick and tesseract with the `rus` and `eng` languages. The "Agent sockets" item is selected by text in the context menu: the harness screenshots the menu, scales it up and finds the item with OCR, so the menu composition does not affect the choice. `QA_BUILD_DIR` is mandatory in plugin mode; the harness prints the path, mtime and SHA-256 of the loaded plugin and rejects a `.so` built before the latest commit under `src/`.

```sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/stock-konsole-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/repro-drag-close.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/readiness-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/command-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/copy-path-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/lines-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/examples-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/mcp-xvfb.sh
```

`QA_RUNS` defaults to 3. Every run gets its own Xvfb display, `dbus-run-session` and temporary `HOME`/`XDG_*_HOME`; the security-sensitive D-Bus API is enabled only in a temporary `konsolerc`. Finding the test service on the user bus makes a run fail.

The final summary reports the number of successful runs and the paths to logs and failure screenshots. Failure files are always kept; `QA_KEEP_TMP=1` also keeps the files of successful runs. The report directory is chosen automatically under `/tmp` or set through `QA_ARTIFACT_DIR`. For a control run without the plugin use `QA_MODE=stock qa/repro-drag-close.sh`.

A window created by detaching a tab opens with a hidden menu bar: `--show-menubar` applies only to the initial window. In such a window KHamburgerMenu adds the stock "Menu" item to the context menu after the plugin actions, so the position of the "Agent sockets" item depends on the window state. The item itself is visible and works in both windows; QA finds it by text, not by position.

## Known limitations

The choice between several views of one `Session` is not covered automatically: the stock Konsole split creates a new `Session`.

Actions set on a `ViewManager` before the plugin loads are lost on the first menu refresh: the stock API provides no getter for the existing list, and the change signal does not repeat the previous value. Stock Konsole has no source of such a list; the limitation applies to external plugins and KPart hosts that installed actions before AgentSockets.

The "Copy socket path" item copies the session directory (the same path shown next to the toggle), not the individual `in`/`out` files.

Earlier, on Konsole 26.08.2 with Qt 6.12, a SIGSEGV was observed in the `QLayout::activate` → `QToolBarAreaLayoutInfo` chain if, after a cross-window drag, the context menu of the moved session was opened and the sessions were then closed. The original split-view transfer scenario crashed 5 out of 5 runs without the plugin. This is an upstream Konsole/Qt limitation, not the plugin's; on Konsole 26.08.3 `qa/repro-drag-close.sh` passes.

## Rebuilding after a Konsole update

A Konsole update requires a rebuild. The plugin compiles against Konsole's private headers and links the versioned `libkonsoleprivate.so.<version>`/`libkonsoleapp.so.<version>`; ABI, symbols and the loader's version check all follow the installed Konsole. An old plugin is either refused by the loader (the version check described above) or, worse, loads against an incompatible library and crashes. There is no stable external ABI to rely on.

After updating Konsole, create a source cache for the new tag and record its SHA in the README:

```sh
KONSOLE_VERSION=$(konsole --version | awk '{print $2}')
KONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-$KONSOLE_VERSION"
git clone --depth 1 --branch "v$KONSOLE_VERSION" \
    https://invent.kde.org/utilities/konsole.git "$KONSOLE_SOURCE_DIR"
git -C "$KONSOLE_SOURCE_DIR" rev-parse HEAD
```

Then use a clean build directory and the new cache path:

```sh
rm -rf build
cmake -S . -B build -G Ninja -DKONSOLE_SOURCE_DIR="$KONSOLE_SOURCE_DIR"
cmake --build build
```

## License

This project is distributed under the GNU General Public License v2.0 or later (`GPL-2.0-or-later`). The full text is in [LICENSE](LICENSE). See [CHANGELOG.md](CHANGELOG.md) for release history.
