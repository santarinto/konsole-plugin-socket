# Arch Linux

`konsole-plugin-socket` links Konsole's private libraries. The package depends
on `konsole=<exact version>` and only works with the Konsole it was built
against. After a Konsole upgrade, install a package built for the new version.

The Python MCP server in `mcp/` is not in this package. Install it from PyPI
with `uvx konsole-agent-mcp` or `pip install konsole-agent-mcp`; see
[MCP server](mcp.md).

## GitHub release package

Each GitHub release attaches a prebuilt package built against the Konsole
version in the release workflow. Download the `pkg.tar.zst` from the
[releases page](https://github.com/santarinto/konsole-plugin-socket/releases),
then install it without building:

```sh
sudo pacman -U konsole-plugin-socket-1.2.0-1-x86_64.pkg.tar.zst
```

`pacman` refuses the file when its `konsole=` dependency does not match the
installed Konsole. Check with `pacman -Q konsole` before installing. If your
Konsole version differs, rebuild the package locally as described below.

## Build from PKGBUILD

The repository contains `packaging/arch/PKGBUILD` and `.SRCINFO`. Build and
install it locally:

```sh
git clone https://github.com/santarinto/konsole-plugin-socket.git
cd konsole-plugin-socket/packaging/arch
makepkg -si
```

To repin the package to another release tag or to your installed Konsole
version, run:

```sh
bash packaging/arch/pin-release.sh 1.2.0
cd packaging/arch
makepkg --printsrcinfo > .SRCINFO
makepkg -si
```

## AUR

The AUR package `konsole-plugin-socket` is not published yet: new account
registration on the AUR is temporarily closed (see the
[AUR registration page](https://aur.archlinux.org/register)). The prepared
`PKGBUILD` and `.SRCINFO` in `packaging/arch` are ready to push once
registration reopens. After publication, install it with:

```sh
yay -S konsole-plugin-socket
```

`paru -S konsole-plugin-socket` does the same. The PKGBUILD downloads the
GitHub release tarball and the matching Konsole sources, then builds them.
