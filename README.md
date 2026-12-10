# orbic-eyespy

**Surveillance detection on a $25 hotspot, drawn on the hotspot's own screen.**

Eye Spy, unplugged from the M5Stack and rehoused on the **Orbic RC400L** — the
phone-sized LTE hotspot. Same detection tables, same confidence weights, same wire
format, new body: the radio it already has, the bottom half of its own 128×128 panel,
while RayHunter keeps the top.

![the panel: boot screen, CLEAR, a blinking ALERT, then a device that is watched and lost](docs/img/panel-demo.gif)

> Every pixel above came out of the daemon's own renderer — not a camera, and nothing
> anonymised, because nothing real was ever drawn. `make demo` regenerates it from the
> synthetic [`test/fixtures/`](test/fixtures/) dumps, and CI fails if it goes stale
> ([ADR-0010](docs/decisions.md)).

| | |
| --- | --- |
| **Version** | `1.2.2` — *dwell and history; the release archive now rebuilds to the same bytes* |
| **Verified on** | `unit-a` · RC400L · Axon MDM9607 · ARMv7 |
| **What works** | installs as an rcS hook, comes back by itself after a reboot, active-scans **23–41 APs** per cycle, panel diffed pixel-for-pixel against the demo frame on real glass |
| **What does not** | Bluetooth and monitor mode — *closed by measurement, not skipped* ([below](#closed-by-measurement)) |
| **Tests** | **262** host assertions — no unit, no radio, no root |

**Contents** — [What it detects](#what-it-detects) · [The panel](#the-panel) ·
[Closed by measurement](#closed-by-measurement) · [Boot screen](#the-boot-screen) ·
[Install](#install) · [Build and test](#build-and-test) ·
[Verify without a radio](#verify-without-a-radio) · [Layout](#layout) · [Roadmap](#roadmap)

## Why the Orbic

| | |
| --- | --- |
| **Price** | $20–30, second-hand, no contract |
| **Screen** | 128×128 RGB565 at `/dev/fb0`, already being written by RayHunter |
| **CPU / OS** | ARMv7 Linux, root via `rootshell` |
| **Radio** | Qualcomm combo part — `cnss` reports `HW:QCA93x7_REV1_1` (these notes long said QCA6174; both are the same family, and the driver's own string is [on the record](docs/ondevice-unit-a.md)) |

RayHunter already proved you can own that screen by writing RGB565 into `/dev/fb0`. If a
device is going to sit in your bag anyway, it may as well tell you when it is being watched.

## What it detects

Nine WiFi engines, ported unmodified and scored with eye-spy's weights:

| # | Engine | Trigger | Weight |
| --- | --- | --- | --- |
| 15 | `Flock-FW-MAC` | BSSID is a QCA9377 factory-default address (`00:03:7f:50:00:01`, `…:4f:00:16`) | **+6** 🔴 |
| 14 | `Flock-cam-OUI` | BSSID in the 35-entry Flock OUI table | **+5** 🔴 |
| 16 | `ALPR-OUI` | BSSID in the Motorola/Vigilant ALPR table | **+5** 🔴 |
| 17 | `Flock-SSID` | SSID contains `flock`, `penguin`, `raven`, `flck`, … | **+5** 🔴 |
| 4 | `ST-OUI` | SoundThinking / ShotSpotter OUI | **+4** 🔴 |
| 18 | `ALPR-SSID` | SSID contains `alpr`, `vigilant`, `plateread`, … | **+4** 🔴 |
| 19 | `Cam-OUI` | BSSID in the 31-vendor camera table | **+3** 🟡 |
| 20 | `Cam-SSID` | SSID contains `cam`, `cctv`, `doorbell`, … | **+2** 🟡 |
| 21 | `Flock-Mfr` | BSSID in the contract-manufacturer table (shared hardware) | **+2** 🟡 |

* **Scoring is eye-spy's, unchanged** —
  `0–2` green, `3–5` amber, `6+` red, −1 point per 60 s of quiet, and a device cannot
  re-score inside 120 s.
* **One engine fires per device**, in the order above: a Flock BSSID carrying an `ipcam`
  SSID is reported as *Flock* — the more specific, more actionable answer.
* **A full 6-byte firmware-default MAC is the only WiFi signal allowed to reach red on its
  own**, because it cannot exist on a provisioned camera.

## The panel

```
┌──────────────────────────────┐
│ ██ RayHunter's bar (2 px) ██ │  ← not ours; we never write rows 0-63
├──────────────────────────────┤
│ ██ ALERT          HOLD:12S ██│  ← 9-row severity band (blinks on ALERT);
│                              │     score, or hold countdown while pinned
│ PHASE:WIFI APS:41            │  ← is the radio actually scanning?
│ FLOCK-FW-MAC                 │  ← what was seen
│ MAC 00:03:7F:50:00:01        │  ← which device
│ -44DBM ~1M           STEADY  │  ← how close, and closing?
│ LAST 0:08 SEEN 0:08          │  ← how long: since it alerted, and in total
│ ALERTS:1 CAUTIONS:0          │  ← how much, how bad
└──────────────────────────────┘
```

Six lines, because the band was spending 23 of its 32 rows on one word and a number.
Nine rows carry the same word and the score, and the rest of the half buys four
questions a person actually asks in that order:

* **Is it scanning?** — `PHASE` / `APS`, with `APS:--` until a scan lands (a different
  claim from "0 APs").
* **What was it, and which device?** — the engine label and the MAC.
* **How close, and which way?** — `~18M` doubling every 6 dB, `CLOSER` / `FARTHER` /
  `STEADY` from a 6-sample ring, and the dBm coloured like eye-spy's signal bars.
* **How long?** — `LAST 0:08 SEEN 0:08`, and `GONE 0:06 SEEN 0:05` once it is a memory.
* **How much, how bad?** — the decaying `ALERTS:` / `CAUTIONS:` tallies.

A line with nothing to say says so (`NO DETECTIONS`, `MAC --`, `SIGNAL --`, `LAST --`)
rather than going blank, so an empty row is never mistaken for a stale one.

| CLEAR | ALERT (pinned) | boot (radio still down) |
| --- | --- | --- |
| ![clear](docs/img/panel-live-clear.png) | ![alert](docs/img/panel-alert.png) | ![boot](docs/img/panel-boot.png) |

### Dwell and history — *new in 1.2.0, corrected in 1.2.1*

| Still there | After a scan misses it |
| --- | --- |
| ![live with dwell](docs/img/panel-live-dwell.png) | ![remembered, with an age](docs/img/panel-memory.png) |
| `LAST 0:08 SEEN 0:08` — last alert 8 s ago, and it has been here 8 s | `GONE 0:06 SEEN 0:05` — lost 6 s ago; it was here for 5 s |

The two ages are independent clocks, and this fixture happens to start both together (its
first sighting is also its first alert); the memory still is where the reader can see them
diverge, with `SEEN` frozen at how long it *was* there.

Until 1.2.0 the panel described *the last thing scored* and nothing else, which failed in
the two ways a detection panel must not:

1. **It forgot.** One scan that missed a camera took the panel back to `NO DETECTIONS` — so
   a person who looked two seconds later saw a reassuring green panel that had just been red.
2. **It flickered.** Two cameras in one scan overwrote each other, so the panel named
   whichever the loop happened to classify last instead of the worst thing present.

So the daemon keeps a ring of **devices**, not events — [`src/ui/history.h`](src/ui/history.h):

* **Keyed on MAC**, holding the strongest trigger that device has matched: a camera
  matching `Flock-OUI` on one scan and `Cam-SSID` on the next keeps saying *Flock*.
* **Liveness is counted in scans, not seconds.** A device a later scan no longer sees is a
  memory the moment that scan lands — no window to tune, and no way for a scan that has
  already proved otherwise to leave a "live" reading on the glass.
* **Ranking is live → heaviest trigger → newest**, so a device in front of you beats a
  memory, and among memories the one worth acting on wins.
* **A memory has no signal line.** It reads `SIGNAL --`, never the last dBm it ever had.
* **Memories expire after 5 minutes**, and a full ring drops the *weakest* trigger rather
  than the oldest sighting — a street of `Cam-SSID` neighbours cannot push the one Flock
  camera out.
* `--history N` sizes the ring (default **8**; `0` restores the 1.1.0 panel exactly), and
  `--fake-clock` is what lets the demo show a dwell without waiting for one.

**What 1.2.1 corrects.** The first cut of that eviction wrote the arriving device's label
and weight into the evicted slot but never its address — because the slot was still marked
in use, the branch that fills in a new entry never ran. With the ring full, the panel went
on naming the device that had just been dropped, and the newcomer was lost. Nothing in the
old suite could see it: the assertions checked *which* entry survived, and the wrong entry
did. The suite was rewritten from scratch for 1.2.1 and now asserts the arriving device's
identity as well (`memory` group), which is how the defect was found.

The stills and the animation at the top come from `make demo`, which drives the daemon's
own compositor with `--virtual-panel` (a 128×128 panel in memory, no device) and dumps each
frame. That is why they can exist on a laptop, and why a pixel change is caught by CI
instead of by a diverging README.

## Closed by measurement

Two features people ask for are **not deferred — they are impossible on this image**, and
the probe that says so is one command: `scripts/probe-capabilities.sh` prints a single
`verdict:` line.

| Feature | Status | Evidence |
| --- | --- | --- |
| **Bluetooth / BLE** *(engines 1–13)* | ⛔ **closed at the kernel** | `# CONFIG_BT is not set` in `/proc/config.gz`; nothing BT-shaped in `/lib/modules` or `lsmod`; the one SDIO function (`0271:0701`) is bound to `cnss_ar6k_wlan`; `msm_serial_hs` is registered but no `ttyHS*` device exists; `/lib/firmware` holds WLAN blobs only — no patchram, no NVM |
| **Monitor mode** *(engine 22, drone NaN)* | ⛔ **closed by the driver** | `iw phy0 info` offers IBSS / managed / AP / P2P only |
| **Radio work from ADB** | ⛔ **closed by capabilities** | `rootshell` is uid 0 but `CapEff = CapBnd = 0xc0`, so `ip link up`, `iw scan` and `reboot -f` all return `EPERM`; `init` holds `0x3fffffffff` |

The consequence is a design rule, not a workaround: **radio work runs only from an rcS
boot script or the modem's `AT+SYSCMD` channel** ([ADR-0007](docs/decisions.md)). The same
binary started from an ADB shell instead of rcS fails its scan — the cleanest
demonstration of the rule.

Closing BLE is a decision with a date on it ([ADR-0001](docs/decisions.md)): `hcitool` and
`btmgmt` need an `hci0`, `hci0` needs a stack, a transport and firmware, and adding three
kernel-level things to a signed MDM9607 image is a firmware project, not a feature branch.
Full transcript: [`docs/ondevice-unit-a.md`](docs/ondevice-unit-a.md).

## The boot screen

The bottom half shows a boot screen from the moment the daemon starts until the first scan
succeeds — measured on `unit-a`, the ~15 s of every boot before `wlan1` comes up, which
would otherwise be a blank panel.

![boot screen](docs/img/panel-boot.png)

It is an *asset*, not a compiled-in image: `assets/splash.png` is converted on the host by
[`scripts/img2rgb565.py`](scripts/img2rgb565.py) (stdlib only, no pillow) and staged as
`/data/eyespy/splash.raw`, so changing it is a file copy rather than a rebuild.

```sh
./scripts/oe_deploy.sh --install                  # stages assets/splash.png
./scripts/oe_deploy.sh --splash path/to/logo.png  # or any other PNG, then restart
./scripts/oe_deploy.sh --install --no-splash      # remove it again
```

The daemon repaints it at 1 Hz while it waits, because RayHunter starts its own UI a few
seconds into the boot and paints the whole panel: a boot screen painted once is gone by the
time the radio is up — which is exactly what the first capture of this feature showed
(RayHunter's frame, not ours).

> **Image rules.** It lands on a 128×64 RGB565 area, is scaled with `--trim --fit 64x64`,
> composited onto black, and labelled `EYESPY` / `STARTING` beside it when the image is
> narrow enough to leave room. A flat-background logo survives that; thin type and
> gradients do not. See [`assets/README.md`](assets/README.md).

## Build and test

| Command | What it does |
| --- | --- |
| `make test` | host suite — **262 assertions**, no unit, no radio, no root |
| `make check` | `test` + syntax-check the daemon + `shellcheck` + the Python selftests + the opsec lint (no real addresses or network names in the tree) |
| `make demo` | regenerate `docs/img/` from the renderer (no pillow needed) |
| `make all` | host build of the daemon (for review) |
| `make arm` | static ARMv7 binary → `build/orbic-eyespy-arm` |
| `make cross-image` | once: ARMv7 cross toolchain in a container |
| `make dist` | release tarball → `build/dist/orbic-eyespy-<version>-armv7.tar.gz` |

* `make arm` uses a host `arm-linux-gnueabihf-g++` when one is on `PATH`, and otherwise
  runs Debian's cross compiler in the `orbic-eyespy-cross` image.
* The binary is **static on purpose**: one ~500 KB artifact runs on every RC400L image,
  with no glibc skew.
* The suite is **host-only by design**, and `--virtual-panel` is what keeps it that way.
  The compositor runs without a framebuffer, so the renderer's contract — bottom half
  only, `0x07E0` green and `0xF800` red in little-endian RGB565, text that does not blink
  with the band, and a row that cannot overflow its 21 characters — is asserted on a
  laptop instead of discovered on the glass.

## Install

Two routes, same files on the device:

| Route | Needs | Command |
| --- | --- | --- |
| **From a checkout** | a toolchain (or Docker) | `./scripts/oe_deploy.sh --build --install` |
| **From a release** | `adb` only | [`docs/install-release.md`](docs/install-release.md) |

Tagging `v*` runs [`.github/workflows/release.yml`](.github/workflows/release.yml), which
tests, builds the static ARMv7 binary, *refuses to publish if `src/main.cpp`'s `kVersion`
disagrees with the tag*, and attaches one tarball:

```
orbic-eyespy-<version>-armv7.tar.gz   # binary + boot hook + splash + INSTALL.md + SHA256SUMS
```

### Run it on a unit

```sh
./scripts/oe_deploy.sh --build      # cross-compile
./scripts/oe_deploy.sh --install    # push, install boot hook, reboot, report
./scripts/oe_deploy.sh --status     # daemon state + recent log
./scripts/oe_deploy.sh --fb         # capture the bottom half -> build/fb_bottom.png
./scripts/oe_deploy.sh --uninstall
```

`--install` stages the binary at `/data/eyespy/orbic-eyespy`, installs `/etc/init.d/eyespy`
**and** the `/etc/rcS.d/S99eyespy` symlink that actually makes rcS run it, then reboots with
plain `reboot` — `reboot -f` is `EPERM` from a uid-0 shell, because the forced form needs
`CAP_SYS_BOOT` and `rootshell`'s `0xc0` does not have it. ADB is used only for file
transfer and log reading; anything touching the radio or the reboot goes through rcS or
`AT+SYSCMD` ([ADR-0007](docs/decisions.md)).

`--install` does not report success until **a real scan has landed**: rcS starts the daemon
before `wlan1` is up, so the first ~15 s of every boot fail, and a daemon that is up but
cannot scan looks exactly like a working one in `ps`. The report is therefore gated on
`/proc/uptime` (*is this the boot we asked for?*) and on a status line with at least one AP
(*is it actually scanning?*).

Measured on `unit-a`: the daemon comes back on its own after a reboot and active-scans
**23–41 APs** per cycle. Full transcript, including the pixel diff against the demo frame:
[`docs/ondevice-unit-a.md`](docs/ondevice-unit-a.md).

## Verify without a radio

`--replay` classifies a captured `iw scan` dump through the same
parse → classify → score → history → render path, so a laptop can drive the panel to any
state — and the ALERT panel was verified on real glass in a place with nothing to detect:

```sh
./build/orbic-eyespy --replay test/fixtures/iw_scan_flock.txt --frames 5 --steady --keep-frame
dd if=/dev/fb0 of=/tmp/bottom.raw bs=16384 skip=1 count=1   # on the unit
./scripts/fb_show.py /tmp/bottom.raw --scale 4              # -> PNG + colour counts
```

| Flag | Why it exists |
| --- | --- |
| `--steady` | freezes the 1 Hz ALERT blink lit. Without it, photographing the panel is a coin flip: two six-frame runs both landed on the dark phase and looked like a broken renderer |
| `--replay A,B,C` | one dump per scan cycle, so a device can be seen and then lost |
| `--fake-clock` | one panel second per frame instead of the real clock — a dwell you can see without waiting for one. **Refused without `--virtual-panel`** |
| `--history N` | how many devices the panel remembers; `0` is the 1.1.0 panel |
| `--virtual-panel` | compose into memory, never a device |
| `--fb-test` | compose, write, read back, and print the verdict *from inside the daemon* |

```sh
# what `make demo` does to show a dwell: same camera for two scans, then one that misses it
./build/orbic-eyespy --virtual-panel --frames 12 --fake-clock --steady \
  --replay test/fixtures/iw_scan_flock.txt,test/fixtures/iw_scan_flock.txt,test/fixtures/iw_scan_clear.txt \
  --dump-frames /tmp/frames
```

`fb_show.py` is stdlib-only (it writes the PNG with `zlib`), so it runs anywhere python3 does.

## Probe a unit

Three modes, because the answer needs capabilities that a plain ADB shell does not have:

```sh
./scripts/probe-capabilities.sh --adb    # read-only; what ADB can see
./scripts/probe-capabilities.sh --boot   # installs an rcS one-shot, makes ADB persist, reboots
./scripts/probe-capabilities.sh --fetch  # prints /data/oe_probe.log, removes the hook
```

`--boot` is the one that matters: it runs the probe from `/etc/rcS.d`, where the process
carries init's full capability set, waits for the radio, scans, then removes itself. `--adb`
alone will always report `EPERM` for every radio operation — a property of the transport,
not of the unit. Recorded output: [`docs/probe-unit-a.txt`](docs/probe-unit-a.txt).

For a privileged one-shot without a reboot, [`scripts/oe_at.py`](scripts/oe_at.py) sends a
shell command through the modem's `AT+SYSCMD` channel (needs `pyusb` + `libusb`). The one
command `oe_deploy.sh --run` sends is the deployed init script:

```sh
../orbic-firmware-manager/venv/bin/python scripts/oe_at.py '/etc/init.d/eyespy restart'
```

## Layout

| Path | Purpose |
| --- | --- |
| `src/detect/` | `es_detect.h` + generated signatures — **ported unmodified** from eye-spy |
| `src/detect_engines.*` | which engine wins when several match one AP |
| `src/score/` | score, decay, cooldown, tallies, hold — weights verbatim from eye-spy |
| `src/radio/` | `iw` scan + parser |
| `src/ui/fb.cpp` | RGB565 bottom-half framebuffer compositor (`--virtual-panel` for host/CI renders) |
| `src/ui/history.h` | the ring of remembered devices: dwell, ranking, forgetting |
| `src/ui/trend.h` | `CLOSER` / `FARTHER` / `STEADY` from a 6-sample signal ring |
| `src/main.cpp` | scan → classify → score → history → draw (plus `--replay`, `--history`, `--fake-clock`, `--frames`, `--fb-test`, `--version`) |
| `scripts/probe-capabilities.sh` | capability probe — the probe body only reads; `--boot` stages an rcS one-shot, makes ADB persist and reboots (`--adb` / `--boot` / `--fetch`) |
| `scripts/oe_deploy.sh` | build → install boot hook → reboot → status → panel capture |
| `scripts/eyespy.initd` | `/etc/init.d/eyespy`, started by rcS |
| `scripts/fb_show.py` | decode a `/dev/fb0` slice into a PNG + colour counts (stdlib only) |
| `scripts/make_panel_gif.py` | frames → animated GIF89a for the README (stdlib only, `--selftest`) |
| `scripts/img2rgb565.py` | PNG → boot-screen blob (stdlib only, `--selftest`) |
| `scripts/opsec_lint.py` | fails `make check` on capture-shaped data: a real address or network name in the tree (rule 9) |
| `scripts/oe_at.py` | privileged one-shot over `AT+SYSCMD` |
| `test/` | host test suite + `fixtures/` — synthetic `iw scan` dumps: documentation addresses (`02:00:5e:00:53:xx`) and invented SSIDs, never a capture (AGENTS.md rule 9) |
| `tools/arm-cross/` | ARMv7 cross toolchain image (`make cross-image`) |
| `.github/workflows/` | `ci.yml` (test · lint · reproducible demos) and `release.yml` (tag → artifacts) |
| `docs/` | [architecture](docs/architecture.md) · [decisions](docs/decisions.md) · [on-device record](docs/ondevice-unit-a.md) · [tarball install](docs/install-release.md) |

## Roadmap

| | Milestone | State |
| --- | --- | --- |
| 1 | **Probe** a unit; record the capability matrix | ✅ done — `unit-a` |
| 2 | **Install path** — `/etc/init.d/eyespy` **and** `/etc/rcS.d/S99eyespy`, so rcS gives the daemon `CAP_NET_ADMIN` | ✅ done — survives a reboot, recovers from a stale pid file |
| 3 | **Cross-compile** for ARMv7 and run it on a unit | ✅ done — static ~500 KB binary, real scans, panel captured |
| 4 | **Ship it** — versioned artifact, CI, release | ✅ done — v1.0.0, `make dist`, `release.yml` |
| 5 | **Dwell and history** — a ring of recent detections, so the panel can age one instead of forgetting it | ✅ done — **v1.2.0**: `--history N`, two new demo states; ring eviction corrected in **v1.2.1** |
| 6 | **Release** — tag, ARMv7 tarball, SHA-256 | ✅ done — `orbic-eyespy-1.2.2-armv7.tar.gz`; the ARM binary's 12 demo frames are byte-identical to the host renderer's |
| 7 | **BLE** and **monitor mode** | ⛔ closed by measurement — re-open only with a probe that contradicts it |

*Next:* an **episode log** — writing what was detected to `/data/eyespy/episodes.log`, so a
camera can be reviewed after the fact instead of only while it is on the glass.

This repository's history starts at **v1.2.0**: the trees before it were exploration, and a
detector should ship exactly the code that runs on the unit, so the history was restarted
rather than rewritten. The reasoning those commits carried lives in
[`docs/decisions.md`](docs/decisions.md) (ADR-0001…0013) and
[`docs/ondevice-unit-a.md`](docs/ondevice-unit-a.md), where it can be checked against
the code instead of trusted as commit prose.

## Licence

Apache-2.0 — see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE) for the portions derived from
eye-spy.
