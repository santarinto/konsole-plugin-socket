# konsole-agent-mcp

[![PyPI](https://img.shields.io/pypi/v/konsole-agent-mcp?label=PyPI)](https://pypi.org/project/konsole-agent-mcp/)
[![PyPI downloads](https://img.shields.io/pypi/dm/konsole-agent-mcp?label=PyPI%20downloads)](https://pypi.org/project/konsole-agent-mcp/)
[![Python 3.11+](https://img.shields.io/pypi/pyversions/konsole-agent-mcp)](https://pypi.org/project/konsole-agent-mcp/)

MCP (stdio) server for Konsole Agent Sockets. Published on PyPI as
[`konsole-agent-mcp`](https://pypi.org/project/konsole-agent-mcp/). See
[docs/mcp.md](../docs/mcp.md) in the repository for tools and client
configuration; security notes are in the repository README.

## Install

The Konsole plugin is installed separately; this package contains only the MCP
server and the `konsole-agent-discover` CLI. Both console scripts
`konsole-agent-mcp` and `konsole-agent-discover` are installed by the package.

Requires Python 3.11 or newer.

Start it without a separate install with `uvx`:

```sh
uvx konsole-agent-mcp
```

Or install it with `pip` and run the console script:

```sh
pip install konsole-agent-mcp
konsole-agent-mcp
```

On systems with an externally managed Python (PEP 668), install into a virtual
environment instead:

```sh
python3 -m venv ~/.venvs/konsole-agent-mcp
~/.venvs/konsole-agent-mcp/bin/pip install konsole-agent-mcp
~/.venvs/konsole-agent-mcp/bin/konsole-agent-mcp
```

### Distribution notes

- **Arch Linux:** Python 3.11+ is the default `python` package. Install `uv` for
  `uvx` or `python-pip` for `pip` (`sudo pacman -S uv python python-pip`), or
  use a venv. `uv` is also available from https://docs.astral.sh/uv/.
- **Debian / Ubuntu:** install `python3`, `python3-pip` and `python3-venv`
  (`sudo apt install python3 python3-pip python3-venv`). Debian 12 and
  Ubuntu 24.04+ provide Python 3.11 or newer; using a venv avoids the
  externally-managed-environment error. Install `uv` separately if you want
  `uvx`.
- **Fedora:** install `python3` and `python3-pip` (`sudo dnf install python3
  python3-pip`); Fedora 40+ provides Python 3.11 or newer. Use a venv if pip
  refuses the system environment, and install `uv` separately for `uvx`.

### Local install from a checkout

The server also starts directly from the repository:

```sh
uv run --project mcp konsole-agent-mcp
```

For a standalone local install, build and install the package from `mcp/`:

```sh
python3 -m venv .venv-mcp
.venv-mcp/bin/pip install ./mcp
.venv-mcp/bin/konsole-agent-mcp
```

### MCP client configuration

With `uvx`:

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

With a `pip` install, use `"command": "konsole-agent-mcp"` and no arguments
(for a venv install, use the absolute path to
`~/.venvs/konsole-agent-mcp/bin/konsole-agent-mcp`).

### Building release archives

Maintainers build the wheel and source archive with:

```sh
uv build --project mcp
```

This writes `mcp/dist/konsole_agent_mcp-<version>-py3-none-any.whl` and
`mcp/dist/konsole_agent_mcp-<version>.tar.gz`. Uploading to PyPI is done by the
maintainer, for example with `uv publish mcp/dist/*` (or against TestPyPI with
`--publish-url https://test.pypi.org/legacy/`); the repository does not upload
packages automatically.
