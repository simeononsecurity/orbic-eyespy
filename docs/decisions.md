# Decisions

Architecture decision records for orbic-eyespy. Each states the **why**, because
the code is readable but the constraints are not. Records are superseded, never
deleted.

---

## ADR-0001 — WiFi-first; BLE is probe-gated behind a compile flag

**Status:** accepted — **resolved by measurement, see Evidence**

**Context.** The RC400L's QCA6174 is a WiFi + Bluetooth 4.1 combo part, so BLE is
*physically* present. But nothing on this firmware has ever brought Bluetooth up:
the MDM image ships no `hcitool`, `btmgmt` or `bluetoothctl`, and the one project
that does BLE on an RC400L — DagShell — outsources scanning to a Raspberry Pi
companion running `hcitool lescan`. Thirteen of Eye Spy's twenty-two engines
(Axon, Flock BLE, AirTag/SmartTag/Tile, BLE drones, Raven GATT, iBeacon) need a
BLE radio we have not yet proven exists as an `hci0`.

**Decision.** Phase 0 implements **WiFi engines 14–22 only** and keeps every BLE
engine behind `-DOE_ENABLE_BLE`, off by default. `scripts/probe-capabilities.sh`
is the gate: it reports whether `/sys/class/bluetooth`, `/dev/hci*` and any
`hcitool`/`btmgmt` exist, plus what the kernel says about the BT side of the combo
chip. BLE is committed to only after that output is in hand.

**Consequences.** The product ships useful — a Flock/ALPR/camera detector —
without waiting on an unproven radio. The BLE weights are already declared in
`src/score/es_score.h`, so enabling BLE adds engines and a phase, not a second set
of numbers. The cost is that the headline "AirTag following you" case is absent
until the probe says otherwise.

**Evidence — probe, `unit-a`, 2026-12-08.** Bluetooth is *absent from the
image*, not merely unstarted: no `/sys/class/bluetooth`, no `/dev/hci*` node, and
none of `hcitool`/`btmgmt`/`bluetoothctl`/`hciconfig`. The combo chip's BT side is
never brought up by this firmware, exactly as DagShell's Pi companion implies.
**BLE engines 1–13 are dropped, not deferred**; `-DOE_ENABLE_BLE` stays in the
tree as the flag a future firmware/rootfs change would re-open, but nothing ships
behind it. Re-open only with a new probe showing an `hci0`.

**Evidence — second probe, same unit, 2026-12-09 — this closes it.** The first probe
answered the question with missing files and missing tools, which is weak evidence: an
image can ship every tool and still have no radio. Asking the kernel instead gives three
*independent* blockers, any one of which is sufficient:

1. `# CONFIG_BT is not set` in `/proc/config.gz`. Nothing BT-shaped in `/lib/modules`, and
   `lsmod` shows only `wlan` and the `shortcut_fe_*` modules. This kernel cannot speak HCI.
2. No transport is instanced. There is exactly one SDIO function (`mmc0:0001:1`,
   `SDIO_ID=0271:0701`) and it is bound to `cnss_ar6k_wlan`. The `msm_serial_hs` driver —
   the UART a QCA BT side would attach to — *is* registered (`/proc/tty/drivers`,
   `/dev/ttyHS 247`), but no `ttyHS*` device exists, so nothing is wired, powered or
   DT-described for BT.
3. No BT firmware is staged. `/lib/firmware` carries `bdwlan*`/`qwlan*`/`otp*`/`utf*`
   (all WLAN) and there is no `/lib/firmware/bt`, so even a rebuilt kernel would have no
   patchram or calibration NVM to load.

Userspace cannot reach past any of those: `hcitool`/`btmgmt` need `hci0`, and `hci0` needs
kernel stack + transport + firmware. Enabling BLE would therefore mean rebuilding the
kernel with `CONFIG_BT` and a transport, enabling the BT UART and its power GPIO in the
device tree, and sourcing the part's BT firmware and NVM — a firmware project on a signed
MDM9607 image. `scripts/probe-capabilities.sh` now runs exactly these checks and prints a
`verdict:` line, so the next person gets the answer in one command instead of an afternoon
of `ls`. The engines stay dropped, and this gap is now a measured fact rather than an
absence of tools. Full transcript: `docs/ondevice-unit-a.md` §10.

The same dmesg also corrected the part name: the WLAN driver reports
`HW:QCA93x7_REV1_1` where this record and the README have said QCA6174. Both are Qualcomm
WiFi+BT combo parts of the same family, so the verdict does not change — the BT side is a
UART either way, and this kernel does not instance it.

---

## ADR-0002 — Port `es_detect.h` verbatim; keep policy elsewhere

**Status:** accepted

**Context.** Eye Spy's `es_detect.h` is deliberately hardware-free: pure tables
plus pure matchers, no ESP-IDF, no globals, no side effects. Re-typing 35 Flock
OUIs, 31 camera OUIs and the shape matchers would be a transcription exercise with
a high error rate and no upside.

**Decision.** Copy `src/detect/es_detect.h` and
`src/detect/generated/es_signatures_generated.h` **unmodified**, preserving the
`generated/` include path so the file needs no edit. All *policy* — which engine
wins when several match one AP — lives in `src/detect_engines.cpp`.

**Consequences.** The file is provably portable: it compiles on a host with
`c++ -std=c++17 -fsyntax-only` (verified before the port). Upstream signature
changes can be re-copied as a diff, not a rewrite. Attribution is carried in
`NOTICE`, as Apache-2.0 §4 requires. The cost is a C++ translation unit for
anything that includes it, which is why the daemon is built as C++.

---

## ADR-0003 — Compose the bottom half of `/dev/fb0`, never a full frame

**Status:** accepted — **confirmed on hardware**

**Context.** RayHunter owns this screen: it writes a colour-coded 2-px status bar
at row 0 of the same 128×128 RGB565 framebuffer, once a second, by writing the
whole frame. A second writer that also wrote whole frames would erase that bar
every second. The panel is 128×128×2 B = 256 B per row, so the bottom half is a
contiguous 16 384-byte region starting at byte 16 384.

**Decision.** Render only the bottom half and commit it with
`pwrite(fd, buf, 16384, 16384)`. Derive the geometry from
`/sys/class/graphics/fb0/{virtual_size,bits_per_pixel}` rather than hardcoding
128×128. If the framebuffer is unavailable or not 16 bpp, run headless instead of
fighting for the screen.

**Consequences.** Two daemons coexist with no coordination and no configuration.
The open risk is whether this kernel honours seek+write on a framebuffer char
device; `probe-capabilities.sh` answers it with a read-only `dd … skip=1`. If
partial writes are refused, this ADR is superseded by a single compositor that
draws both bands.

**Evidence — probe, `unit-a`.** `/sys/class/graphics/fb0/name` is
`fb_st7735s`, `virtual_size` is `128,128`, `bits_per_pixel` is `16`, and
`dd if=/dev/fb0 bs=16384 skip=1 count=1` succeeds — so the seek-and-write the
bottom-half compositor depends on is available. The 128×128×2 geometry and the
16384-byte offset are facts, not assumptions.

---

## ADR-0004 — Emit eye-spy's serial record format

**Status:** accepted

**Context.** Eye Spy already has a versioned wire format
(`protocol/eyespy-serial-v1.schema.json`), fixtures, and a Python API
(`api/eyespy.py`) that replays captured logs into a session store, dashboard and
security pipeline. That tooling cost real effort and is not device-specific.

**Decision.** Print the same `[eyespy] +5 (Flock-cam-OUI)  score=5` records to
stdout, line-buffered, so a piped log is live and replayable by existing tooling
with no translation layer.

**Consequences.** The Orbic inherits Eye Spy's analysis stack for free. The
obligation is to not drift: a new record shape must be added to the schema and the
fixtures, not invented in `main.cpp`.

---

## ADR-0005 — Score weights are copied verbatim; do not retune

**Status:** accepted

**Context.** A device that reports ALERT on a weak signal trains the user to ignore
alerts — the failure mode Eye Spy's scoring exists to prevent. The weights were
tuned in the field.

**Decision.** Every constant in `src/score/es_score.h` — `SCORE_ALERT`,
`SCORE_CAUTION`, the `PTS_*` table, the 60 s decay, the 120 s re-score cooldown,
the 2-minute tally decay and the 15 s hold — is a copy of `es_confidence.h`,
`activity_counts.h` and `alert_hold.h`, commented as such.

**Consequences.** The two implementations are diffable, and a unit scoring 6 on an
M5Stack scores 6 on an Orbic. Changing a weight means changing both, on purpose,
with field evidence.

---

## ADR-0006 — One WiFi primitive in Phase 0: `iw dev <iface> scan`

**Status:** accepted

**Context.** Active scan yields BSSID, SSID and RSSI — everything engines 14–21
need — and it is the primitive already proven on this hardware by DagShell
(`iw dev wlan1 scan`, with `ifconfig wlan1 up` first). Monitor mode would add only
engine 22 (drone NaN frames) and is not known to work on the vendor ath10k build.

**Decision.** Phase 0 depends on `iw` and nothing else for radio access. Scanning
uses a spare VAP (`wlan1`) so the hotspot on `wlan0` keeps serving clients.
Monitor-mode sniffing stays a probe-gated follow-up.

**Consequences.** No raw sockets and no capability beyond what RayHunter already
needs. An active scan costs a brief radio blip that the existing wardriving
feature already accepts. Engine 22 is deferred, not lost — see the second
evidence note.

**Evidence — probe, `unit-a`.** `ifconfig wlan1 up` then
`iw dev wlan1 scan` returns **31 BSS entries with SSIDs**, so the primitive works
and `wlan1` is the right VAP (`wlan0` is UP and bridged to `bridge0` by
`hostapd -B /tmp/hostapd_wlan0.conf`, so it is the hotspot). Monitor mode,
however, is **not available at all**: `iw phy0 info` lists only IBSS, managed, AP,
P2P-client and P2P-GO. Engine 22 is therefore dropped for this driver build, not
deferred — it is a driver limitation, not a permissions or interface-state one.

---

## ADR-0007 — Radio work runs from the boot path or the AT channel, never from ADB

**Status:** accepted — **measured, and it reshaped the install path**

**Context.** `rootshell` from an ADB shell reports `CapEff = CapPrm = CapBnd =
0xc0` — `CAP_SETUID|CAP_SETGID` only — while `init` (pid 1) reports
`0x3fffffffff`. Being uid 0 is therefore not enough: `ip link set wlan1 up`,
`iw dev wlan1 set type managed`, `iw dev wlan1 scan` and
`iw phy0 interface add … type managed` all fail with `Operation not permitted`,
and so does `reboot -f`. The bounding set cannot be raised, so no trick inside an
ADB session will ever fix this.

Two contexts *do* carry init's capability set: **`/etc/rcS.d/S??*` boot scripts**,
and **`AT+SYSCMD`**, which the modem daemon services from init. A `sh` launched by
`AT+SYSCMD` scans successfully and writes its output root-owned to `/data`.

**Decision.** The daemon is started by an rcS boot script and never launched from
an ADB or SSH session. Host-side privileged one-shots go over the AT channel
(`scripts/oe_at.py`, reusing `orbic-firmware-manager`'s AT plumbing); the ADB
session is used only for file transfer, log reading and driving those two paths.

**Consequences.** Install is **two** files, not one: `/etc/init.d/eyespy` *and* the
`/etc/rcS.d/S99eyespy` symlink that makes rcS run it — a bare `/etc/init.d` file
silently never executes, which cost a reboot to discover. Phase 0's radio is
confirmed real (scan from a boot script returned 31 BSS entries; from `AT+SYSCMD`,
23). Two more traps for the install path: `reboot -f` is `EPERM` from a uid-0 ADB
shell — the forced form needs `CAP_SYS_BOOT`, which `0xc0` lacks, so it is
refused rather than silently ignored — so plain `reboot` is the form the install
path uses. (From the AT channel the same `reboot -f` *does* work and drops the
gadget at once; that is `orbic-firmware-manager`'s form, not ours.) And `/tmp`
is wiped on boot while `/data/local/tmp` does not exist at all, so anything
staged for a reboot goes under `/data`.



## ADR-0008 — The panel's output is verified by reading it back, not by the log

**Status:** accepted — **measured on `unit-a`, after being wrong about it once**

**Context.** The first on-device runs produced a daemon that logged a healthy cycle
and a capture that was entirely black. Three independent things can produce that,
and they look identical from the host: (a) the compositor composes nothing, (b) the
write does not reach the driver, (c) the capture is not what the panel held. All
three were hit here — a stale pulled file, a capture taken after a clean exit had
run `oe_fb_clear()`, and a decoder with the RGB565 byte order backwards (which made
a green CLEAR band read as `rgb(231,0,57)` and sent the investigation the wrong way
for a while). The write path itself was never broken: `pwrite` at byte 16384 lands
and the driver keeps the pixels.

**Decision.** Panel correctness is established by reading the panel, in this order,
and never by a log line:

1. `--fb-test` composes, writes, reads back through `/dev/fb0` and prints a verdict
   from inside the daemon (`composed 4921/16384 nz, wrote=1, readback=00 f8 00 f8`).
   `0xF800` is red; that single line separates (a) from (b).
2. `scripts/fb_show.py` decodes a captured slice into a PNG plus colour counts, so
   the measured colours can be compared with what `severity_color()` should have
   written.
3. A capture is only trusted when the daemon is demonstrably alive at capture time
   (a foreground run, or the rcS-started instance), or when `--keep-frame` pinned the
   last frame deliberately.

`--frames N` and `--replay FILE` exist for this: they make a run bounded and
repeatable, so the panel can be driven to CLEAR or ALERT on a unit that has nothing
to detect, without inventing an access point on the air.

**Consequences.** The decoded captures in [`ondevice-unit-a.md`](ondevice-unit-a.md)
are the evidence of record for the panel: CLEAR = `rgb(0,255,0)` × 4028 px plus 153
white text px; ALERT = `rgb(255,0,0)` × 4217 px plus 352 white px. The fixture behind
the ALERT capture (`test/fixtures/iw_scan_flock.txt`) is also a unit test, so the demo
cannot drift away from the code. Writing the bottom half stays a `pwrite` at
`h/2 × stride`; the top half is never touched, which is what lets RayHunter keep
row 0 without either daemon knowing the other exists. A clean exit clears the panel,
because a dead daemon must not leave an ALERT on the glass; `--keep-frame` opts out.

**Amendment (same session, after running the documented path end to end).** Two more
ways to be wrong about the panel turned up, and both are now prevented in code rather
than in prose:

- **A blinking panel cannot be photographed by chance.** The ALERT band blinks at
  1 Hz, and two six-frame capture runs landed on the dark phase every time, which
  looks identical to a renderer that never fills the band. `--steady` freezes it lit;
  the documented ALERT image is now reproducible to the pixel.
- **"The daemon is running" is not "the daemon is working".** rcS starts the hook
  before `wlan1` is up, so the first ~15 s of every boot fail to scan, and `ps` cannot
  tell that state from a healthy one. `oe_deploy.sh --install` therefore refuses to
  report success until a status line with `aps=[1-9]` exists, and it proves it is
  looking at the boot it caused by requiring `/proc/uptime < 120` — `adb
  wait-for-device` returns instantly after a reboot and once "verified" a device that
  had not restarted at all.

Both checks are the same idea applied twice: make the verification depend on evidence
produced by the thing being verified, not on the absence of an error.

## ADR-0009 — The boot screen is a staged asset, and it repaints until the radio is up

**Status:** accepted — **measured on `unit-a`**

**Context.** RayHunter customises its "startup screen" through `ui_level` in
`config.toml` (`Subtle`, `Demo`, `EffLogo`, `HighVisibility`, `TransFlag`), where the
images are `include_dir!`-embedded from `daemon/images/` — so a different logo is a
rebuild and a reflash of the daemon. On this device the panel is also contested
during boot: RayHunter starts its UI a few seconds in and paints the whole 128×128
frame, which is fine once both daemons have settled (it then only touches rows 0–1,
ADR-0003) but is decisive before that.

Two things were measured while building the equivalent for us:

- the window worth filling is exactly the boot race from ADR-0007, ~15 s of every
  boot between daemon start and the first successful scan;
- a boot screen painted **once** is not there at the end of that window. The first
  capture of this feature decoded to 223 colours and a RayHunter logo with
  "happy hacking" under it — their frame, painted over ours, at
  2026-12-09T01:52:39Z, which is 4 s after `Starting UI` in their `service.log`.

**Decision.** The boot screen is data, not code, and it is a rate race, not a claim:

1. `assets/splash.png` is converted on the host by `scripts/img2rgb565.py` into an
   `OEI1` blob (magic, `u16 w`, `u16 h`, RGB565 little-endian) and staged as
   `/data/eyespy/splash.raw`. The static ARM build stays free of zlib/libpng, and
   changing the logo needs no rebuild.
2. The daemon paints it before the first scan attempt and **repaints it on every
   failed attempt** (1 Hz) until the first scan succeeds, then never again. Whoever
   writes last owns the glass during the boot; at 1 Hz that is us.
3. It is confined to the bottom half like every other frame, so the arrangement with
   RayHunter is unchanged: neither daemon knows the other exists.
4. `--splash FILE`, `--splash-hold N` and `--no-splash` exist because a screen that
   is only visible during a boot race cannot be photographed on demand otherwise —
   the same reason `--steady` exists for the blinking ALERT (ADR-0008).

**Consequences.** `--fb` during the boot window now decodes to our screen: the logo
matches `build/splash.raw` **4096/4096 px** at `x=2,y=0`, with `EYESPY` in
`rgb(255,255,255)` and `STARTING` in `rgb(0,255,0)` beside it. The parser rejects
rather than guesses (bad magic, short or over-long payloads, zero or absurd
dimensions), because a silently black splash is indistinguishable from a broken
daemon. `make check` covers both ends of the pipeline: 16 parser assertions in the
host suite plus 18 in `img2rgb565.py --selftest`, including the little-endian byte
order that `fb_show.py` once had backwards.

The cost accepted: during the boot window we overwrite RayHunter's own splash instead
of sharing the panel with it. That is deliberate — the bottom half is ours (ADR-0003)
— but it is the one place where "compose, never coordinate" produces a visible
contest, so it is written down rather than left to be rediscovered.

## ADR-0010 — Demos and release artifacts are built from the renderer, never captured

**Context.** The README has to show what the panel looks like, and the project ships a
binary to people who have no toolchain. Both invite the same shortcut: photograph the
glass, and build the release on whoever's laptop happens to have a cross compiler. Both
are wrong in ways that are hard to see afterwards. A photograph needs an anonymising
pass that someone will eventually forget, and it cannot be regenerated when a pixel
changes — so the docs drift away from the product silently. A laptop build cannot be
reproduced from a tag, and nothing checks that the binary's version matches it.

**Decision.**

1. `oe_fb_open_virtual(w, h)` composes into memory with no device, and
   `oe_fb_export()` writes the composed bottom half as raw RGB565.
   `--virtual-panel` and `--dump-frames DIR` expose those to a host.
2. `make demo` drives the **real daemon** against the synthetic dumps in
   `test/fixtures/`, then packs the frames with `scripts/make_panel_gif.py` (GIF89a
   written by hand, stdlib only). `docs/img/` is therefore generated, not authored.
3. CI runs `make demo` and fails on any diff in `docs/img/`, so a pixel change and its
   docs update are one commit.
4. Releases are built by `.github/workflows/release.yml` from the tagged tree, and the
   job refuses to publish when `src/main.cpp`'s `kVersion` differs from the tag. The
   binary, boot hook, splash and `SHA256SUMS` ship together twice: as a tarball for
   people, and as a workflow artifact for review.

**Why it is not just tidiness.** The boot-screen PNG regenerated this way is
**byte-identical** to the PNG decoded from a capture taken off real `unit-a` —
same 3906 bytes, same pixels. That is a stronger claim than any screenshot: the
renderer on a laptop and the renderer on the glass agree, so a demo frame is evidence
about the device. Nothing in the animation is a real address, because
`test/fixtures/` is synthetic and is itself a tested input.

**Consequences.** `src/ui/fb.cpp` joined the host test suite (16 new assertions), since
the compositor can now be exercised without hardware: bottom-half-only length, the
`0x07E0`/`0xF800` little-endian byte order, and the rule that the detection text does
not blink with the band. The cost is that a frame can look right on a laptop and still
be wrong on the panel — which is why `--fb-test` and `oe_deploy.sh --fb` stay: the
virtual panel proves the composition, the read-back proves the driver kept it.

## ADR-0011 — The band carries nine rows; the half carries six lines

**Status:** accepted (v1.1.0) — **verified on the glass, `unit-a`, 2026-12-09**

**Context.** v1.0.0's panel was a 32-row severity band, half of the half we own, painted
in one of three colours, with the word `CLEAR`/`CAUTION`/`ALERT` on it and three lines
underneath (`detection label`, `MAC`, `A:1 C:0`). Two problems with that, both only
visible once the thing was on a strap in a bag:

1. **The loudest element carried the least information.** Severity is one of the few
   things an operator reads from colour alone, at a glance, without stopping to read
   text. Spending 23 of its 32 rows re-stating what the colour already says buys
   nothing, while the questions that actually get asked — *is it even scanning? how far
   away is it? is it coming closer? when was the last one?* — had no row at all.
   eye-spy answers all of them on its 320x240 panel (phase, RSSI bars, distance
   estimate, trend arrow, hold countdown, decaying tallies); the port had dropped them
   to fit, and the drop was invisible because nobody had listed what was missing.
2. **A full-width band costs a full-width write.** 32 rows of solid colour is 8 KB of
   the 16 KB half, rewritten on every repaint, for a word.

**Decision.**

1. The band is **9 rows**: the word on the left, and on the right the score
   (`SCORE:6`) — replaced by the hold countdown (`HOLD:12S`) while a critical alert is
   pinned, because "12S" and "6" are two numbers meaning different things and one row
   is not wide enough to disambiguate them. The band remains the only blinking
   element: on ALERT its dark phase blacks the band and the text below does not move,
   so a MAC can be copied off a blinking panel.
2. Six lines below it, each 7 glyph rows with 2 rows of air: `PHASE:WIFI APS:41`, the
   detection label, `MAC <addr>`, `<dBm> <range> <trend>`, `LAST ALERT <age>`,
   `ALERTS:1 CAUTIONS:0`. The rows are pinned by `kLineY` in `src/ui/fb.h`, and the
   host suite asserts that the last glyph row is 62 of 63 so a line cannot grow off the
   bottom, and that every field changes pixels inside its own row span and no other — a
   layout that silently drops a line is the failure being caught.
3. **A line with nothing to say says so.** `NO DETECTIONS`, `MAC --`, `SIGNAL --`,
   `LAST ALERT --`, `APS:--`. A blank row is indistinguishable from a stale or broken
   one, and "no scan has succeeded yet" is a different state from "a quiet street".
4. `oe_fb_render()` takes an `oe_fb_frame_t` instead of eleven positional arguments.
   The struct is not tidiness: this change added three fields (APS count, rssi, trend)
   and a positional signature would have had every existing call site silently
   mis-assigned rather than fail to compile.
5. **The range estimate is tabulated, not computed.** `d = 10 ^ ((-40 - rssi) / 20)`,
   eye-spy's free-space model with its two constants, evaluated at 5 dB steps into a
   13-entry table. A `powf()` call is the only reason this binary — linked `-static` —
   would need libm, and a table is reviewable: every entry is a distance a reader can
   check with a calculator. A bucket takes the stronger signal, so the estimate errs
   toward "closer than this", the direction that does not get anyone hurt. Indoor
   multipath makes real ranges shorter still, so the number is labelled `~` and read as
   a hint.
6. **Every range token is at most 5 characters** (`~1M`, `~100M`, `~1KM`). The line is
   `<dBm> <range>` on the left and the trend word on the right: the widest pair is
   `-100DBM ~1KM` (72 px) + `FARTHER` (42 px) = 114 of 128. A 6-character token pushed
   the trend off the panel at the weakest signals — exactly where "is it closing"
   matters most — which the host suite now sweeps for at every level.
7. **The trend is the caller's, and the ring is host-tested.** `src/ui/trend.h` holds a
   6-sample ring of the displayed device's rssi and reports ±1 only past a 5 dB
   threshold, so a hovering reading does not flicker between words; a dump with no
   signal line is not pushed at all, because "no reading" is not 0 dBm. It is a header
   rather than a daemon-local because the threshold is exactly the constant that gets
   "tuned" into uselessness when the only feedback is watching the glass. `oe_fb_render()`
   itself stays a pure function of the frame it is given, which is what lets the same
   struct be replayed into a demo GIF.

**Consequences.** The panel went from four elements to seven in the same 64 rows, and
the band's repaint dropped from 8 KB to 2.3 KB. The band still carries the at-a-glance
channel, so nothing about the colour contract changed. The host suite grew to 143
assertions, including the row spans above, the three formatters
(`~1M`/`~10M`/`~56M`/`~1KM` and their clamps, `0:04`/`1:02:05`, and
`CLOSER`/`FARTHER`/`STEADY`), the `~` glyph, and the trend ring's deadband, window
turnover and refusal to accept a missing reading as `0 dBm`.

One cost and one lesson, recorded rather than hidden. The layout shipped before it was
photographed — it was cut with no unit attached — so the first capture was also the first
proof. When the unit came back, the panel was diffed against the demo frame for the same
state: identical colour set, identical ink on 58 of 64 rows, and the six rows that differ
are the two digit cells of `APS:26` on the glass versus `APS:41` in the fixture. Same
band, same six lines, same glyph positions — only the number the radio measured differs.
That is the claim the demo pipeline was built to make possible (ADR-0010), and it holds
down to the pixel.

The lesson is the `~` glyph: unsupported characters fall through to a blank, so `~18M`
rendered as `18M` — a missing glyph turning an estimate into a measurement. The fallback
is still silent for the rest of the charset (the panel prints only labels it controls),
but the tilde specifically now has a test, and the font is the file to check when a
character goes missing from the glass.

## ADR-0012 — The panel remembers devices; liveness is counted in scans

**Status:** accepted (v1.2.0; ring eviction corrected in v1.2.1) — demo-verified; not yet
photographed on the glass

**Context.** The v1.1.0 panel described *the last thing scored* and nothing else, which
fails in the two ways a detection panel must not:

1. **It forgets.** A camera that drops out of one scan (it turned away, the scan missed
   it, it went to sleep) took the panel straight back to `NO DETECTIONS`. A person who
   looked three seconds later saw a reassuring green half that had just been red, with
   nothing on it to say anything had happened.
2. **It flickers.** Two triggers in one scan overwrite each other, so the panel named
   whichever one the loop classified last rather than the most serious thing present —
   `Cam-SSID` after `Flock-FW-MAC`, purely by ordering.

Both are visible in a bag, not in a test, which is why they survived v1.1.0: the units
that would have shown them were photographed in places with nothing to detect.

**Decision.**

1. **A ring of devices, not events.** `src/ui/history.h` keys on the address, holds the
   strongest trigger that device has matched in the current episode, its first and last
   sighting, and how many scans have seen it. `--history N` sizes the ring (default
   **8**, ceiling **12**); `--history 0` restores the 1.1.0 panel exactly, so the old
   behaviour stays reproducible rather than becoming folklore.
2. **Liveness is a scan, not a window.** An entry is live iff `last_cycle == cycle`, and
   `begin_cycle()` is called only for a scan that *returned*. A device a later scan does
   not see becomes a memory the instant that scan lands — no 7-second grace, no window to
   tune. A *failed* scan is the absence of news, not news of absence: it must never turn a
   live device into a memory, which is why the cycle is bumped in the success path only.
3. **Ranking is live → weight → newest.** A device in front of you beats a memory, and
   among several live ones the heaviest trigger wins, so the panel names the thing worth
   acting on. Equal weight keeps the first label, so two engines cannot take turns
   repainting the line.
4. **Dwell, and a frozen dwell.** `SEEN 1:12` grows with the clock while the device is
   live and *stops* at `last_ms` once it is a memory: a memory cannot keep ageing into a
   longer visit. A gap of more than 20 s starts a new episode, so a camera that vanished
   and came back is a second visit — longer than the 15 s hold, shorter than the 60 s decay.
5. **Forget after 5 minutes; evict the weakest.** A memory survives 5 min (long enough to
   glance at the panel after the fact, short enough that yesterday's camera is not still on
   it). On a full ring the weakest trigger goes first, oldest first, so a wall of cheap
   `Cam-SSID` neighbours cannot push the one Flock camera out.
6. **Row 47 carries the pair.** `LAST 0:04 SEEN 1:12` while live, `GONE 0:07 SEEN 1:12`
   once it is a memory, `LAST -- SEEN --` with no history. `oe_fb_format_dwell()` clamps
   the dwell to `9:59:59`, because it is the last token on the line and the only one still
   growing after hours: a clamped dwell is a *floor* on the truth and reads as one.
7. **A demo clock is a flag, not a default.** `--fake-clock` advances one panel second per
   frame instead of reading the monotonic clock, and is **refused unless `--virtual-panel`
   is set** — a device that believed a fake clock would lie about every age on the panel,
   and about the decay that feeds the band. The refusal is a build gate (`make flags`), not
   a warning, because this is the one check that must never be relaxed to make a demo
   easier. `--steady`, which freezes the 1 Hz blink so a still is not caught mid-phase,
   *is* allowed on the glass: it changes no measurement, only the phase of a blink, and
   photographing a blinking band is otherwise a coin flip.

**Consequences.** The host suite grew from 143 to **262 assertions**: the ring's upsert and
dedupe, the cycle-based liveness (including that a failed scan ages nothing), episode
restart, the frozen dwell, the forget window, weakest-eviction, ranking across all three
keys, the `--history 0` fallback, and the dwell clamp. `has_alert` replaced the
`last_alert_ms == 0` sentinel after the first fake-clock run printed `LAST --` during a
real alert — a monotonic clock near 0 at boot made "never" and "just now" the same value.

**Correction (v1.2.1) — the eviction bug the first suite could not see.** In 1.2.0 the
eviction path had a defect the tests were blind to, and the blindness is the interesting
part. `note()` looked for an existing entry by address, then asked `vacant()` for a slot.
On a full ring `vacant()` returns a slot that is *in use* — the weakest entry, which is
about to be evicted — and the code then took the `if (!s.used)` branch test literally: the
slot was used, so it never wrote the arriving device's label or address. The result was
that the evicted device's address stayed on the panel while its last-seen stamp was
refreshed (so it looked live again), and the newcomer was dropped. Every 1.2.0 assertion
still passed, because they asked *which* entry survived and the answer was "the one you
expected"; none asked *whose identity came back*.

The fix is one flag: a slot handed back by `vacant()` is by definition not this device, so
identity is rewritten whether or not the slot was in use. The 1.2.1 suite was written from
scratch after the defect was found and states the property directly — the arriving device
is `present()`, with its own label and weight — which fails loudly against the 1.2.0 code
(three assertions) and passes against the fix. Its absence in 1.2.0 is also why `make test`
now depends on the headers: a header-only change rebuilt nothing, so `make test` would run
yesterday's binary against today's `history.h` and report a fix that was never compiled.

The demo pipeline did **not** grow a seventh frame: the GIF writer is a literal LZW stream
(~1.1 B/px), and another state would have cost another megabyte. The two new states ship as
stills (`docs/img/panel-live-dwell.png`, `docs/img/panel-memory.png`) drawn from the same
twelve-frame run `make demo` produces, so they are the renderer's bytes and not a
screenshot (ADR-0010).

The cost is that a memory is now *on* the panel: a device that is gone still occupies the
line where a live one would be. The `GONE` label and the frozen dwell are what keep that
honest, and `--history 0` is the escape hatch for anyone who prefers the panel that forgot.

## ADR-0013 — The release tarball is packed from a sorted member list

**Status:** accepted (v1.2.2) — measured against two release runs; guarded in `make dist`.

**Context.** ADR-0010 says the release is built by CI from the tagged tree, and the `.sha256`
published beside the download invites a third party to check it. Two runs of that workflow
on one commit produced two archives: every member hashed identically — the binary was
`c5539357…` both times — yet the tarballs were `e39057ca…` and `ce0b0130…`. The members
had simply arrived in a different order, because `tar` walks a directory in `readdir`
order, and the order a fresh container's filesystem returns is not a property of the tree.
Stripping the build account (`--uid 0 --gid 0 --uname root --gname root`), stamping one
clock on every member and packing with `gzip -n` had all been done, and none of it helped:
the variance was in member order, which no header sanitising touches.

**Decision.**

1. `make dist` builds the archive from a list — `LC_ALL=C find … | LC_ALL=C sort` — and
   passes `tar --no-recursion -T`, since every path is already in the list. Member order is
   then a function of the file names and nothing else.
2. Every member is stamped `2020-01-01 00:00 UTC` under `TZ=UTC` (`touch -t` reads its
   argument as local time, so the zone has to be pinned or it leaks into the archive), owned
   `root:root` in the header, and the gzip stream is written with `-n`.
3. `make dist` asserts the result: `tar -tzf … | LC_ALL=C sort -c` fails the build if the
   member order ever stops being sorted.

**Why the assertion and not just the sort.** The first version of the docs paragraph claimed
byte-identical rebuilds before any second build had been compared; the fix is only worth
believing because the guard makes the property checkable on every build, not because the
recipe looks deterministic.

**Consequences.** The archive is order-stable across filesystems and tar flavours — GNU tar
has `--no-recursion`, and the recipe avoids `-n`, which means `--seek` there but
`--no-recursion` in BSD tar. Byte-equality across *different compilers* is out of scope and
still false: the same commit built against macOS's ARM cross-compiler and the runner's
`g++-arm-linux-gnueabihf` gives different binaries, so the `.tar.gz.sha256` identifies the
published asset while the inner `SHA256SUMS` verifies what was unpacked.
