# Build, install and QA

## Versions and plugin id

There are two versions. The product version (`1.2.0`, the `AGENT_SOCKETS_PRODUCT_VERSION` CMake variable and the release tag) describes this project. The `Version` field in the plugin metadata is the Konsole version (`@KONSOLE_PLUGIN_VERSION@`): Konsole's plugin loader compares the first five characters with its own release and silently ignores a mismatch. A plugin built for another Konsole release has to be rebuilt, and the product version is never written into that field.

The plugin id comes from the metadata file name: `konsole_agentsockets`. Earlier builds used `org.santarinto.konsole.agentsockets`. Configuration that names the old id has to be updated.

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

No installation into `/usr`, no `sudo` and no patched Konsole build are needed. Runtime directories are created under `${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/konsole-agent/<session-base>-<hash>`, for example `my-project-a1b2c3d4`.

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

The Arch package is pinned to one Konsole version. Install the `pkg.tar.zst`
attached to a GitHub release with `pacman -U`, or build it locally from
`packaging/arch` with `makepkg -si`. The AUR package `konsole-plugin-socket` is
not published yet while new AUR registrations are temporarily closed; once it
is available, install it with `yay -S konsole-plugin-socket` or
`paru -S konsole-plugin-socket`. The dependency is `konsole=<exact version>`.
Details are in [Arch Linux](arch.md).

## Unit tests

The protocol components and tests do not use Konsole, ECM or KF. They only need Qt 6 Core/Test:

```sh
cmake -S . -B build-tests -G Ninja -DBUILD_PLUGIN=OFF -DBUILD_TESTING=ON
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

## QA

`qa/stock-konsole-xvfb.sh` starts stock Konsole on a separate Xvfb and checks a new tab, split-session isolation, detach, `in:text/key/snapshot`, the initial `out:snapshot` (two readers, trailing spaces, Unicode, combining characters, scrollback, alternate-screen vim and the last focused view), `bye` and runtime directory cleanup. `qa/repro-drag-close.sh` checks closing a split through the GUI button, cross-window tab drag with split view, and sequential session closing. `qa/readiness-xvfb.sh` checks that the runtime directory and the `err` socket are absent before and after enable, `xdotool` input, an update on scroll with a second session staying isolated, wire errors `bad-request`/`unknown-key`, a `busy` second writer, opt-in acknowledgements, paste state and scrollback history, animal title on/off/paired/displayed behavior, live manual tab rename through the Konsole UI and D-Bus (including a read-only-directory metadata write failure and recovery retry), a before-enable manual rename and opt-out regression, concurrent reads of a whole `meta.json` during title/cwd/resize, stale-PID sweeping after `kill -9`, and a loader refusal on a plugin version mismatch. `qa/command-xvfb.sh` checks command frames: the OSC 777 lifecycle, the OSC 133 fallback without an invented exit code, `silence` instead of `finished`, no invented state for a new reader, and unchanged monitor settings. `qa/copy-path-xvfb.sh` checks the "Copy socket path" menu item: it is available while sockets are enabled, pasting with `ctrl+shift+v` yields the exact path without extra whitespace, the item disappears after disabling, and `in`/`out` keep working. `qa/lines-xvfb.sh` checks the lines stream: ordered lines without duplicates, a new reader without old history, `gap`+`update` on resize/clear/alternate screen, and slow-client resync without blocking the GUI. `qa/examples-xvfb.sh` runs the clients from `examples/` against a live session. `qa/mcp-xvfb.sh` runs the MCP server from `mcp/` against a live session: discovery, tab creation with enabled sockets, screen snapshot, `run_command`, `wait_for`, `tail_lines`, explicit `ctrl-c`, an unknown key, MCP stdio, and the absence of a KPlugin id warning. `qa/discovery-xvfb.sh` checks explicit labels end-to-end: three live tabs with different project/role/agent labels, MCP/CLI filtering (two same-agent tabs in different projects and an Astra tab), explicit duplicate ambiguity, re-enable with changed labels, and a Konsole restart with fresh labels and `instanceId`; it also exercises the metadata-only inventory/revalidate CLI with socket connections patched to fail and checks structured `animal`, absolute paths, labels and statuses. Python unit tests additionally cover deterministic root/child directory symlink swaps, `ELOOP`/`ENOTDIR` symlink classification, fd-relative metadata races, malformed instance-id lookup rejection and surrogate metadata/path JSON safety, missing-vs-inaccessible root errors, and FIFO/post-open-owner meta races. `qa/tui-submit-xvfb.sh` checks atomic text+submit against a fake TUI with bracketed paste on: one `submit:true` frame delivers the paste and Enter as one unit and submits whole, multiline and enter-only submits work, and a refused multiline submit (bracketed paste off) types nothing and presses no Enter. `qa/menu-toggle-xvfb.sh` checks the Plugins → Agent sockets toggle with a mouse-tracking TUI in front: the default action has no shortcut, the Plugins item checkmark follows the active split pane, toggling affects only the active session, a Configure-Shortcuts-style shortcut assigned in the local KXMLGUI rc works in two split panes and two windows, and runtime directories are created and removed normally. `qa/agent-icon-xvfb.sh` checks the tab icons: a plain process and a background job leave the tab alone, each of the seven supported agent process names shows its icon with the expected color, a Python interpreter wrapper `codex.js` and a foreground agent sharing the shell's process group with job control off (`set +m`) are recognized, switching profile re-applies the icon immediately, and exiting the agent restores the previous icon.

You need Xvfb, xdotool, xwininfo, xprop (Arch: `xorg-xprop`), socat, qdbus6, dbus-run-session, dbus-send, python3, vim, ImageMagick and tesseract with the `rus` and `eng` languages. The "Agent sockets" item is selected by text in the context or Plugins menu: the harness screenshots the menu, scales it up and finds the item with OCR, so the menu composition does not affect the choice. `QA_BUILD_DIR` is mandatory in plugin mode; the harness prints the path, mtime and SHA-256 of the loaded plugin and rejects a `.so` built before the latest commit under `src/`.

```sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/stock-konsole-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/repro-drag-close.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/readiness-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/command-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/copy-path-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/lines-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/examples-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/mcp-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/discovery-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/menu-toggle-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/agent-icon-xvfb.sh
bash qa/dbus-cleanup-check.sh
```

`QA_RUNS` defaults to 3. Every run gets its own Xvfb display, `dbus-run-session` and temporary `HOME`/`XDG_*_HOME`; the security-sensitive D-Bus API is enabled only in a temporary `konsolerc`. Finding the test service on the user bus makes a run fail.

The private D-Bus bus of every run uses a hermetic `session.conf` generated by `qa/dbus-cleanup.sh` (only an empty per-run service directory, so `ksecretd`, `xdg-desktop-portal-kde` and similar daemons cannot be D-Bus-activated inside a test at all), and `qa/run-xvfb.sh` launches each run under `setsid` and, after any outcome, terminates the run's process group plus every process still carrying the run's exact `DBUS_SESSION_BUS_ADDRESS`. `bash qa/dbus-cleanup-check.sh` verifies that nothing tied to the temporary bus survives a normal run or a simulated timeout (including a timeout whose `TERM` is ignored and the group is killed, where only the outer sweep can clean up). A `SIGKILL` delivered to `qa/run-xvfb.sh` itself cannot be trapped: the hermetic bus still prevents D-Bus-activated daemons in that case, but detached processes spawned by a scenario may survive it until they exit themselves. The `setsid --wait` wrapper needs util-linux 2.37 or newer.

The final summary reports the number of successful runs and the paths to logs and failure screenshots. Failure files are always kept; `QA_KEEP_TMP=1` also keeps the files of successful runs. The report directory is chosen automatically under `/tmp` or set through `QA_ARTIFACT_DIR`. For a control run without the plugin use `QA_MODE=stock qa/repro-drag-close.sh`.

A window created by detaching a tab opens with a hidden menu bar: `--show-menubar` applies only to the initial window. In such a window KHamburgerMenu adds the stock "Menu" item to the context menu after the plugin actions, so the position of the "Agent sockets" item depends on the window state. The item itself is visible and works in both windows; QA finds it by text, not by position.

## Rebuilding after a Konsole update

A Konsole update requires a rebuild. The plugin compiles against Konsole's private headers and links the versioned `libkonsoleprivate.so.<version>`/`libkonsoleapp.so.<version>`; ABI, symbols and the loader's version check all follow the installed Konsole. An old plugin is either refused by the loader (the version check described above) or, worse, loads against an incompatible library and crashes. There is no stable external ABI to rely on.

After updating Konsole, create a source cache for the new tag and record its SHA in this file:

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
