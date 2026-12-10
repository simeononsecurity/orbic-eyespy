# assets

## splash.png — the boot screen

The image the panel shows from power-on until the first WiFi scan succeeds: on
unit-a that is the ~15 s before `wlan1` comes up, which is otherwise a blank
panel. It is **not** compiled into the daemon. `scripts/oe_deploy.sh` converts it
on the host with `scripts/img2rgb565.py` and stages it as
`/data/eyespy/splash.raw`, so replacing this file and running `--install` (or
`--splash assets/splash.png`) changes the boot screen without a rebuild.

The image is **drawn by this repository**, not borrowed:

```sh
make splash    # python3 scripts/make_splash.py --out assets/splash.png
```

`scripts/make_splash.py` renders a lens (the intersection of two circles) with a
solid pupil, white on black, stdlib only, and its `--selftest` is part of
`make lint`. Two colours and hard edges are deliberate: the panel is 64 px across
by the time this lands on it, where a thin line is less than a pixel and a
gradient is mud.

To use your own image, overwrite this file (or pass `--splash path/to.png`) and
keep it simple: it lands on a 128x128 RGB565 panel, of which the bottom 128x64
is ours, and it is scaled with `--trim --fit 64x64` and composited onto black.
A flat-background logo with strong contrast survives the downscale; gradients
and thin type do not. Verify with `--fb` during the first seconds of a boot.

This file is Apache-2.0 like the rest of the repository.

