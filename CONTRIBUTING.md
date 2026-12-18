<!-- SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com> -->
<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Contributing

Thanks for improving Konsole Agent Sockets. Bug reports, documentation fixes,
tests and code changes are welcome.

## Repository layout

- `src/` - the Konsole plugin (C++20, Qt 6, KF6).
- `tests/` - Qt Test unit tests for the protocol pieces and the runtime helpers.
- `mcp/` - the Python MCP server and its pytest suite.
- `qa/` - Xvfb scenarios against a live Konsole.
- `docs/` - the agent quickstart, protocol/MCP/build reference, install notes,
  screenshots and the logo.
- `examples/` - minimal Python and socat clients.

## Building the plugin

The plugin compiles against Konsole's private headers and versioned libraries,
so you need a Konsole source tree of the same version as the installed Konsole
(see [docs/build.md](docs/build.md) for the source cache setup).

```sh
cmake -S . -B build -G Ninja \
    -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
```

## Unit tests

C++ tests do not need Konsole, only Qt 6 Core/Test:

```sh
cmake -S . -B build-tests -G Ninja -DBUILD_PLUGIN=OFF -DBUILD_TESTING=ON
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

MCP tests need Python 3.11+ and `uv`:

```sh
uv sync --project mcp
uv run --project mcp pytest -q
```

The Xvfb QA scenarios are described in [docs/build.md](docs/build.md). They need a built plugin and
`QA_BUILD_DIR`; run the smallest scenario that covers your change.

## Code style

- C++20, Qt/KF naming and the existing file structure. Keep changes small and
  consistent with the surrounding code.
- Python 3.11+, standard library where possible, type hints on public functions.
- User-facing messages and documentation are in English; `readme_ru.md` mirrors
  the English README.
- Every new source, test, QA or configuration file starts with the SPDX headers
  used in this repository:
  `SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>` and
  `SPDX-License-Identifier: GPL-2.0-or-later`.

## Commits

- One logical change per commit.
- Imperative subject line, up to about 72 characters: `Add multiline paste`,
  `Fix stale session directories`.
- The body explains why and how the change was tested; reference the tracker
  code (`KPLS-27`) when there is one.
- Do not commit build directories, logs, crash dumps or generated artifacts.

## Pull requests

- Open a PR against `main` and fill in the PR template.
- Describe the problem, the solution, and the tests you ran
  (`ctest`, `pytest`, Xvfb QA).
- Link the issue when one exists.
- Keep unrelated refactors out of the PR.

## Security

Do not report vulnerabilities in a public issue. See [SECURITY.md](SECURITY.md).

## License

By contributing you agree that your changes are licensed under
GPL-2.0-or-later, the license of this project.
