# Arch Linux

`konsole-plugin-socket` links Konsole's private libraries. The package depends
on `konsole=<exact version>` and only works with the Konsole it was built
against. After a Konsole upgrade, install a package built for the new version.

The Python MCP server in `mcp/` is not in this package. Install that tool from
a git checkout with `uv`; see the README.

## AUR

When the package is in the AUR:

```sh
yay -S konsole-plugin-socket
```

`paru -S konsole-plugin-socket` does the same. The PKGBUILD downloads the
GitHub release tarball and the matching Konsole sources, then builds them.

## Release file

A GitHub release can include
`konsole-plugin-socket-<version>-<pkgrel>-x86_64.pkg.tar.zst`. Install that
file without building:

```sh
sudo pacman -U konsole-plugin-socket-1.1.0-1-x86_64.pkg.tar.zst
```

`pacman` refuses the file when its `konsole=` dependency does not match the
installed Konsole. Check with `pacman -Q konsole` before installing.
