# Konsole Agent Sockets

![Konsole Agent Sockets banner](docs/brand/konsole-agent-sockets-banner.png)

<p align="center"><a href="https://github.com/santarinto/konsole-plugin-socket/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/santarinto/konsole-plugin-socket/ci.yml?branch=main&label=CI" alt="CI"></a> <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--2.0--or--later-blue" alt="License: GPL-2.0-or-later"></a> <a href="https://github.com/santarinto/konsole-plugin-socket/releases"><img src="https://img.shields.io/github/v/release/santarinto/konsole-plugin-socket" alt="Latest release"></a> <a href="https://www.opendesktop.org/p/2383462/"><img src="https://img.shields.io/badge/KDE%20Store-opendesktop-1d99f3" alt="KDE Store"></a> <a href="https://pypi.org/project/konsole-agent-mcp/"><img src="https://img.shields.io/pypi/v/konsole-agent-mcp?label=PyPI" alt="PyPI"></a> <a href="https://pypi.org/project/konsole-agent-mcp/"><img src="https://img.shields.io/pypi/dm/konsole-agent-mcp?label=PyPI%20downloads" alt="PyPI downloads"></a> <a href="https://pypi.org/project/konsole-agent-mcp/"><img src="https://img.shields.io/pypi/pyversions/konsole-agent-mcp" alt="Python 3.11+"></a> <img src="https://img.shields.io/badge/Qt%206-KF6-green" alt="Qt 6 / KF6"> <img src="https://img.shields.io/badge/Linux-KDE%20Plasma-1d99f3" alt="Linux / KDE Plasma"> <a href="mcp/README.md"><img src="https://img.shields.io/badge/MCP-server-purple" alt="MCP server"></a></p>
<!-- CodeRabbit badge: add it here when the app is enabled for the repository. -->

**Version 1.2.0.** External Konsole plugin that lets an agent read a tab's screen and type into it through two local Unix sockets — no screenshots, no OCR, no multiplexer. This is the English version; the Russian one is [readme_ru.md](readme_ru.md). Get it on the [KDE Store](https://www.opendesktop.org/p/2383462/).

## Why / use cases

AI agents already live in terminals, but the terminal is a black box to them: they cannot reliably see what is on the screen, tell tabs apart, or know when a command actually finished without screenshots, OCR hacks, or wrapping every shell in tmux. Konsole Agent Sockets closes that gap from inside Konsole: an enabled tab gets a discovery directory with an `in` socket (type into the session), an `out` socket (read the exact screen as structured frames) and a self-describing `meta.json`.

What that unlocks:

- **Drive the TUI you are already running.** Send a prompt to Codex, OpenCode or another agent in a tab and submit it with Enter; read its replies back from screen snapshots. When that TUI has bracketed paste enabled, text arrives whole as one bracketed paste, so the following Enter submits instead of becoming part of the paste. With a current plugin, prompt and Enter go out as one atomic operation — nothing can land in between.
- **Let an agent finish real work.** `run_command` waits for actual completion (shell-integration `finished` event or silence), `tail_lines` reads completed lines including scrollback, and `wait_for` watches the screen for a pattern — no polling screenshots and no sleep-based guessing.
- **Work across tabs and windows.** `list_sessions` discovers every enabled session (directory, id, `instanceId`, human-readable name, cwd, window, and optional explicit `project`/`role`/`agent` labels for filtering without reading screens), and `create_session` opens a tab with sockets already on. Enabled tabs also carry a short animal name in their title (`fox`, `owl`, `lynx`, …) so a person can tell them apart at a glance. Every tab also shows the icon of the AI agent running in the foreground (Claude Code, Codex, OpenCode, Gemini CLI, Kimi Code, Grok CLI or Hermes Agent), detected from the local process rather than the title or screen. Background and inactive tabs keep working: the `out` stream tracks the last focused view of the session.
- **Power a tray or dashboard.** The read-only `inventory` contract returns metadata-only JSON for every enabled session: validated absolute path, stable identity, nullable structured animal label, explicit project/role/agent labels (unknowns as `null`) and `present`/`stale` status with a reason. It never opens sockets or reads terminal contents, invents no model/busy/context state, and offers `revalidate` before copying a path.
- **Automate without a multiplexer.** Direct `socat` or Python clients use the same NDJSON sockets. There is no tmux/screen session to create, attach or clean up, and Konsole's own split, detach and close semantics stay untouched.

Why a Konsole plugin rather than a generic terminal socket? Because the useful facts live in Konsole's emulation, not in a pty byte stream: which buffer is showing (`primary`/`alternate`, with `epoch` changes), whether the program enabled bracketed paste, where the cursor is, and what the last focused view printed after you switched windows. The plugin subclasses the stock `IKonsolePlugin` — it works with an unpatched Konsole, there is no extra daemon inside the session, and each tab opts in from its context menu or the **Plugins → Agent sockets** action (disabling sends `bye` and removes the discovery directory). It is also a complete small system — plugin, socket protocol, MCP server, unit tests and Xvfb QA for every scenario.

## Quick start

Install the Arch package from [GitHub Releases](https://github.com/santarinto/konsole-plugin-socket/releases) or the plugin from the [KDE Store](https://www.opendesktop.org/p/2383462/), or build against the installed Konsole without installing anything (see [Arch Linux](docs/arch.md) for the PKGBUILD and AUR status):

```sh
git clone --depth 1 --branch v26.08.3 \
    https://invent.kde.org/utilities/konsole.git \
    "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake -S . -B build -G Ninja \
    -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
QT_PLUGIN_PATH="$PWD/build" konsole
```

Details (including the pinned source-cache commit) are in [Build, install and QA](docs/build.md). In the new Konsole, enable **Agent sockets** for the active pane from **Plugins → Agent sockets** (also in the hamburger menu, with an optional shortcut in Configure Keyboard Shortcuts) or from a tab's context menu; its checkmark shows the active pane's state. **Copy socket path** copies the session's discovery directory while sockets are enabled. If a TUI captures right clicks with mouse tracking, open the Konsole menu with Shift+right-click, the Context Menu key, or Shift+F10 for the hamburger menu.

<p align="center"><img src="docs/screenshots/agent-sockets-menu.png" alt="Session context menu with the Agent sockets path and Copy socket path"></p>

Without sockets enabled, the same menu shows neither item; both screenshots and the logo variants are in [docs/screenshots/](docs/screenshots/README.md).

The MCP server is published on PyPI as [`konsole-agent-mcp`](https://pypi.org/project/konsole-agent-mcp/). It is a separate Python package: start it with one command using `uvx`, or install it with `pip` (Python 3.11+; the Konsole plugin is installed separately):

```sh
uvx konsole-agent-mcp
# or
pip install konsole-agent-mcp
konsole-agent-mcp
```

Connect an MCP client with `uvx`:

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

Or run it from a checkout (`uv` must be on `PATH`; use an absolute path to `mcp/`):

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

Call `list_sessions`, then `read_screen`, `send_text` or `send_key` on the enabled session; `create_session` opens a tab with sockets already on. Installation notes for Arch, Debian/Ubuntu and Fedora and other client configurations are in [MCP server](docs/mcp.md). With only a discovery directory, use the [agent quickstart](docs/agent-quickstart.md).

## How it connects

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

The agent speaks MCP over stdio; the server speaks NDJSON to the session. Prefer the MCP server — it adds session discovery by name, completion waiting and compatibility fallbacks for older plugins. Direct clients skip the server and use the same sockets; see [Socket protocol](docs/protocol.md).

## Documentation

- [Agent quickstart](docs/agent-quickstart.md) — socat, Python and MCP examples, step by step.
- [Socket protocol](docs/protocol.md) — discovery and `meta.json`, session names, snapshot/update frames, text input and acknowledgements, command events, the lines stream, client examples and known limitations.
- [Session inventory contract](docs/session-inventory.md) — read-only metadata-only JSON for external consumers, stale/identity rules and revalidation before copying a path.
- [MCP server](docs/mcp.md) — every tool, session resolution rules, inventory/revalidate CLI, and client configuration for MCP, opencode and ZCode.
- [Build, install and QA](docs/build.md) — source cache, building, running without installation, installation, unit tests, Xvfb QA scenarios, and rebuilding after a Konsole update.
- [Arch Linux](docs/arch.md) — the release package, PKGBUILD build and AUR status.
- [Logo](docs/brand/konsole-agent-sockets-logo.png) — standalone project logo (transparent PNG).
- [Changelog](CHANGELOG.md) · [Contributing](CONTRIBUTING.md) · [License](LICENSE)

## Security

The sockets rely on filesystem permissions, not authentication. The runtime root and each session directory are `0700`, `in`, `out` and `meta.json` are `0600`, all owned by the user running Konsole. Any process of the same user (including any agent the user starts) can connect, read the screen and type into the session; there is no capability to distinguish them, and no privilege boundary is intended. Do not rely on these sockets to contain untrusted code: run untrusted programs as another user or in a sandbox. Frames from the terminal (`OSC 777`/`OSC 133` command events in particular) are untrusted hints produced by whatever program runs in the session.

## License

This project is distributed under the GNU General Public License v2.0 or later (`GPL-2.0-or-later`). The full text is in [LICENSE](LICENSE). See [CHANGELOG.md](CHANGELOG.md) for release history.
