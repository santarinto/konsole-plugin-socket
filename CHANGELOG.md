# Changelog

All notable changes to this project are documented here. The format is based on
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project uses
[Semantic Versioning](https://semver.org/).

The product version is independent from the Konsole version that the plugin is
built against; see README.

## [Unreleased]

### Added

- Read-only metadata-only session inventory contract for external consumers:
  `AgentSockets.inventory()` and `konsole-agent-discover inventory` return a
  versioned JSON envelope (`inventoryVersion`, UTC `generatedAt`,
  `availabilityBasis: "metadata-only"`) with validated absolute session
  `path`, stable `identity`, nullable structured `animal`, explicit nullable
  `project`/`role`/`agent` labels (unknown values are `null`), `model` always
  `null`, existing metadata and `present`/`stale` status with a reason. It
  never opens `in`/`out`, never reads terminal contents, validates ownership,
  file types, symlinks, metadata size/JSON, live Konsole pid and socket nodes,
  and detects metadata identity changes during a read.
  `revalidate --path ... --identity ...` / `revalidate_path()` rechecks a path
  and expected lifetime identity immediately before copying or reuse, rejecting replaced or reused
  directories (KPLS-60).
- Plugin `meta.json` now includes an additive nullable `animal` field carrying
  the plugin-allocated animal label from tab-title state; it is `null` when
  animal titles are off, a tab was renamed manually, the allocation was
  released, or metadata is legacy/invalid. Metadata `version` stays `1`.
  Existing `list_sessions` / CLI `list` output adds `path` and `animal`
  without renaming fields, and `resolve` adds `animal`; metadata reads are
  bounded to 1 MiB (KPLS-60).
- Contract documentation and machine-readable example in
  `docs/session-inventory.md` and `docs/examples/session-inventory.json`, with
  unit fixtures for animal on/off/manual-rename/legacy, invalid/missing/
  oversized metadata, dead/stale/reused instances, ownership/type/symlink
  errors and zero socket connections; isolated Xvfb QA covers live animal
  metadata and the inventory/revalidate CLI (KPLS-60).

### Fixed

- PR #22 follow-up: no-follow directory `open()` returning `ENOTDIR` for a
  symlink is now classified via a no-follow fd-relative stat as a forbidden
  symlink instead of a plain non-directory; both `ELOOP` and `ENOTDIR` paths
  are covered. JSON-escaped lone surrogates (`Cs`) in `instanceId`/labels are
  rejected, corrupt surrogate metadata/path/error strings are sanitized or
  safely escaped for strict UTF-8 CLI output while normal Unicode is
  preserved, and `inventory`/`revalidate` now distinguish a truly missing root
  (`ENOENT`, empty inventory / stale revalidation) from `EACCES`, `EIO`,
  `ENOTDIR` and other failures, which propagate instead of looking empty
  (KPLS-60).
- PR #22 review follow-up: metadata-only inventory now opens the runtime root
  and each session directory through no-follow directory descriptors, performs
  fd-relative `meta.json`/socket stat and open (still never connecting to
  `in`/`out`), and verifies the root and session pathnames still point to the
  checked inodes before reporting `present`; swapped-in outside-root symlinks
  or replacement directories are stale. `resolve()` and `Session.identity` now
  enforce the same strict `instanceId` validation on every lookup path, with
  absent/null still the legacy fallback (KPLS-60).
- PR #22 review follow-up: `AgentSessionBridge` retains the intended
  `animal` state when a metadata write fails and retries publication after a
  recoverable write error instead of rolling back while the plugin allocation
  changed. A live enabled tab renamed manually through the Konsole UI or D-Bus
  now releases its animal allocation, restores only its own format, clears
  `meta.json` `animal` while preserving the manual title, and avoids recursive
  programmatic title updates; before-enable manual rename and
  `AnimalTabTitles=false` regressions stay intact (KPLS-60).
- Metadata-only inventory validation now rejects malformed `instanceId` values
  (objects, arrays, numbers, booleans, empty/whitespace-padded strings, overlong
  strings and control/bidi strings) as stale with `null` `instanceId`/`identity`
  instead of coercing them into an identity string; absent or `null`
  `instanceId` remains the documented `legacy-pid:<konsolePid>` fallback with
  its pid-reuse limitation. `list_sessions` and instance-id resolution reject
  malformed shapes the same way. `_read_meta` checks the opened file's owner
  via `fstat` and uses `O_NONBLOCK` on Unix so a regular `meta.json` swapped to
  a FIFO between stat and open cannot freeze inventory (KPLS-60 review
  follow-up).
- MCP server: `create_session` now reaches the session bus even when the
  server was launched without `DBUS_SESSION_BUS_ADDRESS` (scrubbed client
  environment): `qdbus6` calls default to
  `unix:path=$XDG_RUNTIME_DIR/bus` instead of failing X11 autolaunch
  (KPLS-59).
- QA harness no longer leaks D-Bus-activated daemons (`ksecretd`,
  `xdg-desktop-portal-kde`, ...) after Xvfb runs: the temporary session bus
  is hermetic (no standard service directories), runs execute under
  `setsid` with a process-group and bus-address sweep on every exit path,
  and `qa/dbus-cleanup-check.sh` verifies zero survivors after normal and
  timed-out runs. QA-only change; plugin behaviour is unchanged (KPLS-58).

## [1.2.0] - 2026-12-21

### Added

- MCP server distribution: `konsole-agent-mcp` can be started with one `uvx`
  command or installed with one `pip` command, and the package installs the
  `konsole-agent-mcp` and `konsole-agent-discover` console scripts. The package
  version is `0.2.0` (single source in `konsole_agent_mcp.__version__`);
  installation notes cover Arch, Debian/Ubuntu and Fedora with Python 3.11+
  and keep the Konsole plugin as a separate install. `uv build --project mcp`
  produces the wheel and sdist; version `0.2.0` is published on
  [PyPI](https://pypi.org/project/konsole-agent-mcp/) and publishing stays with
  the maintainer (KPLS-42).
- Tabs show the icon of the AI agent running in the foreground (Claude Code,
  Codex, OpenCode, Gemini CLI, Kimi Code, Grok CLI and Hermes Agent), detected
  from the local foreground process group rather than the tab title or screen
  text. Icons are private `hicolor` theme assets installed with the plugin,
  restored when the agent exits and re-applied after a profile change; free
  icon sources and licenses are recorded in `icons/NOTICE.md` (KPLS-40).
- Explicit discovery labels: optional `KONSOLE_AGENT_PROJECT`,
  `KONSOLE_AGENT_ROLE` and `KONSOLE_AGENT_AGENT` session environment values are
  captured when Agent sockets are enabled and written as an additive `labels`
  object in `meta.json` for that socket lifetime only (metadata version stays
  `1`; old metadata and clients stay compatible). MCP
  `list_sessions(project=..., role=..., agent=...)` filters by labels and
  returns `name`, `instanceId`, `live` and `labels` without inspecting screen
  text or history; duplicate live matches remain explicit, and the JSON CLI
  `konsole-agent-discover list|resolve` resolves labels only when unique and
  refuses ambiguous matches (the module `resolve_labels()` helper also refuses
  a replaced session with `session-changed`) (KPLS-50).
- Enabled tabs get a short English animal name prepended to their tab title
  format by default (`fox — %d : %n`), so a person can tell many tabs apart;
  disable with `AnimalTabTitles=false` in the `konsolerc` `[AgentSockets]`
  group. Turning Agent sockets off for a tab restores its previous title
  format, and tabs renamed manually are respected (KPLS-48).
- Native checkable **Agent sockets** action in the Konsole **Plugins** menu
  (also in the hamburger menu): its checkmark tracks the active pane, and
  toggling manually enables or disables only that session. It can be assigned
  a shortcut in Configure Keyboard Shortcuts (none by default). Shift+right
  click and the Context Menu key remain working ways to open the context menu
  while a TUI captures right clicks with mouse tracking (KPLS-51).
- Self-describing `meta.json`: NDJSON framing, local and GitHub documentation
  links, supported input frames and short usage hints. Added an agent quickstart
  with MCP, socat and Python examples. The metadata version remains `1`.
- Opt-in `ok` acknowledgements for `text` and `key` frames carrying an `id`.
- Atomic text+submit for TUI chats: a `text` frame with `submit:true` inserts
  the text and presses Enter as one unit (after the bracketed-paste terminator
  when applicable), advertised in `meta.json` hints as `{submit:true}` while
  the metadata version stays `1`. MCP `send_text(enter=True)`, `run_command`
  and `create_session` use it when advertised and fall back to text plus a
  separate Enter frame for older plugins; a refused text (`paste-unavailable`)
  still types nothing and presses no Enter (KPLS-49).
- `in:snapshot` now reports `bracketedPaste` and `buffer`, and accepts an
  optional `history` count (up to 2,000) to return existing completed lines and
  scrollback without changing the visible `lines`. MCP `tail_lines` uses it and
  keeps a compatibility fallback for older plugins.
- MCP `create_session` creates a tab in the parent session's Konsole window via
  D-Bus, enables its Agent sockets, optionally submits a command and returns the
  new session identity and discovery path. `meta.json` carries `windowId`.
- MCP uses advertised `ok`/`id` acknowledgements with a compatibility fallback,
  and exposes protocol docs, input hints and `bracketedPaste`. `read_screen`
  takes that flag from the `out` snapshot when the plugin sends it, and from
  `meta.json` otherwise. `list_sessions` still reads discovery metadata.

### Changed

- Discovery directories are now named `<session-base>-<hash>` (for example
  `my-project-a1b2c3d4`) instead of `<konsolePid>-<sessionId>`. Only the
  directory name changes: `in`, `out` and `meta.json` keep their fixed names,
  the socket frames and metadata version stay unchanged, and legacy
  `<konsolePid>-<sessionId>` and bare-id directories are still discovered.
  The base is fitted to the complete Unix socket path budget, and
  directory-shaped names are reserved so retired directory identifiers cannot
  alias another tab. The MCP server resolves the new names by metadata,
  tracks the created session identity even without a command, and
  `create_session` finds the new tab by its session id and Konsole pid instead
  of assuming the old directory name (KPLS-39).

### Fixed

- The Russian MCP documentation now describes one bracketed paste for multiline
  text instead of the obsolete line-by-line behavior.
- The manual Arch plugin CI uses the actual `kcoreaddons`, `ki18n` and `kxmlgui`
  package names. Metadata QA waits for persistent D-Bus title changes instead of
  racing transient OSC titles.
- Socket setup no longer creates Qt's transient hidden `.XXXXXX/s` entries;
  final sockets retain their explicit `0600` permissions inside a `0700` session
  directory.
- Session metadata refreshes the dynamic title and working directory after
  terminal output even without shell integration; unchanged metadata is not
  rewritten.
- MCP retries a transient `busy` left by the previous connection's asynchronous
  disconnect for up to 500 ms; a real concurrent writer is still rejected.
- A failed `in` write that already has a queued `busy` frame is reported as
  `busy` and retried. A write that fails without that frame stays `closed` and
  is not sent again.
- `create_session` rejects a parent session with a missing or malformed
  `windowId` before calling D-Bus, instead of opening the tab in `/Windows/1`.
- Non-empty text frames are delivered as one bracketed paste whenever the terminal
  application enabled bracketed paste (DECSET 2004), single-line text
  included, so a separate Enter frame afterwards is not swallowed as part of
  a paste burst by TUIs such as Codex (KPLS-47). Without bracketed paste,
  single-line text is typed directly and multiline text stays refused with
  `paste-unavailable`.
- The initial `out` snapshot includes the live `bracketedPaste` state. A
  `text` or `key` frame is `ok` only after it reaches the terminal emulation;
  with no emulation bound the plugin returns `not-ready` instead of dropping
  the frame silently. Enabling sockets over D-Bus returns the
  startup error without a modal dialog. The installed quickstart stays at
  `docs/agent-quickstart.md`, matching the README link.

## [1.1.0] - 2026-12-05

### Added

- Human-readable, unique session names: `meta.json` carries `name`, derived
  from the working directory (or the title), with a numeric suffix on
  collision, an override through `KONSOLE_AGENT_SESSION_NAME` (read from the
  session environment, not from the shell inside the tab) and a
  "Rename Agent session…" context menu item that rolls back on a failed write.
  Names that shadow a directory name, a session id or an instance id are
  refused. The MCP server returns the name in `list_sessions` and accepts it
  wherever a session is addressed, ignoring stale directories for name lookups.

- Multi-line text input: `text` frames accept newlines and are delivered as one
  bracketed paste (`ESC[200~ ... ESC[201~`) when the application enabled it
  (DECSET 2004), with a `paste-unavailable` wire error otherwise. Embedded
  `ESC[201~` terminators are stripped in linear time. `MCP send_text` sends the
  whole text as one frame and presses Enter only after the plugin accepted it;
  `run_command` normalizes CRLF before trimming the trailing newline and sends a
  multi-line command as one paste.

- Open-source project files: `CONTRIBUTING.md`, `SECURITY.md`,
  `CODE_OF_CONDUCT.md`, issue and pull-request templates, and Dependabot
  configuration.
- README badges for CI, license, release, KDE Store, Qt/KF6, platform and the
  MCP server.

### Fixed

- CI unit tests run in an Arch Linux container with Qt 6.5+, matching the CMake
  requirement instead of Ubuntu's older `qt6-base-dev`.
- The MCP server treats a broken or non-finite `konsolePid` (for example
  `1e999` in a hand-edited `meta.json`) as a dead session instead of raising
  `OverflowError`, and converts other untrusted JSON numbers safely.

## [1.0.3] - 2026-12-04

### Added

- README logo and context-menu screenshots (`docs/logo.png`,
  `docs/logo-256.png`, `docs/screenshots/`).

### Fixed

- Session discovery directories are now named `<konsolePid>-<sessionId>`
  instead of the bare session id. After a Konsole restart a remembered path no
  longer points at the new session that reused id `1`.
- `meta.json` now carries `sessionId`, `instanceId` (a UUID per enabled-socket
  lifetime) and `startedAt`; stale directories of dead Konsole processes are
  removed at plugin start.
- The MCP server reports `instanceId`/`startedAt`, resolves by instance id,
  refuses an ambiguous bare session id (`ambiguous-session`) and detects a
  replaced instance between calls (`session-changed`).

### Changed

- The MCP `session` argument still accepts a directory name, a full path, the
  legacy session id or the new instance id. Socket frames and the `meta.json`
  version are unchanged; the new metadata fields are additive and older clients
  ignore them.

## [1.0.2] - 2026-12-04

### Added

- MCP (stdio) server in `mcp/` (Python, `uv`, official `mcp` SDK) with
  `list_sessions`, `read_screen`, `send_text`, `send_key`, `run_command`,
  `wait_for` and `tail_lines` tools.
- Unit tests for the MCP protocol against a fake socket session, an Xvfb
  integration scenario `qa/mcp-xvfb.sh`, and MCP setup examples for `.mcp.json`,
  opencode and ZCode in both READMEs.

### Changed

- Removed the explicit `Id` from `KPlugin` metadata: the plugin id now follows
  the metadata file name (`konsole_agentsockets`), so kf.coreaddons no longer
  warns about a mismatch. Configurations that referenced
  `org.santarinto.konsole.agentsockets` must use the new id.

## [1.0.1] - 2026-12-04

### Changed

- Relicensed from `GPL-3.0-or-later` to `GPL-2.0-or-later` (the author is the sole
  copyright holder).
- Added `SPDX-FileCopyrightText` and `SPDX-License-Identifier` headers to every
  source file, test, QA script and CMake file.
- The product version is now the single CMake variable
  `AGENT_SOCKETS_PRODUCT_VERSION`; the `Version` field in the plugin metadata
  stays the Konsole version on purpose.
- User-facing menu entries and messages are in English.

### Added

- `KPlugin` metadata: `Description`, `Authors`, `Website`, `BugReportUrl`,
  `License`.
- Installation rules (`cmake --install`) and installation documentation for a
  user prefix and a system prefix.
- `examples/` with a Python client and a socat helper, exercised by
  `qa/examples-xvfb.sh`.
- Security section and screenshot placeholders.
- GitHub Actions CI workflow for unit tests.
- This changelog.

### Removed

- Internal tracker instructions from the public `AGENTS.md`; they now live in an
  ignored local file.

## [1.0] - 2026-12-04

First public release, tag `1.0`.

### Added

- External Konsole plugin (`IKonsolePlugin`, C++20/Qt 6) that works with stock
  Konsole without patching.
- "Agent sockets" context menu item per session, creating a discovery directory
  with `in`/`out` Unix sockets and `meta.json` (`0700`/`0600`).
- `out` stream: initial `snapshot` per reader, then full `update` frames with
  `seq`, `epoch`, `buffer` (`primary`/`alternate`), screen lines, cursor; 50 ms
  coalescing, deduplication, one active and one pending frame per client,
  64 KiB write chunks, slow clients isolated from the GUI.
- `in` channel: `text`, `key`, `snapshot` requests; `bad-request`, `unknown-key`
  and `busy` wire errors; single writer per session.
- Snapshot source tracking through the last focused view, surviving splits,
  detach, background tabs and minimized/inactive windows.
- Command lifecycle events from shell integration (OSC 777/OSC 133) with
  `started`/`finished`/`silence`, a stable `commandId`, honest `unknown` status
  and nullable exit code.
- Optional `lines` stream with absolute line indices, explicit `gap` frames and
  full resynchronization on history drop, reset, resize, source change and slow
  clients.
- "Copy socket path" context menu item.
- Stale runtime directory cleanup by `konsolePid`.
- Unit tests for the protocol, frame queue, update coalescer, socket writer,
  command state and line tracker.
- Xvfb QA harness with isolated display, D-Bus session and HOME/XDG directories;
  scenarios for stock behaviour, drag/close, readiness, command events, copy
  path and lines.
- Documentation split into English (`README.md`) and Russian (`readme_ru.md`).
- GPL-3.0-or-later licensing (relicensed to GPL-2.0-or-later in 1.0.1).
