#!/bin/bash
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
# Rewrite packaging/arch/PKGBUILD for one GitHub release and the Konsole
# package installed in this environment. Does not build or install.

set -euo pipefail

cd -- "$(dirname -- "$0")"

tag=${1:?usage: pin-release.sh <tag>}
# Release tags are 1.2.3, with no v prefix. pkgver and the GitHub archive
# directory are that same string. A v prefix would extract
# konsole-plugin-socket-v1.2.3 and miss konsole-plugin-socket-${pkgver}.
if [[ ! $tag =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "tag must look like 1.2.3, got: ${tag}" >&2
    exit 1
fi
pkgver=$tag

full=$(pacman -Q konsole | awk '{print $2}')
if [[ ! $full =~ ^[0-9]+\.[0-9]+\.[0-9]+-[0-9]+$ ]]; then
    echo "unexpected konsole package version: ${full}" >&2
    exit 1
fi
konsole_ver=${full%-*}
konsole_rel=${full##*-}

tmpdir=$(mktemp -d)
trap 'rm -rf "$tmpdir"' EXIT
curl -fsSL -o "$tmpdir/plugin.tar.gz" -L \
    "https://github.com/santarinto/konsole-plugin-socket/archive/refs/tags/${pkgver}.tar.gz"
curl -fsSL -o "$tmpdir/konsole.tar.gz" -L \
    "https://invent.kde.org/utilities/konsole/-/archive/v${konsole_ver}/konsole-v${konsole_ver}.tar.gz"
plugin_sha=$(sha256sum "$tmpdir/plugin.tar.gz" | awk '{print $1}')
konsole_sha=$(sha256sum "$tmpdir/konsole.tar.gz" | awk '{print $1}')

tmp=$(mktemp)
awk \
    -v pkgver="$pkgver" \
    -v konsole_ver="$konsole_ver" \
    -v konsole_rel="$konsole_rel" \
    -v plugin_sha="$plugin_sha" \
    -v konsole_sha="$konsole_sha" '
    /^pkgver=/ { print "pkgver=" pkgver; next }
    /^_konsole_ver=/ { print "_konsole_ver=" konsole_ver; next }
    /^_konsole_pkgrel=/ { print "_konsole_pkgrel=" konsole_rel; next }
    /^_plugin_sha256=/ { print "_plugin_sha256=" plugin_sha; next }
    /^_konsole_sha256=/ { print "_konsole_sha256=" konsole_sha; next }
    { print }
' PKGBUILD > "$tmp"
mv "$tmp" PKGBUILD
echo "pinned pkgver=${pkgver} konsole=${konsole_ver}-${konsole_rel}"
