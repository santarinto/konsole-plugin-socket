# Socket protocol

Reference for direct socket clients. Prefer the [MCP server](mcp.md) unless
you are writing a client of your own; [the agent quickstart](agent-quickstart.md)
has copy-paste examples. The sockets are NDJSON: one JSON object per line,
`
`-terminated.

## How the pieces connect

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

## Discovery and meta.json

Each enabled session has its own discovery directory, named after the session plus a unique hash (for example `my-project-a1b2c3d4`). The base is the slug of the working-directory name (or `KONSOLE_AGENT_SESSION_NAME`), else the slug of the terminal title, else `session`, with leading dots stripped so the directory is not hidden and a base that would shadow an identity (`<pid>-<id>`, a bare number or a UUID) becomes `session`. The base is capped at 32 characters and further shortened when the runtime path is long so the complete `<runtimeRoot>/<base>-<hash>/out` path stays within the Unix socket pathname limit (107 bytes on Linux); if even a one-character base cannot fit, enabling fails with an error. The hash is 8 lowercase hex characters generated for each enabled-socket lifetime, and directories are created exclusively. While sockets are enabled this keeps live tabs and Konsole processes on distinct paths; after disabling or a restart the directory is removed and a path could in principle be reused, so a client resuming a remembered path must read `meta.json` and verify its `instanceId` matches the intended socket lifetime (or use `list_sessions` and address the session by `instanceId`). `meta.json` additionally carries `sessionId`, `instanceId` (a UUID string of this enabled-socket lifetime), `startedAt` and `windowId` (the Konsole `/Windows/N` D-Bus object). An absent or `null` `instanceId` is legacy metadata; metadata-only validation falls back to `legacy-pid:<konsolePid>` (with the pid-reuse limitation documented in the [inventory contract](session-inventory.md#legacy-metadata-fallback-and-malformed-instance-ids)) and rejects any other present value that is not a usable non-empty string instead of coercing it to text. The legacy `id` field keeps the Konsole session id for older clients; new clients should use `instanceId` when they need an unambiguous identity. At plugin start, discovery directories whose `konsolePid` is no longer running are removed.

On Unix, Qt's `QLocalServer::UserAccessOption` briefly creates a hidden `.XXXXXX/s` temporary socket and renames it into place. This plugin instead uses `NoOptions` inside the session directory (`0700`) and explicitly sets each final socket to `0600`, so those temporary discovery entries are not created. MCP discovery also ignores hidden entries.

**Compatibility.** Only the discovery directory name changed. Inside it, `in`, `out` and `meta.json` keep their fixed names, so a client that already discovered a directory opens `<dir>/in` and `<dir>/out` unchanged; the socket frames and `meta.json` version are unchanged and no metadata fields were renamed or removed. Clients must discover directories (for example `$XDG_RUNTIME_DIR/konsole-agent/*/meta.json`) or use `list_sessions`; the directory name is a readable path, not a durable identity. Legacy directories named with a bare session id or `<konsolePid>-<sessionId>` are still discovered and read. The MCP server resolves the directory name, full path, session id, `instanceId` and human-readable `name` as before, and `create_session` locates the new tab by its metadata instead of constructing `<konsolePid>-<sessionId>`; upgrade the MCP server together with the plugin, because an older MCP server's `create_session` still waits for the old `<konsolePid>-<sessionId>` directory.

`meta.json` is self-describing: `framing` is `ndjson`, `docs` contains absolute local paths to this README and the quickstart plus their GitHub URLs, and `in.frames` lists `text`, `key`, `snapshot` and `lines`. `in.hints` summarizes separate Enter frames, atomic text+submit frames, one-frame bracketed paste, opt-in acknowledgements and error frames. `bracketedPaste` is refreshed with the other dynamic metadata. Newer metadata also adds optional fields such as `labels` and the nullable `animal` label described below. The metadata `version` remains `1` because these fields and the protocol additions below are additive and backward-compatible.

### Read-only session inventory

For external read-only consumers such as a status tray applet or dashboard, `AgentSockets.inventory()` and `konsole-agent-discover inventory` return a versioned metadata-only JSON contract that never opens `in` or `out` and never reads terminal contents. Each row carries the validated absolute `path`, stable `identity`, nullable structured `animal`, explicit nullable `project`/`role`/`agent` labels (unknown values are `null`, never inferred), `model: null` (the plugin has no model metadata), and `status` (`present` or `stale`) with a `reason`. Inventory walks the root and each session directory through no-follow directory descriptors, stats/opens `meta.json` and socket nodes relative to the checked session descriptor, and verifies pathname/inode stability before returning `present`, so replacing a directory with an outside-root symlink between checks is rejected. Before copying or reusing a path, call `revalidate` with its expected identity; a reused directory fails identity comparison. See [Read-only session inventory contract](session-inventory.md).

### Session names

Every enabled session also gets a human-readable `name` in `meta.json`, so an agent can tell tabs apart without decoding `<session-base>-<hash>`:

- the base is the last component of the working directory (`my-project`), else the slug of the terminal title, else `session`;
- if another live session already uses that name, a numeric suffix is added (`my-project-2`, `my-project-3`);
- the environment variable `KONSOLE_AGENT_SESSION_NAME` (slugified) overrides the base. It is read from the session environment, that is a Konsole profile or the environment Konsole itself was started with; an export inside the tab's shell is not visible to the plugin. The value applies to every tab that inherits it, and the numeric suffix still keeps the names unique;
- the "Rename Agent session…" context menu item changes the name of a running session. The new name is written to `meta.json` immediately; if the write fails the old name is kept and the error is shown.

A name that would shadow an identity is never used: a legacy `<pid>-<id>` or hashed `<base>-<8-hex-hash>` directory name, a bare number or a UUID is replaced by `session` for an automatic name, and a manual rename is refused with an explanation. Otherwise a client that resolves the directory name first could address the wrong tab, or a retired directory identifier could fall through to a human-name alias.

A name is assigned when the sockets are enabled and stays stable: renaming the tab or changing the directory does not rename it, and a restart assigns a fresh name from the current directory. The discovery directory is assigned at the same moment and its hash changes when sockets are re-enabled or Konsole restarts. The name is best effort across Konsole processes that start at the same instant; the MCP server refuses an ambiguous name instead of guessing. `list_sessions` returns it, and every MCP tool accepts it as `session` next to the directory name, the path, the session id and the `instanceId`.

### Explicit discovery labels

A session may carry optional explicit labels for its current project, role
and agent. They are read only from `KONSOLE_AGENT_PROJECT`,
`KONSOLE_AGENT_ROLE` and `KONSOLE_AGENT_AGENT` in the session environment
(Konsole profile or the environment Konsole itself was started with; an
`export` inside the tab's shell is not visible) when Agent sockets are
enabled. Values are trimmed, must be 1–128 UTF-16 code units, and control,
bidi-mark/override or line/paragraph separator characters make the label
invalid and it is omitted. Labels are
never guessed from the working directory, title, command line, history or
screen contents; this makes them useful when a tab is an SSH session whose
local cwd does not name the remote project.

If at least one label is set, `meta.json` contains an additive `labels` object
(absent otherwise):

```json
"labels": {"project": "ai-server", "role": "deepseek", "agent": "astra"}
```

Labels belong to one enabled-socket lifetime: disabling sockets removes the
discovery directory and its labels, re-enabling reads the current environment
again, and a restart creates a fresh `instanceId` without inheriting old
labels. Old metadata without `labels` remains valid and simply has no labels;
the metadata `version` stays `1` and older clients ignore the new field.
Discovery never enables a tab that has Agent sockets disabled.

The read-only inventory contract exposes these as top-level nullable `project`,
`role` and `agent` fields (`null` when unknown) alongside the `labels` object,
so a consumer does not need to guess which labels are absent. It never infers
labels from cwd, title, process or screen. The inventory `model` field is
always `null`; the plugin does not record a model identity.

### Animal tab titles

By default the plugin also prepends a short English animal name to the tab title format of every enabled session (`fox`, `owl`, `lynx`, …), so a person can tell tabs apart at a glance: the default format `%d : %n` becomes e.g. `fox — %d : %n`. The name is allocated when the sockets are enabled, stays stable while they are enabled, and is unique among currently enabled sessions in this Konsole process. The title prefix remains display-only for `name`, ids and socket paths, while `meta.json` records the plugin-allocated label in an additive nullable `animal` field (`"animal": "fox"` or `null`). `animal` is `null` when no animal label was allocated for that enabled-socket lifetime: opt-out, a tab renamed manually before allocation or an allocation released after a manual rename, legacy metadata without the field, or invalid metadata. Consumers must read `animal` from metadata rather than parsing `title`. The window title follows the active tab title as usual. Turning Agent sockets off for a tab restores its previous title format, unless the user renamed the tab meanwhile; a tab renamed manually before enabling is left alone. Opt out in `konsolerc`:

```ini
[AgentSockets]
AnimalTabTitles=false
```

The setting is read when a session's sockets are enabled; disabling it stops new titles from being applied but does not rename tabs already titled — turn Agent sockets off for a tab to restore its previous format. Sessions enabled with the setting off have `"animal": null` in `meta.json` and in the inventory contract.

If a tab is renamed manually while sockets are enabled (Konsole's Rename Tab dialog or a D-Bus title/title-format change), the plugin observes the title-format change, releases the allocated animal name, restores only the format that was still its own, and clears `meta.json`'s `animal` to `null` while preserving the manual title. The same release is observed through session/controller title signals (with a periodic reconciliation pass for D-Bus format-only changes), and programmatic format updates are guarded so they do not recursively re-trigger release checks. A transient failure to write `meta.json` keeps the intended animal state and retries publication once the directory is writable again. A tab renamed manually before enabling stays untouched, and `AnimalTabTitles=false` still allocates no animal.

### Agent tab icons

The plugin identifies the AI agent running in the foreground of every Konsole
tab and sets that tab's icon to the agent's mark. Detection uses the local
process table (the session's terminal foreground process group, using
`tpgid` from `/proc/<shell-pid>/stat` so it still works after the group leader
exited, plus interpreter script paths and executables such as
`node .../codex.js`);
it never reads the tab title or the screen text. Supported agents are Claude
Code, Codex, OpenCode, Gemini CLI, Kimi Code, Grok CLI and Hermes Agent.

The icons are private theme icons named `kpls-agent-<slug>` (SVG and a 48×48
PNG) installed under `share/konsole-plugin-socket/icons/hicolor`; their sources
and licenses are recorded in `icons/NOTICE.md`. The plugin prepends that icon
root to `QIcon::themeSearchPaths` and calls `Session::setIconName` with the
unique name (never `utilities-terminal`). The icon is applied regardless of
whether Agent sockets are enabled for the tab. When the agent exits, the
session's previous icon name is restored verbatim, and the agent icon is
re-applied if a profile change or OSC 32 replaces it while the agent is still
running. Konsole's bell, activity, silence, read-only and copy-input states
still replace only the painted icon for the duration of that state and then
show the agent icon again. In a split, Konsole paints one tab icon and the view
that last emitted an icon change sets it; the plugin does not override that
stock behaviour. Detection is local: an agent running on the far side of an
`ssh` session is not distinguished from `ssh`.

## Client examples

`examples/` contains a minimal Python client and a socat helper. Both talk to the discovery directory of an enabled session (for example `$XDG_RUNTIME_DIR/konsole-agent/my-project-a1b2c3d4`).

```sh
python3 examples/python_client.py "$XDG_RUNTIME_DIR/konsole-agent/my-project-a1b2c3d4" --run "echo hello"
ROOT="$XDG_RUNTIME_DIR/konsole-agent/my-project-a1b2c3d4" examples/socat.sh "echo hello"
```

The Python client reads the initial `snapshot` from `out` and can send a shell command to `in` as `text` + `key:enter`. The socat helper does the same with `socat`. Both are exercised by `qa/examples-xvfb.sh`.

## Snapshot

Every new `out` reader immediately receives a `snapshot` frame; when the screen changes, full `update` frames follow with the same screen fields and `buffer` (`primary` or `alternate`). While the screen does not change, no further frames are sent. `seq` grows with every sent `update`, and `epoch` changes when the source changes and on primary/alternate switches. `snapshot` frames of the `out` channel and of `in:snapshot` also carry `seq` and `epoch` of the current bridge state. A `{"type":"snapshot","id":"..."}` request on `in` copies the optional request `id` into the reply. The initial `out` snapshot includes the live `bracketedPaste` boolean, and `in:snapshot` returns the same value: whether text can currently be delivered as one bracketed paste. The `in:snapshot` reply also carries `buffer` (`primary` or `alternate`). `buffer` is not part of the initial `out` snapshot; it is sent on `update` frames and on `in:snapshot`.

Updates are coalesced to at most 20 per second without starvation under continuous output; an unchanged state is not sent again. Each reader may have one active and one pending frame: a pending frame that has not started writing is replaced by a newer one, while a partially written frame is completed in full. A slow reader does not block the UI, input or other readers.

The snapshot shows the visible area of the current primary or alternate buffer. The source is the last focused view of the session, tracked through `TerminalDisplay::compositeFocusChanged`; it is kept when focus moves to another window or application. If no view has been focused yet, the first existing view of the session is used.

The `columns` and `rows` fields are the size of the visible area, and `lines` holds exactly `rows` lines, including empty ones. Trailing spaces are preserved and colors are not sent; a line's length may differ from `columns`. `cursor` holds zero-based `{row,column}` coordinates in terminal cells, not in characters of the line, or `null` when the cursor is outside the visible area.

To read output above the visible screen, send `{"type":"snapshot","history":N}` on `in`, where `N` is 1–2000. The reply keeps the visible `lines` unchanged and adds `history`: `{"dropped":D,"next":H,"lines":[{"index":N,"text":"...","wrapped":bool}]}`. It contains up to `N` completed lines immediately before absolute head `H`, including scrollback; the current incomplete line is excluded. Indices and `dropped` have the same meaning as in the lines stream. The optional `lines` stream itself still starts at the current head and never replays old history. MCP `tail_lines` uses this field when available and retains its old fallback for older plugins.

## Text input

The `in` frame `{"type":"text","text":"..."}` accepts newlines (LF, CR and CRLF; CR and CRLF are normalized to LF) as well as printable text. Every other control character and the bidi overrides are still rejected with `bad-request`; send them as `key` events.

Non-empty text is delivered as one bracketed paste whenever the application in the terminal enabled bracketed paste (DECSET 2004, `Emulation::programBracketedPasteMode()`): `ESC[200~`, the text, `ESC[201~`. This includes single-line text, so a separate `key` Enter frame afterwards is never mistaken for part of the paste by a TUI with paste-burst detection. Otherwise a multi-line text is refused with the wire error `paste-unavailable` and nothing is typed: splitting it into lines would press Enter between them and submit a half-written prompt, and typing it raw would run each line as a command. Single-line text without bracketed paste is sent directly. A `ESC[201~` sequence inside the text is stripped (repeatedly, until none is left) so a client cannot close the paste early.

The plugin never adds an Enter on its own: without `submit` the text is inserted as-is, and `{"type":"key","key":"enter"}` submits it. A text frame may instead carry `"submit": true` (a bool; any other type is `bad-request`): the plugin then inserts the text and presses Enter as one atomic unit — the CR follows the delivered text (after `ESC[201~` for a bracketed paste) inside the same delivery, with no second frame and no client-side wait in between. This is the preferred way to send a prompt to a TUI chat such as OpenCode, Codex or Claude Code, where a separate Enter frame can land in a different foreground program or be swallowed by paste-burst detection. `submit` is opt-in per frame and additive: a plugin that does not know the field ignores it and never submits, so clients must check the `meta.json` hints for `{submit:true}` before relying on it and fall back to text plus a separate Enter key frame otherwise. A refused text (`paste-unavailable`) types nothing and presses no Enter, with or without `submit`; empty text with `"submit": true` presses Enter only.

Successful `text` and `key` frames stay silent by default for compatibility. Add a client-chosen `id` to either frame to opt into `{"type":"ok","id":...}` after the plugin accepts it. The acknowledgement covers input delivery to the terminal emulation, not shell command completion. A `text` or `key` frame with no emulation bound returns `not-ready` instead of `ok`. Errors are `{"type":"error","code":"..."}` on `in`: `bad-request`, `unknown-key`, `paste-unavailable`, `not-ready`, or `busy` for a second writer. Clients should correlate `ok`/`error` and then watch the screen or command events; a TUI may display a paste as `[Pasted ~N lines]` instead of its literal text.

## Command events

The `out` channel additionally publishes `{"type":"command","source":...,"event":...,"commandId":...,"status":...,"exitCode":...}` frames from shell integration. `source` is `osc777`, `osc133` or `silence`; `event` is `started`, `finished` or `silence`; `commandId` is an internal quint64, one per command. `status` is `error` or `unknown` (and `success` if integration ever supplies an explicit zero code); `exitCode` is always `null` while Konsole gives the plugin only the line's error bit rather than the exact code. The absence of an error is not turned into `success`: OSC 777 and stock OSC 133 usually yield `unknown`.

After output goes quiet, a `silence` frame arrives with the current `commandId` (or 0); it does not finish the command. Command frames go through a separate reliable FIFO per client and are not lost to update coalescing (if that queue overflows, the oldest events are dropped). The plugin does not enable the user's monitor prompt/silence settings and creates no desktop notifications. A new `out` reader receives only `snapshot` and no invented current command state, so it may see `finished` without having seen `started`. OSC 777/133 come from the program running in the terminal and are untrusted hints, not an exact process state.

## Lines stream

The optional stream of completed lines is enabled with an `in` frame: `{"type":"lines","enabled":true}` (or `false`). The reply on `in` is `{"type":"lines","enabled":...,"head":N,"epoch":E}`. The stream is disabled by default, and `out` behavior is unchanged until it is enabled.

With the stream enabled, `out` additionally publishes `{"type":"lines","epoch":E,"lines":[{"index":N,"text":"...","wrapped":bool}]}` frames. `index` is absolute relative to the start of the session: `index = dropped + line offset`, where `dropped` accumulates from `Emulation::updateDroppedLines`, so the indices of surviving lines do not change when history is dropped. Text is read through `Screen::text(..., PlainText)` in logical order (visual bidi reordering happens only at paint time) with trailing spaces preserved, and `wrapped` comes from `LineProperty`. The head position is `dropped + getHistLines() + getCursorY()`: the current incomplete line is not published.

Lost or reordered lines never happen silently: instead of a skip, a `{"type":"gap","epoch":E,"reason":"...","next":N}` frame arrives, immediately followed by a full `update` with a fresh `seq`. Reasons: `resize`, `screen-change`, `source-change`, `non-append`, `history-drop`, `reset`, `slow-client`. The `lines` flag is session-scoped (it enables the stream for all current and future readers of the session), and the `epoch` in `lines`/`gap` belongs to the line stream and is not the same as the `epoch` of snapshot/update. A new reader gets the current `snapshot` and starts at the current head, without old history. The alternate screen only produces full `update` frames; returning to primary is accompanied by a `gap`. Each reader has its own `next`/`epoch` and a bounded queue; a slow client gets a `gap` and a resync, and the GUI thread is not blocked.

## Known limitations

The choice between several views of one `Session` is not covered automatically: the stock Konsole split creates a new `Session`.

Actions set on a `ViewManager` before the plugin loads are lost on the first menu refresh: the stock API provides no getter for the existing list, and the change signal does not repeat the previous value. Stock Konsole has no source of such a list; the limitation applies to external plugins and KPart hosts that installed actions before AgentSockets.

The "Copy socket path" item copies the session directory (the same path shown next to the toggle), not the individual `in`/`out` files. The Plugins → Agent sockets action is registered through `IKonsolePlugin::menuBarActions`; KPart hosts that do not call it keep the per-session context menu action and the D-Bus `enableSession` path.

Earlier, on Konsole 26.08.2 with Qt 6.12, a SIGSEGV was observed in the `QLayout::activate` → `QToolBarAreaLayoutInfo` chain if, after a cross-window drag, the context menu of the moved session was opened and the sessions were then closed. The original split-view transfer scenario crashed 5 out of 5 runs without the plugin. This is an upstream Konsole/Qt limitation, not the plugin's; on Konsole 26.08.3 `qa/repro-drag-close.sh` passes.
