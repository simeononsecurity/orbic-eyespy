# On-device record — `unit-a`

Raw evidence for the first working run. Everything below was run against the
physical unit on 2026-12-08; nothing here is a projection. The companion probe
transcript is [`probe-unit-a.txt`](probe-unit-a.txt).

![live CLEAR panel](img/panel-live-clear.png)

## 1. Cross-compile

macOS has no supported `arm-linux-gnueabihf-g++`, and the toolchain vendored in
DagShell (`gcc_mac/`) is missing `lib/gcc/<triple>/<ver>/include`, so it cannot
compile C **or** C++ (`stddef.h: No such file or directory`). `make arm` therefore
uses Debian's cross compiler in a container, built once by `make cross-image`:

```
$ make arm
cross: using container orbic-eyespy-cross (make cross-image if missing)
cross: build/orbic-eyespy-arm: ELF 32-bit LSB executable, ARM, EABI5 version 1
       (GNU/Linux), statically linked, for GNU/Linux 3.2.0, not stripped
cross: size 528016 bytes
```

The image's own build step refuses to exist unless a static C++ binary links, so a
broken toolchain fails at image build, not at deploy.

## 2. Same binary, two capability sets

Escalated ADB shell (`rootshell`, uid 0, `CapEff = 0xc0`):

```
[eyespy] orbic-eyespy starting  (phase=WIFI  iface=wlan1)
[eyespy] scan failed on wlan1 — no `iw`, or no CAP_NET_ADMIN (an ADB shell never
         has it; start from /etc/rcS.d)
```

Started by the rcS hook (`init` capability set), same file:

```
[eyespy] orbic-eyespy starting  (phase=WIFI  iface=wlan1)
[eyespy] panel: bottom half of /dev/fb0
[eyespy] status  score=0  CLEAR  phase=WIFI  aps=29  alerts=0 cautions=0
[eyespy] status  score=0  CLEAR  phase=WIFI  aps=31  alerts=0 cautions=0
[eyespy] status  score=0  CLEAR  phase=WIFI  aps=41  alerts=0 cautions=0
```

Live AP counts over one session: 27, 28, 29, 30, 31, 32, 41. That is the whole
argument for ADR-0007 in seven lines of log.

## 3. The panel actually holds the pixels

Captured with `dd` from `/dev/fb0` at byte 16384 (row 64 of a 128×128×16 panel) and
decoded by `scripts/fb_show.py`:

```
fb_show: build/fb_live.raw -> 128x64, 16384 bytes
fb_show: 4181 lit pixels = 51.0% of the slice
  rgb(0, 255, 0)    4028 px      <- the CLEAR band, 32 rows
  rgb(0, 0, 0)      4011 px
  rgb(255, 255, 255) 153 px      <- "CLEAR" + type / address / tally lines
```

## 4. ALERT, on the real glass

This location has no cameras, so the ALERT path is driven with
`--replay test/fixtures/iw_scan_flock.txt`: identical parse → classify → score →
render, fed a captured-format scan instead of a live radio.

```
$ ./build/orbic-eyespy --once --no-fb --replay test/fixtures/iw_scan_flock.txt
[eyespy] +6 (Flock-FW-MAC)  score=6
[eyespy] status  score=6  ALERT  phase=WIFI  aps=3  alerts=1 cautions=0
```

On the unit, `--frames 5 --steady --keep-frame` then a capture:

```
fb_show: 4569 lit pixels = 55.8% of the slice
  rgb(255, 0, 0)     4217 px     <- the ALERT band
  rgb(0, 0, 0)       3623 px
  rgb(255, 255, 255)  352 px     <- "ALERT" in the band + three lines below
```

![ALERT panel](img/panel-alert.png)

## 5. Five traps that cost real time

1. **`adb push` files are uid 2000, and uid 0 cannot chmod them** — `CapEff` has no
   `CAP_FOWNER`. Install pushes to a scratch name and `cp`s it into place as root so
   the running binary is `root:root 755`.
2. **Backgrounding a process from an `adb shell` does not keep it alive.** A daemon
   started with `cmd &` dies within seconds of the session ending, and because it
   exits cleanly it runs `oe_fb_clear()` on the way out — which looks exactly like a
   compositor that draws nothing. Only rcS-started instances persist.
3. **A stale pid file survives reboots and pids get reused.** `kill -0` then reports
   "already running" for an unrelated process and the hook skips its own start. The
   init script now also matches `orbic-eyespy` in `/proc/<pid>/cmdline`.
4. **`kill -0` is not a liveness check.** The same oracle also lies in the other
   direction: from a plain `adb shell` (uid 2000) it returns `EPERM` for a healthy
   root daemon, so `status` printed "not running" for pid 524 *while that pid was
   scanning*, and `start` would have launched a second copy beside it:

   ```
   $ kill -0 524
   sh: can't kill pid 524: Operation not permitted
   $ tr '\0' ' ' < /proc/524/cmdline
   /data/eyespy/orbic-eyespy                      # alive and well
   ```

   Liveness is now answered by `/proc/<pid>` plus its `cmdline`, and `stop` reports a
   refused signal instead of claiming success. It cost the same evening twice, because
   the second time it looked like the daemon had failed to start after a reboot.
5. **A capture can lie.** Twice the "black panel" was a stale pulled file and once it
   was a post-exit clear. `--fb-test` (compose → write → read back → verdict inside
   the daemon) is what turned guesswork into an answer: `composed 4921/16384 nz,
   wrote=1, readback=00 f8 00 f8` — `0xF800` is red, the ALERT band, held by the
   driver.

## 6. A fresh install, and the boot race it exposed

The documented path was run end to end — `--uninstall`, then `--install` — because a
procedure that has never been executed in full is not a procedure. It failed the
first time, in a way worth recording.

`--install` rebooted, waited, saw the daemon in `ps`, printed "running", and reported
success. The log said every scan for the next 40 s failed:

```
[eyespy] scan failed on wlan1 — no `iw`, or no CAP_NET_ADMIN ...
[eyespy] scan failed on wlan1 — no `iw`, or no CAP_NET_ADMIN ...
   (x15, one per cycle)
[eyespy] status  score=0  CLEAR  phase=WIFI  aps=40  ...
```

**rcS runs this hook before `wlan1` is up.** The first ~15 s of every boot fail, and
it is a race, not a fault: on the same boot the scans recover by themselves and reach
29–41 APs. The install script had three defects around this, all fixed:

| Symptom | Cause | Fix |
| --- | --- | --- |
| "verified" on a device that had not rebooted | `adb wait-for-device` returns instantly; the old session is still alive | gate on `/proc/uptime < 120` — only the new boot has a small uptime |
| "verified" while every scan failed | the check was `ps`, which cannot tell a working daemon from a starved one | wait for a status line with `aps=[1-9]`, echo `yes` from the device rather than trusting a grep exit code |
| reinstall over a running daemon | `cp` over a live binary is `ETXTBSY` | stop the daemon (as root) before staging |

The daemon side changed too: a failure now logs **once per streak**, retries on a 1 s
cadence instead of a 5 s display cycle, and announces recovery:

```
[eyespy] orbic-eyespy starting  (phase=WIFI  iface=wlan1)
[eyespy] panel: bottom half of /dev/fb0
[eyespy] scan failed on wlan1 — no `iw`, or no CAP_NET_ADMIN (an ADB shell never has it; start from /etc/rcS.d)
[eyespy] +2 (Cam-SSID)  score=2
[eyespy] scan ok on wlan1 after 15 failed attempts
[eyespy] status  score=2  CLEAR  phase=WIFI  aps=39  alerts=0 cautions=0
```

Fifteen lines became two, and the panel is live ~25 s sooner because the retry no
longer waits out a whole display cycle.

## 7. Photographing a panel that blinks

The ALERT band blinks at 1 Hz by design, and that makes a capture a coin flip. Two
separate runs of six frames — 2 s apart and 1.1 s apart — came back dark every single
time, which reads as a renderer that never lights the band. `OE_FB_DEBUG=1` disproved
that in one line:

```
[eyespy] fb: composed 4921/16384 nz, wrote=1, readback=00 f8 00 f8   <- lit
[eyespy] fb: composed 707/16384 nz, wrote=1, readback=00 00 00 00    <- dark
```

`--steady` now freezes the blink lit, so the documented ALERT image is reproducible:
`rgb(255,0,0)` 4217 px, white 352 px, every time.

## 8. The boot screen, and the daemon that paints over it

The bottom half now shows an image from daemon start until the first successful scan,
which on this unit is the ~15 s boot race of §6. Three captures were needed to get
one that showed our pixels, and each failure taught something:

1. **First capture, taken ~20 s after the reboot:** the CLEAR band
   (`rgb(0,255,0)` 4028 px + 153 white). The window had already closed — the daemon
   logs the ordering exactly:

   ```
   [eyespy] splash: /data/eyespy/splash.raw 64x64
   [eyespy] scan failed on wlan1 — no `iw`, or no CAP_NET_ADMIN …
   [eyespy] scan ok on wlan1 after 15 failed attempts
   [eyespy] splash: done — first scan
   [eyespy] status  score=0  CLEAR  phase=WIFI  aps=38
   ```

2. **Second capture, ten frames inside the window:** all ten identical, 94 colours,
   anti-aliased text and a rounded-square logo — *not* our 1-bit font. It decoded to
   "Rayhunter / happy hacking". RayHunter's `service.log` puts `Starting UI` at
   `2026-12-09T01:52:39Z`, i.e. 4 s into the boot and after our one-shot paint. Their
   UI writes the whole 128×128 frame at startup, so a boot screen painted once loses
   the exact window it exists to fill. The daemon now repaints at 1 Hz while scans
   fail.

3. **Third capture, with the window held open deliberately**
   (`--splash-hold 600 --frames 4 --keep-frame` from an ADB shell, after `--stop`):
   ours, verified against the blob rather than by eye — the 64×64 logo matches
   `build/splash.raw` **4096/4096 px at x=2,y=0**, with `EYESPY` in
   `rgb(255,255,255)` and `STARTING` in `rgb(0,255,0)` beside it. 223 distinct
   colours, because a photo is not a 2-colour band.

![boot screen](img/panel-boot.png)

Two practical notes for the next person: the splash survives on the glass after the
process exits only with `--keep-frame` (a clean exit clears the panel, §5), and a
capture taken in a *separate* `adb` round-trip a few seconds later can come back
black even though the run painted — `--fb-test` in between is what distinguishes "our
write never landed" (it did: `16384 non-zero, first=e0 07`) from "the capture was
late". Same lesson as ADR-0008, one layer down: trust a read-back, not a sequence of

## 9. v1.1.0: the six-line panel, on the glass

The v1.1.0 layout (ADR-0011) was cut with no unit attached, so it shipped with the
composition proven on a host and nothing else. Re-deployed 2026-12-09 with the unit on
the desk:

```
$ ./scripts/oe_deploy.sh --install
== staging binary ==
-rwxr-xr-x    1 root     root        537696 /data/eyespy/orbic-eyespy
$ adb shell "rootshell -c '/data/eyespy/orbic-eyespy --version'"
orbic-eyespy 1.1.0
[eyespy] status  score=0  CLEAR  phase=WIFI  aps=26  alerts=0 cautions=0
$ ./scripts/oe_deploy.sh --fb
fb_show: build/fb_bottom.raw -> 128x64, 16384 bytes
fb_show: 1936 lit pixels = 23.6% of the slice
  rgb(0, 0, 0)        6256 px
  rgb(0, 255, 0)       967 px
  rgb(132, 134, 132)   479 px
  rgb(198, 199, 198)   229 px
  rgb(255, 255, 0)     143 px
  rgb(255, 0, 0)       118 px
```

The band is `128x9 = 1152` px: 967 green plus 185 black glyph pixels. Nine rows, on the
glass, not 32.

Rather than eyeball it, the capture was diffed against the demo frame the renderer had
already produced for the same state (`build/demo/clear/frame_000.raw`):

```
colour set identical:                True
rows with identical ink count:       58 / 64
rows that differ:                    11-17
differing columns:                   92-102
```

Rows 11–17 are the first text line and columns 92–102 are the two digit cells of
`APS:26` (glass) versus `APS:41` (fixture). Nothing else moved: same colours, same
band, same six lines, same glyph positions. Only the number the radio actually measured
differs — which is the strongest claim available without a camera, and the one the
release note needed.

## 10. Bluetooth: closed by measurement, not by missing tools

The earlier probe answered "is there Bluetooth?" by listing `/dev/hci*` and `hcitool`,
which proves nothing about the radio — an image can ship every tool and have no
hardware. So the probe now asks the kernel (2026-12-09, `rootshell`, read-only):

```
=== kernel BT subsystem (the hard blocker) ===
# CONFIG_BT is not set
=== transport: a QCA combo part's BT side is a UART (ttyHS*) or an SDIO function ===
msm_serial_hs        /dev/ttyHS    247 0-255 serial
no ttyHS* instance (driver may be registered with no UART bound to BT)
/sys/bus/sdio/devices/mmc0:0001:1
    DRIVER=cnss_ar6k_wlan
    SDIO_ID=0271:0701
=== firmware staged for BT (blobs + calibration NVM) ===
bdwlan30.bin  qwlan30.bin  otp30.bin  utf30.bin  wlan        (all WLAN)
no /lib/firmware/bt directory
verdict: BLE is IMPOSSIBLE on this image -- the kernel has no BT subsystem
```

Three independent blockers, any one of them sufficient:

1. **No BT subsystem in the kernel.** `# CONFIG_BT is not set`, nothing in `/lib/modules`
   and nothing in `lsmod` — this kernel cannot speak HCI at all, no matter what runs in
   userspace.
2. **No transport instanced.** One SDIO function exists and is bound to
   `cnss_ar6k_wlan`. The `msm_serial_hs` driver *is* registered (`/proc/tty/drivers`,
   `/dev/ttyHS 247`), which is the UART a QCA BT side would attach to, but no `ttyHS*`
   device is created — nothing is wired, powered or DT-described for BT.
3. **No BT firmware staged.** `/lib/firmware` holds `bdwlan*`/`qwlan*`/`otp*`/`utf*`
   (WLAN) and no BT blobs or calibration NVM at all.

None of that is reachable from userspace: `hcitool`/`btmgmt` need `hci0`, and `hci0`
needs a kernel stack plus a transport plus firmware. Getting BLE would mean rebuilding
the kernel (`CONFIG_BT` + a transport), enabling the BT UART in the device tree with its
power GPIO, and sourcing the part's BT firmware and NVM — a firmware project on a
signed MDM9607 image, not a feature branch. The engines stay behind `-DOE_ENABLE_BLE`
(ADR-0001), and the coverage gap is now a measured fact rather than an absence of
tools.

**One correction that came out of the same dmesg.** The WLAN driver reports
`Host SW:4.0.11.205G, FW:0.0.0.9, HW:QCA93x7_REV1_1` with ramdump `subsys:'AR6320'`,
where these notes have said **QCA6174**. Both are Qualcomm WiFi+BT combo parts of the
same family, so nothing downstream changes (and the BT verdict is identical either way,
because the BT side is a UART that this kernel never instances) — but the driver's own
string is the better evidence and is recorded here rather than overwritten, since which
silicon a given RC400L revision carries is exactly the kind of fact that gets asserted
from memory.

commands you believe happened in order.
