# Guidance for AI agents (and humans) working in this repository

## What this project is

`orbic-eyespy` runs Eye Spy's
surveillance-detection engines on an Orbic RC400L hotspot and draws the result on
the **bottom half** of the device's 128×128 framebuffer, leaving the top to
RayHunter. Single static ARMv7 C++ binary.

**Phase 0 is WiFi-only.** BLE engines exist in the tables but are not wired up:
no `hci0` has been proven on this firmware.

## Layout

| Path | Purpose |
| --- | --- |
| `src/detect/` | `es_detect.h` + `generated/es_signatures_generated.h` — **copied unmodified from eye-spy** |
| `src/detect_engines.{h,cpp}` | engine enum + priority policy |
| `src/score/es_score.{h,cpp}` | score, decay, cooldown, tallies, hold |
| `src/radio/wifi_scan.{h,cpp}` | `iw` subprocess + pure parser |
| `src/ui/fb.{h,cpp}` | bottom-half RGB565 compositor; `--virtual-panel` composes with no device |
| `src/ui/history.h` | the ring of remembered devices: liveness by scan cycle, dwell, ranking |
| `src/ui/splash.{h,cpp}` | `OEI1` boot-screen blob: pure parser + loader |
| `src/main.cpp` | scheduler, logging, and the single `kVersion` string |
| `test/test_detect.cpp` | host test suite (262 assertions) |
| `test/fixtures/` | synthetic `iw scan` dumps used by the tests **and** the demos |
| `scripts/probe-capabilities.sh` | read-only hardware probe (`--adb` / `--boot` / `--fetch`) |
| `scripts/oe_deploy.sh` | build → install boot hook → reboot → status → panel capture |
| `scripts/eyespy.initd` | the `/etc/init.d/eyespy` that rcS runs |
| `scripts/oe_at.py` | privileged one-shot over `AT+SYSCMD` |
| `scripts/fb_show.py` | `/dev/fb0` slice → PNG + colour counts (stdlib only) |
| `scripts/make_panel_gif.py` | frames → README GIF89a (stdlib only, `--selftest`) |
| `scripts/img2rgb565.py` | PNG → boot-screen RGB565 blob (stdlib only, `--selftest`) |
| `scripts/opsec_lint.py` | fails the build on capture-shaped data: addresses and fixture SSIDs (rule 9, `--selftest`) |
| `assets/` | `splash.png` — the boot screen, staged at install; not compiled in |
| `tools/arm-cross/` | ARMv7 cross toolchain image (`make cross-image`) |
| `.github/workflows/` | `ci.yml` (test · lint · demos reproducible) + `release.yml` (tag → artifacts) |
| `docs/` | `architecture.md`, `decisions.md` (ADR-0001…0013), `ondevice-unit-a.md` (evidence), `install-release.md`, `img/` |

## Commands

```sh
make test          # 262 assertions, no unit/radio/root — the gate
make check         # test + -fsyntax-only on the daemon + shellcheck + the .py selftests + opsec lint
make demo          # regenerate docs/img/ from the renderer (CI fails if stale)
make cross-image   # once: builds the ARMv7 cross toolchain container
make arm           # static ARMv7 binary -> build/orbic-eyespy-arm
make dist          # release tarball -> build/dist/orbic-eyespy-<version>-armv7.tar.gz
./scripts/oe_deploy.sh --install   # push + boot hook + reboot + report
./scripts/oe_deploy.sh --fb        # capture the bottom half -> PNG with colour counts
./build/orbic-eyespy --version     # "orbic-eyespy 1.2.2"
```

## Rules

1. **`src/detect/` is vendored.** Never edit `es_detect.h` or the generated
   signatures. Signature updates are a re-copy from eye-spy plus a diff in the
   commit message (ADR-0002).
2. **Weights are not yours to tune.** `src/score/es_score.h` mirrors
   `es_confidence.h` exactly. Changing a number means changing both repos with
   field evidence (ADR-0005).
3. **Every fix gets a test.** `make check` is the gate.
4. **`sh` scripts stay POSIX** and pass `shellcheck -s sh`.
5. **Log records are a wire format.** `[eyespy] …` lines must stay replayable by
   eye-spy's `api/eyespy.py` (ADR-0004). That is why `--version` exists as its own
   flag instead of being appended to the startup banner.
6. **Read the ADR before changing a decision.** `docs/decisions.md` explains why
   the panel is bottom-half-only, why BLE is flag-gated, why `iw` is the only radio
   primitive, why demos and releases are built from the renderer (ADR-0010), and why
   the panel remembers devices in *scan cycles* rather than seconds (ADR-0012).
7. **`docs/img/` is generated.** It comes from `make demo` — never paste a
   screenshot in. Change a pixel and you own the regeneration: CI re-runs it and
   fails on any change to `frames.sha256` (the renderer's bytes) or the GIF, so a
   stale demo is a red build, not a stale README. PNG bytes may legitimately differ
   between machines because they come from the local zlib; that is a warning, not a
   failure, because the frames they were drawn from are gated. `--fake-clock` is
   **refused unless `--virtual-panel` is set** — a device that believed a fake clock would
   lie about every age on the panel — and `make flags` asserts that refusal, so never
   relax it to make a demo easier. (`--steady` is allowed on the glass: it freezes the
   blink phase and changes no measurement.)
8. **The version lives in one place:** `kVersion` in `src/main.cpp`. `make dist` reads
   it from there and `release.yml` refuses to publish a tag that disagrees with it.
9. **No capture data in git — ever.** Fixtures, transcripts and demos describe the
   *shape* of what a radio emits, never what this one heard. Addresses are
   documentation addresses (`02:00:5e:00:53:xx`, locally administered, RFC 7042 §2.1.2)
   or constants from eye-spy's published signature tables; SSIDs are invented;
   `docs/probe-*.txt` is redacted to `xx:xx:xx:xx:xx:xx` and `<redacted>`. A live scan
   dump belongs on the unit under `/data`, not in a commit — an address or a network
   name in here identifies real hardware, real neighbours, and the person who ran the
   probe. The one exception is the signature tables themselves
   (`src/detect/generated/`): a detector that could not name a camera's fingerprint
   would not be a detector. If a new demo needs a device, invent one.
   **This is not on your honour:** `scripts/opsec_lint.py` runs as part of
   `make check` and fails the build on any address that is not a documentation
   address, a placeholder or a signature constant, and on any `SSID:` line in
   `test/fixtures/` or `docs/probe-*.txt` that is not a name it lists as invented.
   When it fires, the fix is to invent a name — never to add a real one to its
   allowlist, because that list is the review.

   **The same rule covers people, not just radios.** Units are named `unit-a`,
   `unit-b`, … — never by the serial printed on the case, which is a hardware
   identifier that follows the device (and its owner) into every commit, tarball and
   release asset. No maintainer handle, personal domain, real name or email address
   in the tree either: the copyright holder is "the orbic-eyespy authors", the
   upstream project is named as a project, and the lint's `BANNED` list (assembled
   from halves, so the checker does not carry what it forbids) fails the build if
   one comes back. Git authorship is a separate step — see "Cutting a release".

## Cutting a release

```sh
# 1. the version is the tag, minus the v
$EDITOR src/main.cpp            # kVersion = "1.2.2"
git commit -am "version 1.2.2"

# 2. the gate, locally, before anything is published
make check && make arm && make demo && git diff --stat docs/img/

# 3. tag and push — release.yml builds, tests, and attaches the tarball
git tag -a v1.2.2 -m "orbic-eyespy 1.2.2"
git push origin main --follow-tags
```

The workflow does the rest: `make check`, `make arm`, asserts the ELF is static
ARMv7, asserts `kVersion` matches the tag, runs `make dist`, and publishes
`orbic-eyespy-<version>-armv7.tar.gz` + `SHA256SUMS` with `gh release create`. It uses
only `actions/checkout` and `actions/upload-artifact` — no third-party release action,
because this repository's job is to be installable on a unit nobody can re-flash.

If a release needs rebuilding, run the workflow by hand with the tag as input
(`workflow_dispatch`); `--verify-tag` refuses a tag that does not exist.

**Authorship is content too.** `git log` publishes a name, an email and a UTC offset
for every commit, and the offset alone narrows down where the work happened. This
repository commits as a neutral identity:

```sh
git config user.name  "orbic-eyespy"
git config user.email "maintainer@localhost"     # repo-local, never --global
git -c user.name=orbic-eyespy -c user.email=maintainer@localhost \
    commit --amend --reset-author --no-edit --date="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
```

`--date` with a trailing `Z` is the point: without it the committer offset defaults to
the machine's timezone and puts the author back on the map. Re-tag afterwards — a tag
object carries its own tagger identity — and purge the old objects:

```sh
git tag -d v1.2.2 && git tag -a v1.2.2 -m "orbic-eyespy 1.2.2"
git reflog expire --expire=now --expire-unreachable=now --all
git gc --prune=now
```

`git status` being clean proves nothing here. The only honest check is the object
database, which still holds every amended-away commit until it is pruned:

```sh
git cat-file --batch-all-objects --batch | grep -a -c -E '<the identifiers>'
```

## Hardware facts worth not re-learning

All measured on `unit-a` (RC400L, kernel 3.18.48, `mdm9607`) on 2026-12-08.

- **An ADB shell can never touch the radio.** `rootshell` gives uid 0 with
  `CapEff = CapPrm = CapBnd = 0xc0` (`SETUID|SETGID`); `init` has `0x3fffffffff`.
  So `ip link set wlan1 up`, `iw dev wlan1 scan`, `iw ... set type managed`,
  `iw phy0 interface add` and `reboot -f` all return `EPERM`. The bounding set is
  inherited and cannot be raised — don't try to work around it inside ADB.
- **Two privileged contexts exist:** `/etc/rcS.d/S??*` boot scripts, and
  `AT+SYSCMD` (the modem daemon runs it from init). Both scan successfully
  (31 and 23 BSS entries observed). `scripts/oe_at.py` drives the AT one.
- **rcS only runs `S??*` symlinks.** `/etc/init.d/foo` alone never executes; you
  need `/etc/rcS.d/S99foo -> ../init.d/foo`. This cost a reboot to discover.
- **From a shell, plain `reboot` is the form that reboots; `reboot -f` is refused.** The
  forced form goes at `reboot(2)`, which needs `CAP_SYS_BOOT`, and `rootshell`'s `0xc0`
  has not got it — so `-f` *looks* like it does nothing whenever the `EPERM` is swallowed
  by `|| true`. It is refused, not ignored. Sent from a context that does hold init's set
  (`rcS`, `AT+SYSCMD`) it works, and there it is the immediate form: it tears the USB
  gadget down mid-command, which is why `orbic-firmware-manager` force-reboots over AT and
  plain-reboots from a shell.
- **`/tmp` is wiped on boot and `/data/local/tmp` does not exist.** Stage anything
  that must survive a restart under `/data`.
- **`adb push` writes files as uid 2000 and uid 0 cannot `chmod` them** — `CapEff`
  has no `CAP_FOWNER`. Install pushes to a scratch name and `cp`s it into place as
  root, which yields `root:root 755`.
- **A process backgrounded from an `adb shell` does not survive the session.** `cmd &`
  is alive during the shell's lifetime and gone within seconds of it ending. For the
  daemon that means only rcS-started instances persist — and because a dying daemon
  runs `oe_fb_clear()` on the way out, the panel goes black, which looks exactly
  like a compositor drawing nothing. Do not debug "blank panel" before checking this.
- **The pid file outlives reboots and pids get reused**, so a bare pid check can say
  "already running" about an unrelated process and the hook silently skips its own
  start. `scripts/eyespy.initd` requires `/proc/<pid>` to exist *and* its `cmdline` to
  mention `orbic-eyespy`. It deliberately does **not** use `kill -0`: from the ADB
  shell (uid 2000) that returns EPERM for a healthy root daemon, which made `status`
  say "not running" about a live pid and would have made `start` launch a second
  copy. Liveness must be asked of `/proc`, not of the signal API.
- **rcS starts the hook before `wlan1` is up: the first ~15 s of every boot fail to
  scan.** It is a race, not a fault — the same boot recovers on its own and reaches
  29–41 APs. The daemon retries at 1 Hz and logs one line per streak; a `ps` check
  cannot tell this state from a healthy daemon, so `oe_deploy.sh --install` waits for
  a real `aps=[1-9]` status line, and requires `/proc/uptime < 120` because
  `adb wait-for-device` returns instantly after a reboot.
- Screen: `/dev/fb0` = `fb_st7735s`, 128×128, **RGB565 little-endian**, 256 B/row,
  32 KiB of video memory (one frame, no panning). `pwrite` at byte 16384 works and
  the driver keeps the pixels (verified by read-back), so the bottom half is written
  without touching the top. `--fb-test` proves it end to end in one command; prefer
  it over guessing what a capture means.
- **RayHunter paints its own boot splash over the whole panel a few seconds into a
  boot**, then settles to rows 0–1. A boot screen of ours painted once is gone by the
  time the radio is up; ours is repainted at 1 Hz while scans fail (ADR-0009). If a
  boot-window capture shows a RayHunter logo with "happy hacking" under it, that is
  their frame winning the race, not our renderer failing.
- WiFi: `wlan0` is UP and bridged to `bridge0` by
  `hostapd -B /tmp/hostapd_wlan0.conf` (the hotspot). `wlan1` is a spare AP-type
  VAP, DOWN while idle — `ifconfig wlan1 up` then `iw dev wlan1 scan` is the
  working recipe. `iw`, `ifconfig` and `ip` exist; **`wpa_cli` and
  `wpa_supplicant` do not**.
- **Monitor mode is not supported by this driver**: `iw phy0 info` lists IBSS,
  managed, AP, P2P-client, P2P-GO. Engine 22 is out, permanently, on this build.
- **Bluetooth cannot be enabled from userspace on this image, and the kernel proves
  it:** `# CONFIG_BT is not set`, no BT code in `/lib/modules` or `lsmod`; one SDIO
  function (`0271:0701`) bound to `cnss_ar6k_wlan`; the `msm_serial_hs` driver
  (`/dev/ttyHS 247`) registered but with **no `ttyHS*` instance**, so nothing is wired
  to a BT UART; and `/lib/firmware` holds WLAN blobs only — no BT patchram or NVM.
  Also no `/sys/class/bluetooth`, no `/dev/hci*`, no
  `hcitool`/`btmgmt`/`bluetoothctl`/`hciconfig`. Don't assume `hci0` exists, and don't
  spend an afternoon installing tools: `scripts/probe-capabilities.sh` prints a
  `verdict:` line for exactly this. Enabling BLE means a rebuilt kernel plus DT, power
  GPIO and vendor firmware — a firmware project, not a feature branch (ADR-0001).
- The **WLAN part self-reports as `HW:QCA93x7_REV1_1`** (`cnss` dmesg, ramdump
  `subsys:'AR6320'`), where these notes long said QCA6174. Both are Qualcomm WiFi+BT
  combo parts, so nothing downstream changes — but the driver's string is the better
  evidence, and it is recorded rather than quietly overwritten.
- A **fresh, never-exploited unit enumerates as `05c6:f626`** (RNDIS hotspot), not
  `f100`. `f100` is Kajeet provisioning specifically. `--switch-mode` moved this
  unit to `f601`; after that a `usb.core` port **reset** was needed before macOS
  would bind the interfaces and `adb` could see it.
- The stock **ADB shell is uid 2000**; install the SUID helper with
  `orbic-firmware-manager`'s `--install-rootshell` (it uses the AT channel).
