# Agent notes

Konsole Agent Sockets is an external Konsole plugin written in C++20 and Qt 6. It
uses only the stock `IKonsolePlugin` API and must keep working with an unpatched
Konsole installation.

## Build and test

- Unit tests (no Konsole needed):

  ```sh
  cmake -S . -B build-tests -G Ninja -DBUILD_PLUGIN=OFF -DBUILD_TESTING=ON
  cmake --build build-tests
  ctest --test-dir build-tests --output-on-failure
  ```

- The plugin needs a Konsole source tree of the same version as the installed
  Konsole and its versioned libraries; see README for the source cache setup.
- Xvfb QA scenarios live in `qa/`. `QA_BUILD_DIR` is mandatory in plugin mode and
  must point at a build newer than the last `src/` commit. Each run uses its own
  Xvfb display, D-Bus session and temporary HOME/XDG directories; never start a
  test service on the user bus.

## Behaviour to preserve

- `out` starts with a `snapshot` carrying `seq`/`epoch` and then sends full
  `update` frames with `buffer`.
- Updates are coalesced at 50 ms, deduplicated by full state, one active and one
  pending frame per client, socket writes in 64 KiB chunks.
- A slow client must never block the GUI, input or other clients.
- GUI-close split, persistent detach, background tab, inactive/minimized window,
  A/B isolation and the 500 ms quiet check are mandatory regression scenarios.

## Repository hygiene

- Do not commit build directories, crash dumps, core files, logs or generated
  artifacts; `build-*/` is ignored.
- Investigations (notes, probes, scripts, screenshots) live in `research/` at
  the repository root. That directory is gitignored and must not be committed.
- Keep user-facing messages in English.
