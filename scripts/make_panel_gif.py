#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
"""Turn dumped panel frames into the animated GIF in the README.

The frames come from the daemon itself — `--virtual-panel --dump-frames DIR` runs the
real compositor with no device attached — and this script only packs them. That
ordering is the point: a demo cannot drift away from what the product draws, because
there is no second renderer to drift from. It also means nothing captured off a live
panel has to be anonymised afterwards; every address in the animation comes from
`test/fixtures/`, which is synthetic.

Stdlib only, like the rest of `scripts/`: the GIF89a container and its LZW stream are
written by hand (the same reasoning as fb_show.py's PNG), so `make demo` works on a
machine with no pillow.

    ./scripts/make_panel_gif.py --frames build/demo --out docs/img/panel-demo.gif
    ./scripts/make_panel_gif.py --stats docs/img/panel-demo.gif
    ./scripts/make_panel_gif.py --selftest          # wired into `make check`
"""
import argparse
import glob
import os
import struct
import sys

PANEL_W = 128
PANEL_H = 64          # the bottom half of a 128x128 panel
FRAME_BYTES = PANEL_W * PANEL_H * 2


def rgb565_to_rgb(lo: int, hi: int) -> tuple[int, int, int]:
    """RGB565 little-endian, the packing /dev/fb0 stores and fb_show.py decodes."""
    v = (hi << 8) | lo
    r = (v >> 11) & 0x1F
    g = (v >> 5) & 0x3F
    b = v & 0x1F
    return (r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2)


def load_frames(directory: str) -> list[list[tuple[int, int, int]]]:
    """Read frame_NNN.raw in order. A flat list of pixels per frame, row-major."""
    paths = sorted(glob.glob(os.path.join(directory, "frame_*.raw")))
    if not paths:
        raise SystemExit(f"no frame_*.raw in {directory}")
    frames = []
    for path in paths:
        with open(path, "rb") as fp:
            raw = fp.read()
        if len(raw) != FRAME_BYTES:
            raise SystemExit(f"{path}: {len(raw)} bytes, expected {FRAME_BYTES}")
        frames.append([rgb565_to_rgb(raw[i], raw[i + 1]) for i in range(0, len(raw), 2)])
    return frames


def make_332_palette() -> list[tuple[int, int, int]]:
    """Fallback palette: 3 bits red, 3 green, 2 blue (256 entries)."""
    out = []
    for r in range(8):
        for g in range(8):
            for b in range(4):
                out.append((r * 255 // 7, g * 255 // 7, b * 255 // 3))
    return out


def build_palette(frames: list[list[tuple[int, int, int]]]):
    """Exact palette when the frames have <=256 colours, 3-3-2 when they do not.

    The panel draws a handful of flat colours plus a small scaled logo, so the exact
    path is the normal one; the fallback exists so a photographic splash cannot make
    this fail (or, worse, silently drop colours).
    """
    seen: dict[tuple[int, int, int], None] = {}
    for frame in frames:
        for px in frame:
            if px not in seen:
                seen[px] = None
                if len(seen) > 256:
                    return make_332_palette(), True
    return list(seen), False


def index_frames(frames, palette, quantized):
    """Map colours to palette indices, exactly or through the 3-3-2 grid."""
    table = {c: i for i, c in enumerate(palette)}
    if not quantized:
        return [[table[px] for px in frame] for frame in frames]
    out = []
    for frame in frames:
        row = []
        for (r, g, b) in frame:
            key = (r >> 5 << 5, g >> 5 << 5, b >> 6 << 6)
            row.append(table.get(key, 0))
        out.append(row)
    return out


def lzw_encode(indices: list[int], min_code_size: int) -> bytes:
    """GIF LZW: a literal stream with periodic clear codes.

    Deliberately not the dictionary encoder. Emitting every pixel as a literal and
    clearing the table before it can grow past the current code width keeps the decoder
    in lockstep with no dictionary to maintain in either direction — which is the whole
    budget this script should spend on LZW. It costs about 1.13 bytes per pixel; the
    frames are 8 KB of flat colour each, so the GIF still comes out far smaller than
    the raw dumps it was built from.
    """
    clear = 1 << min_code_size
    end = clear + 1
    width = min_code_size + 1
    # The decoder adds one entry per code after the first following a clear, so the
    # table would exceed 2**width entries after this many; stay well under it.
    period = max(1, (1 << width) - (clear + 2) - 2)

    out = bytearray()
    acc = 0
    bits = 0

    def put(code: int) -> None:
        nonlocal acc, bits
        acc |= code << bits
        bits += width
        while bits >= 8:
            out.append(acc & 0xFF)
            acc >>= 8
            bits -= 8

    put(clear)
    since_clear = 0
    for idx in indices:
        # Clear *before* the code that would overflow the table, never after the last
        # pixel: a trailing clear leaves codes the decoder has no use for, and PIL
        # rejects a file whose image data outlives the pixels it produced (it calls
        # that "truncated"). Only the selftest's own decoder was forgiving enough to
        # miss this, which is why the selftest now prints a file PIL must also accept.
        if since_clear >= period:
            put(clear)
            since_clear = 0
        put(idx)
        since_clear += 1
    put(end)
    if bits:
        out.append(acc & 0xFF)
    return bytes(out)


def blockify(data: bytes) -> bytes:
    """GIF image data: <=255-byte sub-blocks, terminated by a zero length."""
    out = bytearray()
    for i in range(0, len(data), 255):
        chunk = data[i:i + 255]
        out.append(len(chunk))
        out += chunk
    out.append(0)
    return bytes(out)


def write_gif(path: str, indexed, palette, delays_cs) -> None:
    """GIF89a, global colour table, infinite loop, one frame per delay."""
    count = len(palette)
    size_code = max(0, (count - 1).bit_length() - 1)
    if (1 << (size_code + 1)) < count:
        size_code += 1
    gct_entries = 1 << (size_code + 1)
    min_code_size = max(2, size_code + 1)

    out = bytearray(b"GIF89a")
    out += struct.pack("<HH", PANEL_W, PANEL_H)
    out.append(0x80 | 0x70 | size_code)  # global table, 8-bit colour resolution
    out += bytes([0, 0])                 # background index, pixel aspect ratio

    table = bytearray()
    for i in range(gct_entries):
        r, g, b = palette[i] if i < count else (0, 0, 0)
        table += bytes([r, g, b])
    out += table

    # Netscape extension: loop forever. The animation is a state cycle, not a video.
    out += b"\x21\xff\x0bNETSCAPE2.0\x03\x01" + struct.pack("<H", 0) + b"\x00"

    for frame, delay in zip(indexed, delays_cs):
        # A frame that is not exactly one panel would produce a stream shorter than the
        # image descriptor claims, which every decoder reports as a truncated file.
        # Worth an explicit failure here rather than a mystery in a viewer.
        if len(frame) != PANEL_W * PANEL_H:
            raise SystemExit(f"frame of {len(frame)} px is not {PANEL_W}x{PANEL_H}")
        # Graphic control: disposal 1 (leave in place), delay in hundredths.
        out += b"\x21\xf9\x04" + bytes([0x04]) + struct.pack("<H", delay) + b"\x00\x00"
        out += b"\x2c" + struct.pack("<HHHH", 0, 0, PANEL_W, PANEL_H) + b"\x00"
        out.append(min_code_size)
        out += blockify(lzw_encode(frame, min_code_size))

    out += b"\x3b"
    with open(path, "wb") as fp:
        fp.write(out)


def read_gif(path: str):
    """Minimal GIF reader: exactly what the selftest and --stats need.

    It exists so the encoder is checked by decoding what it produced rather than by
    trusting it, and so `--stats` can report what a committed GIF actually contains
    (which is how the animation in the README is verified to be the frames we drew).
    """
    with open(path, "rb") as fp:
        data = fp.read()
    if data[:6] not in (b"GIF89a", b"GIF87a"):
        raise SystemExit(f"{path}: not a GIF")
    w, h = struct.unpack("<HH", data[6:10])
    packed = data[10]
    pos = 13
    palette = []
    if packed & 0x80:
        n = 1 << ((packed & 0x07) + 1)
        for i in range(n):
            r, g, b = data[pos + 3 * i: pos + 3 * i + 3]
            palette.append((r, g, b))
        pos += 3 * n

    frames, delays = [], []
    while pos < len(data):
        tag = data[pos]
        pos += 1
        if tag == 0x3B:  # trailer
            break
        if tag == 0x21:  # extension
            label = data[pos]
            pos += 1
            if label == 0xF9:
                size = data[pos]
                delay = struct.unpack("<H", data[pos + 2: pos + 4])[0]
                delays.append(delay)
                pos += size + 1
            while pos < len(data) and data[pos]:
                pos += data[pos] + 1
            pos += 1
            continue
        if tag == 0x2C:  # image descriptor
            pos += 9
            min_code_size = data[pos]
            pos += 1
            payload = bytearray()
            while pos < len(data) and data[pos]:
                size = data[pos]
                payload += data[pos + 1: pos + 1 + size]
                pos += size + 1
            pos += 1
            frames.append(lzw_decode(bytes(payload), min_code_size))
            continue
        raise SystemExit(f"{path}: unexpected block 0x{tag:02x} at {pos - 1}")
    return w, h, palette, frames, delays


def lzw_decode(payload: bytes, min_code_size: int) -> list[int]:
    clear = 1 << min_code_size
    end = clear + 1
    table = [[i] for i in range(clear)] + [[], []]
    width = min_code_size + 1

    out: list[int] = []
    acc = 0
    bits = 0
    pos = 0
    prev = None

    def next_code():
        nonlocal acc, bits, pos
        while bits < width:
            if pos >= len(payload):
                return None
            acc |= payload[pos] << bits
            bits += 8
            pos += 1
        code = acc & ((1 << width) - 1)
        acc >>= width
        bits -= width
        return code

    while True:
        code = next_code()
        if code is None:
            break
        if code == clear:
            table = [[i] for i in range(clear)] + [[], []]
            width = min_code_size + 1
            prev = None
            continue
        if code == end:
            break
        if code < len(table):
            entry = table[code]
        elif prev is not None:
            entry = prev + [prev[0]]
        else:
            raise SystemExit("corrupt LZW stream")
        out += entry
        if prev is not None:
            table.append(prev + [entry[0]])
            if len(table) == (1 << width) and width < 12:
                width += 1
        prev = entry
    return out


def stats(path: str) -> int:
    """Report what a GIF actually holds: geometry, frame count, colours per frame."""
    w, h, palette, frames, delays = read_gif(path)
    print(f"{os.path.basename(path)}: {w}x{h}, {len(frames)} frame(s), "
          f"{len(palette)} palette entries, {os.path.getsize(path)} bytes")
    for i, (frame, delay) in enumerate(zip(frames, delays)):
        counts: dict[int, int] = {}
        for idx in frame:
            counts[idx] = counts.get(idx, 0) + 1
        top = sorted(counts.items(), key=lambda kv: -kv[1])[:4]
        lit = sum(counts.values())
        desc = "  ".join(f"rgb{palette[idx]} {n}px" for idx, n in top)
        print(f"  frame {i}: {len(counts)} colours, {lit} px, {delay * 10} ms  {desc}")
    return 0


def selftest() -> int:
    """`make check` gate: the encoder must survive its own decoder."""
    checks = 0
    failed = 0

    def check(cond, label):
        nonlocal checks, failed
        checks += 1
        if not cond:
            failed += 1
            print(f"FAIL  {label}")

    # Two frames of flat bands: what the panel actually produces, nothing exotic.
    frames = []
    for band in ((0, 255, 0), (255, 0, 0)):
        frame = [band] * (PANEL_W * 20) + [(0, 0, 0)] * (PANEL_W * (PANEL_H - 20))
        frames.append(frame)
    palette, quantized = build_palette(frames)
    check(not quantized, "gif: flat panel colours fit an exact palette")
    check(len(palette) <= 256, "gif: palette fits in 8 bits")
    indexed = index_frames(frames, palette, quantized)

    path = "/tmp/oe_panel_gif_selftest.gif"
    write_gif(path, indexed, palette, [150, 40])

    with open(path, "rb") as fp:
        head = fp.read(6)
    check(head == b"GIF89a", "gif: writes a GIF89a header")
    raw_bytes = len(frames) * PANEL_W * PANEL_H * 2
    check(os.path.getsize(path) < raw_bytes,
          "gif: the file is smaller than the frames it holds")

    w, h, got_palette, got_frames, delays = read_gif(path)
    check((w, h) == (PANEL_W, PANEL_H), "gif: 128x64 geometry round-trips")
    check(len(got_frames) == 2, "gif: both frames round-trip")
    check(delays == [150, 40], "gif: per-frame delays round-trip")
    check(all(len(f) == PANEL_W * PANEL_H for f in got_frames),
          "gif: every decoded frame is a full panel")
    check(got_frames[0] == indexed[0], "gif: frame 0 decodes to the pixels encoded")
    check(got_frames[1] == indexed[1], "gif: frame 1 decodes to the pixels encoded")
    check(got_palette[got_frames[0][0]] == (0, 255, 0),
          "gif: the first pixel is still CLEAR green")
    check(got_palette[got_frames[1][0]] == (255, 0, 0),
          "gif: the second frame's band is still ALERT red")

    # More colours than a GIF can hold: the 3-3-2 fallback must keep every pixel
    # addressable instead of failing, or a photographic splash breaks `make demo`.
    big_frame = [((i % 64) * 4, ((i // 64) % 64) * 4, ((i // 4096) % 2) * 255)
                 for i in range(PANEL_W * PANEL_H)]
    big = [big_frame, big_frame]
    palette2, quantized2 = build_palette(big)
    check(quantized2, "gif: >256 colours takes the 3-3-2 path")
    check(len(palette2) == 256, "gif: the fallback palette is a full 256 entries")
    indexed2 = index_frames(big, palette2, quantized2)
    write_gif(path, indexed2, palette2, [100, 100])
    check(read_gif(path)[3] == indexed2, "gif: quantised frames still round-trip")

    label = "passed" if failed == 0 else "FAILED"
    print(f"make_panel_gif selftest: {checks} checks {label}")
    return 0 if failed == 0 else 1


def manifest(directory: str, out_path: str) -> int:
    """Fingerprint the frames the renderer produced.

    CI gates on this rather than on the PNG bytes: a PNG's compression comes from the
    local zlib, which may differ between a laptop and a runner, while the raw frames are
    the renderer's actual output. Gating the input catches a renderer change and cannot
    fail over a compressor's opinion.
    """
    import hashlib

    paths = sorted(glob.glob(os.path.join(directory, "frame_*.raw")))
    if not paths:
        raise SystemExit(f"no frame_*.raw in {directory}")
    lines = []
    for path in paths:
        with open(path, "rb") as fp:
            digest = hashlib.sha256(fp.read()).hexdigest()
        lines.append(f"{digest}  {os.path.basename(path)}")
    with open(out_path, "w", encoding="utf-8") as fp:
        fp.write("\n".join(lines) + "\n")
    print(f"{out_path}: {len(lines)} frame hash(es)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="panel frames -> README animation")
    ap.add_argument("--frames", help="directory of frame_NNN.raw from --dump-frames")
    ap.add_argument("--out", help="output .gif")
    ap.add_argument("--delays", default="150,50,50,50",
                    help="comma-separated per-frame delay in 1/100 s (default 150,50,50,50)")
    ap.add_argument("--manifest", metavar="DIR",
                    help="hash DIR/frame_*.raw into --out instead of writing a GIF")
    ap.add_argument("--stats", help="print what a GIF contains and exit")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if args.stats:
        return stats(args.stats)
    if args.manifest:
        if not args.out:
            ap.error("--manifest needs --out FILE")
        return manifest(args.manifest, args.out)
    if not args.frames or not args.out:
        ap.error("--frames DIR and --out FILE are required")

    frames = load_frames(args.frames)
    delays = [int(x) for x in args.delays.split(",")]
    if len(delays) != len(frames):
        raise SystemExit(f"{len(frames)} frames but {len(delays)} delays")
    palette, quantized = build_palette(frames)
    write_gif(args.out, index_frames(frames, palette, quantized), palette, delays)
    print(f"{args.out}: {len(frames)} frames, {len(palette)} colours"
          f"{' (3-3-2 quantised)' if quantized else ''}, {os.path.getsize(args.out)} bytes")
    return stats(args.out)


if __name__ == "__main__":
    sys.exit(main())
