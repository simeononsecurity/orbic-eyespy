#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
"""Draw the boot screen: an eye, 128x128, white on black.

Why this is generated rather than a picture someone dropped in: a boot screen is
the only asset nobody looks at twice, and the one shipped here used to be a
favicon borrowed from a personal website — which is an identifier of the person
in the pixels of every tarball, and not something this repository can license.
Drawing it here makes the asset reproducible (`make splash`), license-clean, and
reviewable: the shape below is the whole of it.

Stdlib only. Reuses the hand-written PNG writer in fb_show.py, the same one that
decodes panel captures, so an image this repository shows and an image this
repository makes come out of the same bytes.

    make splash                       # rewrite assets/splash.png
    python3 scripts/make_splash.py --out /tmp/eye.png
    python3 scripts/make_splash.py --selftest
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from fb_show import write_png  # noqa: E402  (path set up above)

SIZE = 128
WHITE = (255, 255, 255)
BLACK = (0, 0, 0)


def render(size=SIZE):
    """The eye, as rows of RGB tuples.

    The lid is the intersection of two circles (a vesica): radius R centred D
    above and D below the middle. Everything is clipped to that lens, so the
    iris cannot run out over the lids the way a plain circle would. Proportions
    are coarse on purpose — the panel is 64 px across by the time this lands on
    the glass, where a 1 px line is half a pixel.
    """
    c = (size - 1) / 2.0
    r_lid = size * 0.40          # 51 px at 128
    d_off = size * 0.22          # 28 px at 128: a lens ~85 x 46, not a slit
    pupil = size * 0.095         # a solid pupil, because 64 px across is not a place
                                 # for a concentric iris ring: at that size the ring
                                 # and the pupil merge into a smudge
    rim = size * 0.05            # the lid itself

    rows = []
    for y in range(size):
        row = []
        for x in range(size):
            dx, dy = x - c, y - c
            up = (dx * dx + (dy + d_off) ** 2) ** 0.5
            dn = (dx * dx + (dy - d_off) ** 2) ** 0.5
            inside = up <= r_lid and dn <= r_lid
            edge = r_lid - max(up, dn)   # distance inside the lid edge
            r = (dx * dx + dy * dy) ** 0.5

            lit = inside and (edge <= rim or r <= pupil)
            row.append(WHITE if lit else BLACK)
        rows.append(row)
    return rows


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(HERE, "..", "assets", "splash.png"))
    ap.add_argument("--size", type=int, default=SIZE)
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    rows = render(args.size)

    if args.selftest:
        mid = args.size // 2
        lit_cols = [x for x in range(args.size) if rows[mid][x] == WHITE]
        span = (max(lit_cols) - min(lit_cols)) if lit_cols else 0
        checks = [
            (rows == render(args.size), "the render is deterministic"),
            (len(rows) == args.size and all(len(r) == args.size for r in rows),
             "every row is size pixels wide"),
            (rows[mid][mid] == WHITE, "the pupil is drawn"),
            (rows[0][0] == BLACK, "the corner is background"),
            (min(lit_cols) > 0 and max(lit_cols) < args.size - 1,
             "the eye leaves a margin at both edges of the centre row"),
            (span > args.size * 0.5, "the lid is wide: it spans most of the panel"),
            ({p for r in rows for p in r} <= {WHITE, BLACK},
             "only two colours, so it survives a 1-bit downscale"),
        ]
        bad = [label for ok, label in checks if not ok]
        for label in bad:
            print(f"FAIL  {label}")
        print(f"{len(checks) - len(bad)} passed, {len(bad)} failed")
        return 1 if bad else 0

    out = os.path.abspath(args.out)
    write_png(out, rows)
    lit = sum(1 for r in rows for p in r if p == WHITE)
    print(f"wrote {out} ({args.size}x{args.size}, {lit} lit pixels)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
