# Architecture

orbic-eyespy puts Eye Spy's surveillance-detection engines on the Orbic RC400L and
draws the result on the **bottom half** of the hotspot's own 128×128 screen, while
RayHunter keeps the top. It is a single static ARMv7 binary plus an init script,
installed with the same privileged-operation protocol as `orbic-firmware-manager`.

## Layers

```
                       ┌──────────────────────────────────────────┐
                       │ main.cpp — phase scheduler               │
                       │  scan → classify → score → history → draw │
                       └───────┬──────────────┬─────────────┬─────┘
                               │              │             │
             ┌─────────────────▼──┐   ┌───────▼──────┐  ┌───▼─────────────┐
             │ radio/wifi_scan    │   │ detect_*     │  │ ui/fb           │
             │ iw scan + parser   │   │ engines+policy│  │ RGB565 bottom   │
             └─────────────────┬──┘   └───────┬──────┘  └───┬─────────────┘
                               │              │             │
                       ┌───────▼──────────────▼─────────────▼─────┐
                       │ detect/es_detect.h  (verbatim from eye-spy)│
                       │ score/es_score.h    (weights verbatim)     │
                       └───────────────────────────────────────────┘
```

Each layer is independently testable, which is the same de-monolith rule both
parent projects follow.

### `src/detect/` — signatures (ported, unmodified)

`es_detect.h` plus `generated/es_signatures_generated.h`: the OUI tables, SSID
keyword lists, BLE name/UUID matchers and pure helpers. Not edited. See ADR-0002.

### `src/detect_engines.*` — policy

Maps one scanned BSS to at most one detection, in a fixed priority order:

| Priority | Engine | Points | Source |
| --- | --- | --- | --- |
| 1 | `Flock-FW-MAC` | 6 | full 6-byte QCA9377 factory address |
| 2 | `Flock-cam-OUI` | 5 | `FLOCK_OUIS` |
| 3 | `ALPR-OUI` | 5 | `ALPR_OUIS` |
| 4 | `ST-OUI` | 4 | `SOUNDTHINKING_OUIS` |
| 5 | `Flock-SSID` | 5 | `FLOCK_SSID_KW` |
| 6 | `ALPR-SSID` | 4 | `ALPR_SSID_KW` |
| 7 | `Cam-OUI` | 3 | `CAM_OUIS` |
| 8 | `Cam-SSID` | 2 | `CAM_SSID_KW` |
| 9 | `Flock-Mfr` | 2 | `FLOCK_MFR_OUIS` |

First match wins, so a Flock BSSID that also carries an `ipcam` SSID is reported
as Flock — the more specific, more actionable answer.

### `src/score/` — confidence

Score, severity, 60 s decay, 120 s per-device re-score cooldown, decaying alert
and caution tallies, and the 15 s critical hold. All constants verbatim from
eye-spy (ADR-0005). Cooldown is keyed on `engine + MAC`, or `engine + SSID` when a
hit carries no address — keying an SSID-only match on a stale MAC would let two
different cameras suppress each other.

### `src/ui/fb.cpp` — the panel

128×128 RGB565, 256 B per row. Bottom half = rows 64–127 = 16 384 B at offset
16 384, written with one `pwrite`. Geometry read from sysfs, not hardcoded.

```
row  0–1    RayHunter's status bar      (never written by us)
row  2–63   untouched
row 64–72   severity band 128×9         green / amber / red — the only blinking element
                                        + "SCORE:6", or "HOLD:12S" while pinned
row 73      air
row 75–81   "PHASE:WIFI APS:41"         scan health, "APS:--" until a scan lands
row 84–90   "FLOCK-FW-MAC"              what was seen, "NO DETECTIONS" if nothing
row 93–99   "MAC 00:03:7F:50:00:01"     which device, "--" if the trigger carried none
row102–108  "-44DBM ~1M  STEADY"        how close, and closing? (dBm coloured)
row111–117  "LAST 0:04 SEEN 1:12"       when it last scored, and how long it has been
                                        here — "GONE 0:07 SEEN 1:12" once it is a memory
row120–126  "ALERTS:1 CAUTIONS:0"       how much, how bad
```

Nine rows of band, then six lines of 7 glyph rows with 2 rows of air between them:
the last glyph row is 62 of our 63, which the host suite asserts so a line cannot
silently grow off the bottom. The band was 32 rows while it carried one word; the
23 rows it gave back are the four lines the old layout did not have (ADR-0011).

Row 47 is the one v1.2.0 rewrote. It used to be `LAST ALERT 0:04` alone, which described
when something last *scored* but never how long it had been there, and which collapsed to
`LAST --` the moment the device dropped out of a scan. It now carries two labelled
durations and three states — `LAST 0:04 SEEN 1:12` while live, `GONE 0:07 SEEN 1:12` as a
memory, `LAST -- SEEN --` with `--history 0` — which is the full 21 characters of the row
(ADR-0012).

The band blinks; the text never does, because a flashing MAC cannot be copied
down. That is Eye Spy's documented rule, carried over.

`oe_fb_render()` takes an `oe_fb_frame_t` rather than positional arguments, so
adding a field (the APS count, the signal trend) cannot rotate a caller's arguments
into the wrong slot. Three formatters are exported and asserted separately, because
they are numbers a person acts on: `oe_fb_format_range()` (free-space estimate from a
5 dB table, so `-static` needs no libm; every token ≤ 5 chars so the trend word always
fits beside it), `oe_fb_format_duration()`, and `oe_fb_trend_word()`.

### `src/ui/history.h` — what the panel remembers

Header-only and I/O-free, like `ui/trend.h`, because this is the part of "what the panel
says" that would otherwise only be testable by watching the glass. A ring of *devices*
keyed on the address, each holding the strongest trigger it has matched in the current
episode, `first_ms`/`last_ms`, and the scan cycle that last saw it (ADR-0012).

Three answers come out of it, and each is the fix for a failure of the v1.1.0 panel:

- **live or remembered?** `seen_in(cycle)` — liveness is counted in *scans*, not seconds.
  `begin_cycle()` is called only for a scan that returned, so a device a later scan does
  not see becomes a memory the instant that scan lands, with no grace window to tune, and
  a failed scan ages nothing (absence of news is not news of absence).
- **dwell** `dwell_s(live, now)` grows with the clock while live and freezes at `last_ms`
  once it is a memory, so a memory cannot keep ageing into a longer visit. `gone_s()` is
  the other half: `-1` while it is live.
- **ranking** `best()` — live first, then the heaviest trigger, then newest. A device in
  front of you outranks a memory; among live ones the worst trigger wins, so the panel
  names the thing worth acting on rather than the last line of the loop. Equal weight
  keeps the first label so two engines cannot take turns repainting the line.

Two constants are load-bearing and asserted: `kForgetMs` (5 min — long enough to glance at
the panel after the fact, short enough that yesterday's camera is not still on it) and
`kEpisodeGapMs` (20 s — a gap starts a new visit, longer than the 15 s hold, shorter than
the 60 s decay). A full ring evicts the **weakest** trigger first, oldest first, so a wall
of cheap `Cam-SSID` neighbours cannot push the one Flock camera out. `--history 0` disables
the ring entirely and `main.cpp` then draws the v1.1.0 panel, `dwell_s = -1`.

### `src/ui/splash.cpp` — the boot screen

The bottom half shows an image between daemon start and the first successful scan
(~15 s on `unit-a`, the window ADR-0007 describes as a boot race). The image is
an `OEI1` blob — magic, `u16` width, `u16` height, `w*h` RGB565 pixels — produced
on the host by `scripts/img2rgb565.py` and staged as `/data/eyespy/splash.raw`.

Parsing is pure and lives apart from the framebuffer I/O so the host suite can
exercise every rejection path (bad magic, truncated payload, zero or absurd
dimensions, trailing bytes) with no device and no image file. Compositing reuses
the same bottom-half buffer and `flush_bottom()` as every status frame; the image
is centred vertically with `EYESPY` / `STARTING` drawn beside it when it is narrow
enough to leave room.

Two behaviours are load-bearing, both learned from captures:

- the screen is painted **before the first scan attempt**, since `iw` takes
  seconds and the glass would otherwise keep whatever was there;
- it is **repainted on every failed attempt** (1 Hz), because RayHunter starts its
  own UI a few seconds into the boot and paints the whole panel over a one-shot
  splash.

### `src/radio/wifi_scan.cpp`

`ifconfig <iface> up` then `iw dev <iface> scan`, parsed into `oe_ap_t[]`. The
parser is split from the subprocess call so it is testable with no radio.

**This only works in a privileged context.** Measured on hardware: an ADB shell —
even escalated through the SUID `rootshell` to uid 0 — carries
`CapEff = CapBnd = 0xc0`, so `ip link set up`, `iw ... scan`,
`iw ... set type managed` and `iw phy0 interface add` all return `EPERM`.
`init` holds `0x3fffffffff`. The daemon therefore has to be started from
`/etc/rcS.d`, or driven over the modem's `AT+SYSCMD` channel (see ADR-0007).

## Install and start

`scripts/oe_deploy.sh --install` does this; the traps below are all load-bearing:

1. `/data/eyespy/orbic-eyespy` — the static binary (survives reboot; `/tmp` does
   not, and `/data/local/tmp` does not exist). Push to a scratch name and `cp` it
   into place as root: `adb push` leaves the file owned by uid 2000 and uid 0
   cannot `chmod` a file it does not own here (no `CAP_FOWNER`).
2. `/etc/init.d/eyespy` — `root:root`, `chmod 755`.
3. `/etc/rcS.d/S99eyespy -> ../init.d/eyespy` — **required**: `rcS` only runs
   `S??*` symlinks, so an `/etc/init.d` file on its own never executes.
4. Restart with plain `reboot`. `reboot -f` is refused here rather than ignored: the
   forced form needs `CAP_SYS_BOOT`, which a uid-0 ADB shell (`0xc0`) does not hold.

The init script is also the liveness oracle, and it answers that question from
`/proc`, not from `kill -0`. `kill -0` asks "may I signal this pid?", which from the
ADB shell (uid 2000) is *no* even for a healthy root daemon — `status` printed
"not running" about a pid that was busy scanning, and `start` would have put a second
copy beside it. So: the pid file lives in `/data` and survives reboots while pids are
reused, so `/proc/<pid>` must exist **and** its `cmdline` must mention
`orbic-eyespy` before a pid is believed. `stop` no longer reports success when the
signal was refused.

Host side, the privileged fallback for a one-shot is `scripts/oe_at.py`, which
reuses `orbic-firmware-manager`'s `AT+SYSCMD` plumbing (interface 1, endpoints
`0x02`/`0x82` on `f601`). It reports progress on stderr and resets the USB port
once when the channel stays mute — a mute channel answers a ping with a timeout,
which the manager's `at_command()` treats as success, so a silent gate is worse
than no gate. That is why `oe_deploy.sh --run` (start through AT, no reboot) is
marked **experimental**: it verifies the scan if it can, but the transport itself
cannot be trusted to tell a start from a silence, and `--install` is the path
that proves itself. Install and verification otherwise follow the `apply / stage /
verify` op protocol with the `orbic-manager-exit=N` marker.

## Verification

"The daemon is running" and "there is something on the glass" are different claims,
and this project has been fooled by the gap:

- `--fb-test` composes, writes, reads back and prints a verdict from inside the
  daemon (`wrote=1, readback=00 f8 …`).
- `scripts/fb_show.py` turns a `/dev/fb0` slice into a PNG plus colour counts, so a
  capture can be compared against what the render code is supposed to produce.
- A capture can be stale: `adb pull` of a file a previous attempt wrote, or a frame
  taken after the daemon exited and cleared the panel. Capture while it runs, or use
  `--keep-frame`.
- `--virtual-panel` + `--dump-frames DIR` compose frames with **no device at all** and
  write them as raw RGB565. That is what `make demo` renders the README from, and what
  lets the suite assert pixel values on a machine with no framebuffer (ADR-0010).

## Demos and release artifacts

`docs/img/` is generated, never authored or photographed:

```sh
make demo    # -> panel-demo.gif (6 frames) + the five stills
```

Sequence: `img2rgb565.py` converts `assets/splash.png`; the daemon runs four times
(`--virtual-panel`): once for the boot screen, once per scan state, and a twelve-frame
run whose replay loses a device — the dwell and memory stills are its frames 8 and 11;
`make_panel_gif.py` packs six dumped frames into GIF89a (hand-written LZW, `--selftest`
in `make check`) and writes `frames.sha256`, the fingerprint CI gates on; `fb_show.py`
writes the stills. CI re-runs it and fails on any diff, so a renderer change cannot
leave the docs behind.

`make dist` builds the same tree the release workflow publishes:
`orbic-eyespy` (static ARMv7), `eyespy.initd`, `splash.raw`, `INSTALL.md`, and
`SHA256SUMS`, in `build/dist/orbic-eyespy-<version>-armv7.tar.gz`. The version is
`kVersion` in `src/main.cpp` and appears nowhere else; the release job refuses to
publish a tag that disagrees with it. Installing from the tarball is documented in
[`install-release.md`](install-release.md) — it needs `rootshell`, and it needs the
`/etc/rcS.d/S99eyespy` symlink, because rcS runs `S??*` links only.

## Wire format

```
[eyespy] orbic-eyespy starting  (phase=WIFI  iface=wlan1)
[eyespy] +5 (Flock-cam-OUI)  score=5
[eyespy] status  score=5  CAUTION  phase=WIFI  aps=37  alerts=0 cautions=1
```

Replayable by eye-spy's `api/eyespy.py` unchanged (ADR-0004).

## Validation

`make check` = host test suite (262 assertions, including the `--replay` fixtures, the
`--virtual-panel` pixel assertions, and the history ring's liveness/dwell/eviction
cases) + `-fsyntax-only` on the daemon +
`shellcheck -s sh` on the scripts + the `img2rgb565.py` and `make_panel_gif.py`
selftests + `opsec_lint.py`, which fails the build on capture-shaped data in the tree
(AGENTS.md rule 9). No unit, no radio, no root. `python3 -m py_compile scripts/*.py`
covers the host helpers.

The opsec lint is the one check whose subject is the *content* of the repository rather
than its behaviour: an address has a shape, so any address-shaped token must be a
documentation address (`02:00:5e:00:53:xx`), a placeholder, or a published signature
constant, and a fixture `SSID:` line must be a name the lint lists as invented. It was
written after a real scan dump reached a commit; the fix is to invent a device, never to
widen the allowlist.

Everything a unit can prove is proven twice: once in this suite, and once on
`unit-a` — see [`ondevice-unit-a.md`](ondevice-unit-a.md) for the captured
framebuffer, the AP counts and the four traps that cost real time (stale pid file,
`adb push` ownership, backgrounded processes dying with their ADB session, and
captures that were not what the panel held).

The release artifact is checked the same way, without a unit: the static ARMv7 binary is
run under emulation (`docker run --platform linux/arm/v7`) against the twelve-frame demo
replay, and its frames are compared to the host renderer's — byte-identical for all
twelve, which is why the stills in the README are the frames the device draws rather than
a close-enough laptop rendering.
