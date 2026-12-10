#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
"""Decode a raw RGB565 slice of /dev/fb0 into a PNG the human can check.

Why a decoder at all: "the daemon is running" and "there is a line on the panel"
are different claims. This turns the bytes the panel actually holds into an
image, so the second claim is evidence instead of a log line.

Stdlib only — the PNG is written by hand with zlib, so this runs anywhere python3
does, including a machine with no pillow.

    dd if=/dev/fb0 of=/data/eyespy/fb_bottom.raw bs=16384 skip=1 count=1
    ./scripts/fb_show.py build/fb_bottom.raw [--width 128] [--scale 4]
"""
import argparse
import struct
import sys
import zlib

BLACK_ONLY = "all-black"


def rgb565_to_rgb(lo: int, hi: int) -> tuple[int, int, int]:
    """RGB565 little-endian: /dev/fb0 stores the low byte first on this panel."""
    v = (hi << 8) | lo
    r = (v >> 11) & 0x1F
    g = (v >> 5) & 0x3F
    b = v & 0x1F
    # Replicate the high bits into the low ones so 5-bit 31 maps to 255, not 248.
    return (r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2)


def write_png(path: str, rows: list[list[tuple[int, int, int]]]) -> None:
    height = len(rows)
    width = len(rows[0]) if height else 0
    raw = bytearray()
    for row in rows:
        raw.append(0)  # filter type 0 (None)
        for r, g, b in row:
            raw += bytes((r, g, b))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as fh:
        fh.write(png)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("raw")
    ap.add_argument("--width", type=int, default=128)
    ap.add_argument("--out", default=None)
    ap.add_argument("--scale", type=int, default=1, help="integer upscale for the PNG")
    args = ap.parse_args()

    try:
        with open(args.raw, "rb") as fh:
            data = fh.read()
    except OSError as exc:
        print(f"fb_show: {exc}", file=sys.stderr)
        return 1

    row_bytes = args.width * 2
    if len(data) < row_bytes:
        print(f"fb_show: {len(data)} bytes is less than one {args.width}px row",
              file=sys.stderr)
        return 1
    height = len(data) // row_bytes

    rows: list[list[tuple[int, int, int]]] = []
    for y in range(height):
        base = y * row_bytes
        rows.append([rgb565_to_rgb(data[base + x * 2], data[base + x * 2 + 1])
                     for x in range(args.width)])

    colours: dict[tuple[int, int, int], int] = {}
    for row in rows:
        for px in row:
            colours[px] = colours.get(px, 0) + 1
    total = args.width * height
    non_black = sum(n for c, n in colours.items() if c != (0, 0, 0))

    print(f"fb_show: {args.raw} -> {args.width}x{height}, {len(data)} bytes")
    print(f"fb_show: {'EMPTY (all black)' if non_black == 0 else f'{non_black} lit pixels'}"
          f" = {100.0 * non_black / total:.1f}% of the slice")
    for colour, count in sorted(colours.items(), key=lambda kv: -kv[1])[:6]:
        print(f"  rgb{colour}  {count:6d} px")

    # A coarse text view: the bottom half is what a person standing at the device
    # sees, so print it the way it reads — wide, top to bottom.
    print("fb_show: preview ('#' lit, '.' black)")
    step_y = max(1, height // 32)
    step_x = max(1, args.width // 64)
    for y in range(0, height, step_y):
        line = "".join("#" if rows[y][x] != (0, 0, 0) else "." for x in range(0, args.width, step_x))
        print("  " + line)

    if args.scale > 1:
        rows = [[px for px in row for _ in range(args.scale)] for row in rows
                for _ in range(args.scale)]

    out = args.out or (args.raw.rsplit(".", 1)[0] + ".png")
    write_png(out, rows)
    print(f"fb_show: wrote {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
