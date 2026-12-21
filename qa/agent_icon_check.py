#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Small screenshot checks for the agent tab icon QA."""

import subprocess
import sys


def load_region(png, x, y, width, height):
    raw = subprocess.check_output(
        ["convert", png, "-crop", f"{width}x{height}+{x}+{y}", "+repage", "ppm:-"]
    )
    tokens = []
    index = 0
    while len(tokens) < 4:
        while index < len(raw) and raw[index] in b" \t\r\n":
            index += 1
        if index < len(raw) and raw[index : index + 1] == b"#":
            while index < len(raw) and raw[index : index + 1] != b"\n":
                index += 1
            continue
        start = index
        while index < len(raw) and raw[index] not in b" \t\r\n":
            index += 1
        if start == index:
            raise SystemExit("bad PPM header")
        tokens.append(raw[start:index])
    if tokens[0] != b"P6":
        raise SystemExit("expected binary PPM")
    pixels = raw[index + 1 :]
    expected = int(tokens[1]) * int(tokens[2]) * 3
    if len(pixels) < expected:
        raise SystemExit("short PPM data")
    return pixels[:expected]


def diff_count(a, b, threshold):
    count = 0
    for i in range(0, len(a), 3):
        delta = abs(a[i] - b[i]) + abs(a[i + 1] - b[i + 1]) + abs(a[i + 2] - b[i + 2])
        if delta > threshold:
            count += 1
    return count


def color_count(data, hex_color, tolerance):
    hex_color = hex_color.lstrip("#")
    target = tuple(int(hex_color[i : i + 2], 16) for i in (0, 2, 4))
    count = 0
    for i in range(0, len(data), 3):
        if (
            abs(data[i] - target[0]) <= tolerance
            and abs(data[i + 1] - target[1]) <= tolerance
            and abs(data[i + 2] - target[2]) <= tolerance
        ):
            count += 1
    return count


def main():
    if len(sys.argv) < 2:
        raise SystemExit("usage: agent_icon_check.py diff|color ...")
    mode = sys.argv[1]
    if mode == "diff":
        a, b, x, y, w, h, threshold = sys.argv[2:9]
        first = load_region(a, int(x), int(y), int(w), int(h))
        second = load_region(b, int(x), int(y), int(w), int(h))
        print(diff_count(first, second, int(threshold)))
    elif mode == "color":
        png, x, y, w, h, color, tolerance = sys.argv[2:9]
        data = load_region(png, int(x), int(y), int(w), int(h))
        print(color_count(data, color, int(tolerance)))
    else:
        raise SystemExit(f"unknown mode: {mode}")


if __name__ == "__main__":
    main()
