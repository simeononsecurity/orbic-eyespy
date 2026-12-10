#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
"""Convert a PNG into the RGB565 blob the daemon paints as its boot screen.

Why a converter instead of a decoder in the daemon: the static ARM build has no
zlib and no libpng, and pulling either in for a splash screen would cost more
binary than the feature is worth. RayHunter solves the same problem by baking
its images into the binary with `include_dir!`, which makes changing the boot
screen a rebuild and a reflash. Converting on the host and staging one small
file keeps "change your logo" a file copy.

Format (little-endian, no padding, no compression):

    magic  "OEI1"           4 bytes
    width  uint16           1..4096
    height uint16           1..4096
    pixels uint16[width*h]  RGB565, row-major, top-down

Only the PNG subset worth supporting is accepted: bit depth 8, no interlacing,
colour types 0/2/3/4/6. Anything else is rejected loudly rather than guessed at
— a silently black splash is worse than a failed conversion.

    ./scripts/img2rgb565.py logo.png --fit 64x64 --trim --out build/splash.raw
    ./scripts/img2rgb565.py --selftest     # part of `make check`
"""

import argparse
import struct
import sys
import zlib

MAGIC = b"OEI1"
MAX_DIM = 4096


class PngError(Exception):
    """The file is not a PNG this tool can convert."""


def _chunks(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise PngError("not a PNG (bad signature)")
    pos = 8
    while pos + 8 <= len(data):
        (length,) = struct.unpack(">I", data[pos : pos + 4])
        ctype = data[pos + 4 : pos + 8]
        body = data[pos + 8 : pos + 8 + length]
        if len(body) != length:
            raise PngError("truncated %s chunk" % ctype.decode("latin-1"))
        yield ctype, body
        pos += 12 + length


def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def _unfilter(raw, width, height, bpp):
    """Undo the per-scanline filters. Returns a bytearray of packed scanlines."""
    stride = width * bpp
    out = bytearray(stride * height)
    prev = bytearray(stride)
    pos = 0
    for y in range(height):
        if pos >= len(raw):
            raise PngError("image data shorter than the header claims")
        ftype = raw[pos]
        pos += 1
        line = bytearray(raw[pos : pos + stride])
        if len(line) != stride:
            raise PngError("truncated scanline %d" % y)
        pos += stride
        if ftype == 1:
            for x in range(bpp, stride):
                line[x] = (line[x] + line[x - bpp]) & 0xFF
        elif ftype == 2:
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 0xFF
        elif ftype == 3:
            for x in range(stride):
                left = line[x - bpp] if x >= bpp else 0
                line[x] = (line[x] + ((left + prev[x]) >> 1)) & 0xFF
        elif ftype == 4:
            for x in range(stride):
                left = line[x - bpp] if x >= bpp else 0
                upleft = prev[x - bpp] if x >= bpp else 0
                line[x] = (line[x] + _paeth(left, prev[x], upleft)) & 0xFF
        elif ftype != 0:
            raise PngError("unknown filter type %d on row %d" % (ftype, y))
        out[y * stride : (y + 1) * stride] = line
        prev = line
    return out


def decode_png(path):
    """Return (width, height, pixels) with pixels as a flat list of RGBA tuples."""
    with open(path, "rb") as fp:
        data = fp.read()

    width = height = depth = ctype = interlace = None
    palette = b""
    trns = b""
    idat = bytearray()
    for name, body in _chunks(data):
        if name == b"IHDR":
            width, height, depth, ctype, _comp, _filt, interlace = struct.unpack(
                ">IIBBBBB", body
            )
        elif name == b"PLTE":
            palette = body
        elif name == b"tRNS":
            trns = body
        elif name == b"IDAT":
            idat += body
        elif name == b"IEND":
            break

    if width is None:
        raise PngError("no IHDR chunk")
    if depth != 8:
        raise PngError("bit depth %d is not supported (8 only)" % depth)
    if interlace != 0:
        raise PngError("interlaced PNGs are not supported")
    if ctype not in (0, 2, 3, 4, 6):
        raise PngError("colour type %d is not supported" % ctype)
    if ctype == 3 and not palette:
        raise PngError("palette image without a PLTE chunk")
    if width < 1 or height < 1 or width > MAX_DIM or height > MAX_DIM:
        raise PngError("refusing %dx%d" % (width, height))

    bpp = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    raw = zlib.decompress(bytes(idat))
    rows = _unfilter(raw, width, height, bpp)

    alpha_by_index = list(trns) if ctype == 3 and trns else []
    # tRNS for colour types 0 and 2 is a single transparent sample.
    trns_sample = None
    if trns and ctype in (0, 2):
        if ctype == 0 and len(trns) >= 2:
            trns_sample = (struct.unpack(">H", trns[:2])[0],) * 3
        elif ctype == 2 and len(trns) >= 6:
            trns_sample = struct.unpack(">HHH", trns[:6])

    pixels = []
    for y in range(height):
        base = y * width * bpp
        for x in range(width):
            o = base + x * bpp
            if ctype == 0:
                v = rows[o]
                a = 254 if trns_sample and (v, v, v) == trns_sample else 255
                pixels.append((v, v, v, a))
            elif ctype == 2:
                r, g, b = rows[o], rows[o + 1], rows[o + 2]
                a = 254 if trns_sample and (r, g, b) == trns_sample else 255
                pixels.append((r, g, b, a))
            elif ctype == 3:
                idx = rows[o]
                p = idx * 3
                if p + 2 >= len(palette):
                    raise PngError("palette index %d out of range" % idx)
                r, g, b = palette[p], palette[p + 1], palette[p + 2]
                a = alpha_by_index[idx] if idx < len(alpha_by_index) else 255
                pixels.append((r, g, b, a))
            elif ctype == 4:
                v, a = rows[o], rows[o + 1]
                pixels.append((v, v, v, a))
            else:
                pixels.append((rows[o], rows[o + 1], rows[o + 2], rows[o + 3]))
    return width, height, pixels


# ── image operations ────────────────────────────────────────────────────────


def composite(width, height, pixels, bg):
    """Flatten onto an opaque background colour."""
    out = []
    br, bgc, bb = bg
    for r, g, b, a in pixels:
        if a == 255:
            out.append((r, g, b))
        elif a == 0:
            out.append((br, bgc, bb))
        else:
            out.append(
                (
                    (r * a + br * (255 - a)) // 255,
                    (g * a + bgc * (255 - a)) // 255,
                    (b * a + bb * (255 - a)) // 255,
                )
            )
    return out


def trim(width, height, pixels, tolerance):
    """Crop the uniform border, measured against the corner pixel.

    A logo saved on a padded canvas is mostly margin: the 460x460 favicon this
    project ships is 83% background, so without this its artwork shrinks to a
    third of the panel height. Returns (w, h, pixels, (x, y, w, h)).
    """
    bg = pixels[0]

    def near(p):
        return (
            abs(p[0] - bg[0]) <= tolerance
            and abs(p[1] - bg[1]) <= tolerance
            and abs(p[2] - bg[2]) <= tolerance
        )

    min_x, min_y, max_x, max_y = width, height, -1, -1
    for y in range(height):
        row = y * width
        for x in range(width):
            if not near(pixels[row + x]):
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x
                if y < min_y:
                    min_y = y
                if y > max_y:
                    max_y = y
    if max_x < 0:
        return width, height, pixels, (0, 0, width, height)

    w = max_x - min_x + 1
    h = max_y - min_y + 1
    out = []
    for y in range(min_y, max_y + 1):
        row = y * width
        out.extend(pixels[row + min_x : row + max_x + 1])
    return w, h, out, (min_x, min_y, w, h)


def resize(width, height, pixels, dst_w, dst_h):
    """Area-average when shrinking, nearest when growing.

    Area averaging matters here: a 216 px logo sampled to 64 px with nearest
    neighbour drops most of the strokes and turns the mark into noise.
    """
    if dst_w == width and dst_h == height:
        return list(pixels)
    out = []
    for y in range(dst_h):
        y0 = y * height // dst_h
        y1 = max(y0 + 1, (y + 1) * height // dst_h)
        for x in range(dst_w):
            x0 = x * width // dst_w
            x1 = max(x0 + 1, (x + 1) * width // dst_w)
            rs = gs = bs = 0
            n = 0
            for sy in range(y0, min(y1, height)):
                base = sy * width
                for sx in range(x0, min(x1, width)):
                    r, g, b = pixels[base + sx]
                    rs += r
                    gs += g
                    bs += b
                    n += 1
            out.append((rs // n, gs // n, bs // n))
    return out


def fit(width, height, box_w, box_h):
    """Scale to the largest size that fits the box, keeping the aspect ratio."""
    if box_w <= 0 or box_h <= 0:
        return width, height
    scale = min(box_w / width, box_h / height)
    dst_w = max(1, int(round(width * scale)))
    dst_h = max(1, int(round(height * scale)))
    return min(dst_w, box_w), min(dst_h, box_h)


def to_rgb565(pixels):
    out = bytearray(len(pixels) * 2)
    for i, (r, g, b) in enumerate(pixels):
        v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        out[i * 2] = v & 0xFF
        out[i * 2 + 1] = (v >> 8) & 0xFF
    return bytes(out)


def encode(width, height, pixels):
    """The blob the daemon reads: magic, dimensions, RGB565 pixels."""
    return MAGIC + struct.pack("<HH", width, height) + to_rgb565(pixels)


# ── self-test ───────────────────────────────────────────────────────────────


def _make_png(width, height, rgba_rows):
    """Build a minimal 8-bit RGBA PNG, so --selftest needs no fixture files."""
    raw = bytearray()
    for row in rgba_rows:
        raw.append(0)  # filter: none
        for r, g, b, a in row:
            raw.extend((r, g, b, a))

    def chunk(name, body):
        return (
            struct.pack(">I", len(body))
            + name
            + body
            + struct.pack(">I", zlib.crc32(name + body) & 0xFFFFFFFF)
        )

    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
        + chunk(b"IEND", b"")
    )


def selftest():
    import os
    import tempfile

    failures = []
    checks = [0]

    def check(cond, label):
        checks[0] += 1
        if not cond:
            failures.append(label)

    tmp = tempfile.mkdtemp(prefix="oe-img2rgb565-")
    try:
        # 3x2: opaque red, opaque green, half-transparent white, opaque blue,
        # then two transparent pixels.
        rows = [
            [(255, 0, 0, 255), (0, 255, 0, 255), (255, 255, 255, 128)],
            [(0, 0, 255, 255), (0, 0, 0, 0), (10, 20, 30, 0)],
        ]
        path = os.path.join(tmp, "t.png")
        with open(path, "wb") as fp:
            fp.write(_make_png(3, 2, rows))

        w, h, px = decode_png(path)
        check(w == 3 and h == 2, "png: dimensions")
        check(px[0] == (255, 0, 0, 255), "png: opaque red preserved")
        check(px[2][3] == 128, "png: alpha preserved")

        flat = composite(w, h, px, (0, 0, 0))
        check(flat[2] == (128, 128, 128), "composite: 50% alpha over black")
        check(flat[4] == (0, 0, 0), "composite: transparent -> background")

        blob = encode(w, h, flat)
        check(blob[:4] == MAGIC, "encode: magic")
        bw, bh = struct.unpack("<HH", blob[4:8])
        check((bw, bh) == (3, 2), "encode: header dims")
        check(len(blob) == 8 + 3 * 2 * 2, "encode: payload length")
        # Little-endian, and red must be 0xF800. This exact byte order is what
        # fb_show.py got wrong once, so it is asserted rather than assumed.
        check(blob[8:10] == b"\x00\xf8", "encode: red is 0xF800 little-endian")
        check(blob[10:12] == b"\xe0\x07", "encode: green is 0x07E0 little-endian")

        # trim: 4x4 with a 2x2 red square in the middle (flat, row-major)
        canvas = []
        for y in range(4):
            for x in range(4):
                inside = 1 <= x <= 2 and 1 <= y <= 2
                canvas.append((255, 0, 0) if inside else (9, 9, 9))
        tw, th, tpx, box = trim(4, 4, canvas, 12)
        check((tw, th) == (2, 2), "trim: crops the uniform border")
        check(box == (1, 1, 2, 2), "trim: reports the source box")
        check(all(p == (255, 0, 0) for p in tpx), "trim: keeps the content")

        check(fit(216, 215, 64, 64) == (64, 64), "fit: square stays square")
        check(fit(400, 100, 64, 64) == (64, 16), "fit: wide keeps the aspect")

        same = resize(4, 4, [(255, 255, 255)] * 16, 2, 2)
        check(len(same) == 4 and all(p == (255, 255, 255) for p in same),
              "resize: white stays white")
        mixed = resize(2, 1, [(0, 0, 0), (255, 255, 255)], 1, 1)
        check(mixed[0] == (127, 127, 127), "resize: area-average blends")

        # A refused file must raise, not return something paintable.
        bad = os.path.join(tmp, "bad.png")
        with open(bad, "wb") as fp:
            fp.write(_make_png(2, 1, [[(1, 2, 3, 255), (4, 5, 6, 255)]])[:20])
        try:
            decode_png(bad)
            check(False, "truncated png raises")
        except (PngError, zlib.error):
            check(True, "truncated png raises")
    finally:
        for name in os.listdir(tmp):
            os.unlink(os.path.join(tmp, name))
        os.rmdir(tmp)

    if failures:
        print("img2rgb565 selftest: %d of %d FAILED" % (len(failures), checks[0]))
        for f in failures:
            print("  FAIL  %s" % f)
        return 1
    print("img2rgb565 selftest: %d checks passed" % checks[0])
    return 0


# ── command line ────────────────────────────────────────────────────────────


def parse_hex_colour(text):
    text = text.lstrip("#")
    if len(text) != 6:
        raise argparse.ArgumentTypeError("expected RRGGBB")
    try:
        return (int(text[0:2], 16), int(text[2:4], 16), int(text[4:6], 16))
    except ValueError:
        raise argparse.ArgumentTypeError("expected RRGGBB")


def main(argv):
    ap = argparse.ArgumentParser(
        description="Convert a PNG into the RGB565 blob the daemon paints at boot.",
        epilog="The daemon reads /data/eyespy/splash.raw unless --splash says otherwise.",
    )
    ap.add_argument("image", nargs="?", help="source PNG")
    ap.add_argument("--out", help="output .raw path (default: <image>.raw)")
    ap.add_argument("--fit", default="128x64", metavar="WxH",
                    help="box to scale into, aspect preserved (default 128x64)")
    ap.add_argument("--trim", action="store_true",
                    help="crop the uniform border before scaling")
    ap.add_argument("--tolerance", type=int, default=12,
                    help="how close to the background counts as background (default 12)")
    ap.add_argument("--bg", type=parse_hex_colour, default=(0, 0, 0),
                    help="colour to composite transparency onto (default 000000)")
    ap.add_argument("--selftest", action="store_true", help="run the built-in checks")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()
    if not args.image:
        ap.error("an image is required (or --selftest)")

    try:
        w, h, px = decode_png(args.image)
    except (PngError, zlib.error) as exc:
        print("img2rgb565: %s: %s" % (args.image, exc), file=sys.stderr)
        return 1

    px = composite(w, h, px, args.bg)
    note = ""
    if args.trim:
        tw, th, tpx, _box = trim(w, h, px, args.tolerance)
        if (tw, th) != (w, h):
            note = "  (trimmed %dx%d -> %dx%d)" % (w, h, tw, th)
            w, h, px = tw, th, tpx
        else:
            note = "  (trim found nothing to crop)"

    try:
        box_w, box_h = (int(v) for v in args.fit.lower().split("x"))
    except ValueError:
        print("img2rgb565: --fit wants WxH, e.g. 128x64", file=sys.stderr)
        return 2

    dst_w, dst_h = fit(w, h, box_w, box_h)
    px = resize(w, h, px, dst_w, dst_h)
    blob = encode(dst_w, dst_h, px)

    out = args.out or (args.image.rsplit(".", 1)[0] + ".raw")
    with open(out, "wb") as fp:
        fp.write(blob)
    print("img2rgb565: %s -> %s: %dx%d, %d bytes%s"
          % (args.image, out, dst_w, dst_h, len(blob), note))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
