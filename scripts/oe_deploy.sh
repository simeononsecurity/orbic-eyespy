#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
#
# oe_deploy.sh — build, install, start and verify orbic-eyespy on an RC400L.
#
# The split between the two privileged paths is not cosmetic. Measured on unit
# unit-a: an ADB shell carries CapEff = CapBnd = 0xc0, so it cannot set a link
# up, scan, or reboot, no matter how root it is; init carries 0x3fffffffff. Hence
#   * file transfer, /etc writes, log reads -> ADB (through the SUID rootshell)
#   * anything touching the radio or reboot -> AT+SYSCMD (scripts/oe_at.py)
#
# Usage:
#   ./scripts/oe_deploy.sh --build       cross-compile only
#   ./scripts/oe_deploy.sh --install     push + install boot hook + reboot
#   ./scripts/oe_deploy.sh --splash PNG  convert PNG -> boot screen, stage, reboot
#   ./scripts/oe_deploy.sh --run         start now via AT+SYSCMD (experimental; no reboot)
#   ./scripts/oe_deploy.sh --status      daemon state + recent log
#   ./scripts/oe_deploy.sh --fb          capture the panel's bottom half -> PNG
#   ./scripts/oe_deploy.sh --stop        stop the daemon
#   ./scripts/oe_deploy.sh --uninstall   remove binary, log, boot hook, boot screen
#
# `--install` also stages assets/splash.png as the boot screen when that file
# exists, so a fork that replaces that PNG ships its own screen with no extra
# step. `--install --no-splash` skips it.
#
# Env: ADB_SERIAL, OE_AT_PY (python with pyusb), OE_PY (python for rendering).

set -eu

ADB_SERIAL=${ADB_SERIAL:-}
REPO_DIR=$(cd "$(dirname "$0")/.." && pwd)
DIR=/data/eyespy
BIN=$DIR/orbic-eyespy
LOCAL_BIN=$REPO_DIR/build/orbic-eyespy-arm
INITD=$REPO_DIR/scripts/eyespy.initd
DEFAULT_SPLASH=$REPO_DIR/assets/splash.png
SPLASH_RAW=$REPO_DIR/build/splash.raw
SPLASH_PNG=${SPLASH_PNG:-}   # --splash IMAGE on the command line
STAGE_SPLASH=1               # --no-splash clears this
OE_AT_PY=${OE_AT_PY:-$REPO_DIR/../orbic-firmware-manager/venv/bin/python}
OE_PY=${OE_PY:-python3}

say() { printf '\n== %s ==\n' "$1"; }
die() { printf 'fail: %s\n' "$1" >&2; exit 1; }

adb_() {
    if [ -n "$ADB_SERIAL" ]; then
        adb -s "$ADB_SERIAL" "$@"
    else
        adb "$@"
    fi
}

# Run one command as uid 0. `rootshell` is the SUID helper the manager installs;
# it restores the real uid, it does not add capabilities.
root() { adb_ shell "rootshell -c '$1'"; }

# Privileged execution for radio work: the modem daemon services AT+SYSCMD from
# init, so the command inherits init's capability set.
at() {
    [ -x "$OE_AT_PY" ] || die "no python with pyusb at $OE_AT_PY (set OE_AT_PY)"
    "$OE_AT_PY" "$REPO_DIR/scripts/oe_at.py" "$1"
}

# `adb wait-for-device` returns immediately after a `reboot`: the old connection is
# still alive for a few seconds, so this script once "verified" a device that had not
# restarted yet. A small /proc/uptime is the only thing that proves this is the new
# boot, and it also covers a shell that cannot run yet (empty output -> keep waiting).
wait_for_boot() {
    printf 'waiting for a fresh boot'
    tries=0
    while [ "$tries" -lt 60 ]; do
        tries=$((tries + 1))
        up=$(adb_ shell "cut -d. -f1 /proc/uptime 2>/dev/null" 2>/dev/null | tr -d '\r')
        case "$up" in
            ''|*[!0-9]*) up=99999 ;;
        esac
        if [ "$up" -gt 0 ] && [ "$up" -lt 120 ]; then
            printf ' (uptime %ss)\n' "$up"
            return 0
        fi
        printf '.'
        sleep 2
    done
    printf '\n'
    return 1
}

# A running daemon that cannot scan looks exactly like a working one in `ps`, and
# this project shipped a "running" report from a boot where every scan failed. rcS
# starts us before wlan1 is up, so the first ~15 s fail on every boot; wait for a
# status line with at least one AP before claiming the install works. The device
# echoes `yes` rather than relying on a grep exit code, because a shell that is only
# half alive during the reboot also returns 0 to adb.
wait_for_scan() {
    printf 'waiting for a scan'
    tries=0
    while [ "$tries" -lt 45 ]; do
        tries=$((tries + 1))
        got=$(adb_ shell "grep -q 'aps=[1-9]' $DIR/eyespy.log 2>/dev/null && echo yes" \
              2>/dev/null | tr -d '\r')
        if [ "$got" = yes ]; then
            printf ' ok\n'
            return 0
        fi
        printf '.'
        sleep 2
    done
    printf '\n'
    return 1
}

do_build() {
    say "cross-compiling"
    ( cd "$REPO_DIR" && make arm )
}

# Convert a PNG on the host and stage the blob the daemon paints at boot.
#
# The conversion is host-side on purpose: the ARM binary is static and carries no
# zlib or libpng, so a logo change must not cost a rebuild of the daemon (which is
# exactly what RayHunter's compile-time `include_dir!` images do cost).
stage_splash() {
    png=$1
    [ -f "$png" ] || die "no such image: $png"
    say "converting boot screen from $png"
    mkdir -p "$REPO_DIR/build"
    # 64x64 is the bottom half's height: a square logo then leaves room for the
    # title text the daemon draws beside it.
    "$OE_PY" "$REPO_DIR/scripts/img2rgb565.py" "$png" --trim --fit 64x64 \
        --out "$SPLASH_RAW" || die "conversion failed"
    root "mkdir -p $DIR" >/dev/null
    # Push to a scratch name and `cat` it into place as root: `adb push` leaves the
    # file owned by uid 2000, and the daemon reads it as root from a directory it
    # owns. cat creates the destination root-owned, which is what we want.
    adb_ push "$SPLASH_RAW" "$DIR/splash.stage" >/dev/null || die "push failed"
    root "cat $DIR/splash.stage > $DIR/splash.raw" >/dev/null
    root "rm -f $DIR/splash.stage" >/dev/null
    # root's umask is 000 here, so `cat >` lands 666; the asset only needs reading.
    root "chmod 644 $DIR/splash.raw" >/dev/null
    adb_ shell "ls -l $DIR/splash.raw" | tr -d '\r'
}

# Remove the staged boot screen, so the panel goes straight to the status band.
clear_splash() {
    say "removing the staged boot screen"
    root "rm -f $DIR/splash.raw" >/dev/null
}

install_splash() {
    [ "$STAGE_SPLASH" -eq 1 ] || { clear_splash; return 0; }
    if [ -n "$SPLASH_PNG" ]; then
        stage_splash "$SPLASH_PNG"
    elif [ -f "$DEFAULT_SPLASH" ]; then
        stage_splash "$DEFAULT_SPLASH"
    else
        echo "no assets/splash.png and no --splash IMAGE: leaving the boot screen alone"
    fi
}

do_install() {
    [ -f "$LOCAL_BIN" ] || do_build
    # Replacing a live binary fails with ETXTBSY, so stop the running instance before
    # the copy. Nothing installed yet is not an error: that is the fresh-install case.
    root "/etc/init.d/eyespy stop" >/dev/null 2>&1 || true
    say "staging binary"
    root "mkdir -p $DIR" >/dev/null
    # Push to a scratch name, then cp into place: `adb push` creates the file owned
    # by uid 2000, and uid 0 cannot chmod a file it does not own here (no
    # CAP_FOWNER in CapEff 0xc0). The root-owned copy is what ends up running.
    adb_ push "$LOCAL_BIN" "$DIR/eyespy.stage" >/dev/null || die "push failed"
    root "cp $DIR/eyespy.stage $BIN" >/dev/null
    root "rm -f $DIR/eyespy.stage" >/dev/null
    root "chown root:root $BIN" >/dev/null
    root "chmod 755 $BIN" >/dev/null
    adb_ shell "ls -l $BIN" | tr -d '\r'

    say "installing boot hook"
    adb_ push "$INITD" /tmp/eyespy.initd >/dev/null
    root "cp /tmp/eyespy.initd /etc/init.d/eyespy" >/dev/null
    root "rm -f /tmp/eyespy.initd" >/dev/null
    root "chown root:root /etc/init.d/eyespy" >/dev/null
    root "chmod 755 /etc/init.d/eyespy" >/dev/null
    # rcS only runs S??* entries. Without this link the script above is inert —
    # which is the single easiest way to install this and see nothing happen.
    root "ln -sf ../init.d/eyespy /etc/rcS.d/S99eyespy" >/dev/null
    adb_ shell "ls -l /etc/init.d/eyespy /etc/rcS.d/S99eyespy" | tr -d '\r'

    install_splash

    say "keeping ADB on the next boot"
    # Only the Kajeet image has these; writing them elsewhere would be cargo cult.
    if adb_ shell "test -e /usrdata/mode.cfg && echo yes" 2>/dev/null | grep -q yes; then
        root "echo 1 > /usrdata/mode.cfg" >/dev/null
        root "echo 1 > /usrdata/mode" >/dev/null
        echo "mode.cfg and mode are 1"
    else
        echo "no /usrdata/mode.cfg — not a Kajeet image, USB mode left alone"
    fi

    say "starting from a clean log"
    # The log is appended across boots and lives in /data, so a successful line from
    # a previous boot would make the check below pass on a boot where nothing worked.
    root "rm -f $DIR/eyespy.log $DIR/eyespy.pid" >/dev/null

    say "rebooting (plain reboot; reboot -f is EPERM from a uid-0 shell)"
    root 'reboot' || true
    sleep 3
    wait_for_boot || die "adb did not come back with a fresh boot"
    if ! wait_for_scan; then
        do_status
        printf '\nfail: installed and running, but no scan succeeded in 90 s\n' >&2
        printf '%s\n' 'check: iw dev wlan1 scan as root, and that /etc/rcS.d/S99eyespy exists' >&2
        return 1
    fi
    do_status
    say "verified: rcS started it, and it is scanning"
}

do_run() {
    [ -f "$LOCAL_BIN" ] || do_build
    if ! adb_ shell "test -x $BIN" 2>/dev/null; then
        say "binary not installed; installing"
        root "mkdir -p $DIR" >/dev/null
        # The same two-step copy as --install: `adb push` leaves the file owned by uid
        # 2000, so a direct `chmod 755` here would be EPERM (no CAP_FOWNER) and abort
        # this path under `set -e` — on exactly the fresh unit it exists for.
        adb_ push "$LOCAL_BIN" "$DIR/eyespy.stage" >/dev/null
        root "cp $DIR/eyespy.stage $BIN" >/dev/null
        root "rm -f $DIR/eyespy.stage" >/dev/null
        root "chown root:root $BIN" >/dev/null
        root "chmod 755 $BIN" >/dev/null
        adb_ push "$INITD" /tmp/eyespy.initd >/dev/null
        root "cp /tmp/eyespy.initd /etc/init.d/eyespy" >/dev/null
        root "chmod 755 /etc/init.d/eyespy" >/dev/null
        root "ln -sf ../init.d/eyespy /etc/rcS.d/S99eyespy" >/dev/null
    fi
    say "starting through AT+SYSCMD (init capability set, no reboot)"
    at '/etc/init.d/eyespy restart' || die "AT start failed"
    sleep 6
    do_status
    # Do not let this path claim success: verify the scan like --install does, but
    # report a failure as a warning because the AT channel itself is unreliable.
    if wait_for_scan; then
        say "verified: started through the AT channel, and it is scanning"
    else
        printf '\nwarning: no scan succeeded — the AT channel may have gone mute.\n' >&2
        printf 'use --install, which proves the start through rcS instead.\n' >&2
    fi
}

do_status() {
    say "daemon"
    # Through rootshell for the log and the panel-facing facts; the liveness check
    # itself no longer needs it (the init script asks /proc, not `kill -0`, after a
    # plain `adb shell` reported "not running" about a live root daemon).
    root "/etc/init.d/eyespy status" 2>/dev/null | tr -d '\r' || true
    say "log"
    adb_ shell "tail -n 12 $DIR/eyespy.log 2>&1" 2>/dev/null | tr -d '\r' || true
}

do_fb() {
    say "capturing the bottom half of /dev/fb0"
    root "mkdir -p $DIR" >/dev/null
    # 128x128x16: the bottom half starts at row 64 = byte 16384, 16 KB long.
    root "dd if=/dev/fb0 of=$DIR/fb_bottom.raw bs=16384 skip=1 count=1" >/dev/null
    mkdir -p "$REPO_DIR/build"
    adb_ pull "$DIR/fb_bottom.raw" "$REPO_DIR/build/fb_bottom.raw" >/dev/null ||
        die "pull failed"
    "$OE_PY" "$REPO_DIR/scripts/fb_show.py" "$REPO_DIR/build/fb_bottom.raw"
}

# Change the boot screen on an installed unit: convert, stage, restart, verify.
#
# A reboot is the only reliable start (ADR-0007), and the boot screen is painted
# at start, so this has to be a restart rather than a redraw — which also means
# the proof it worked is the same one --install uses: a fresh boot that scans.
do_splash() {
    [ -n "$SPLASH_PNG" ] || die "--splash needs a PNG path"
    say "installing boot screen"
    stage_splash "$SPLASH_PNG"
    say "rebooting so the daemon paints it"
    root "reboot" || true
    sleep 3
    wait_for_boot || die "adb did not come back with a fresh boot"
    if ! wait_for_scan; then
        do_status
        printf '\nfail: restarted, but no scan succeeded in 90 s\n' >&2
        return 1
    fi
    printf '%s\n' "boot screen staged; capture it during the first ~15 s of a boot" \
                  "(the window before wlan1 is up) with: ./scripts/oe_deploy.sh --fb"
}

do_stop() {
    say "stopping"
    # As root: uid 2000 cannot signal a root-owned process, so an unescalated stop
    # reports "Operation not permitted" and leaves it running.
    root "/etc/init.d/eyespy stop" 2>/dev/null | tr -d '\r' || true
}

do_uninstall() {
    say "removing boot hook and files"
    # Stop first: the init script is how the daemon gets stopped, so deleting it
    # before stopping leaves a root process running behind a removed hook.
    root "/etc/init.d/eyespy stop" >/dev/null 2>&1 || true
    root "rm -f /etc/rcS.d/S99eyespy /etc/init.d/eyespy" >/dev/null
    root "rm -rf $DIR" >/dev/null
    adb_ shell "ls /etc/init.d/eyespy /etc/rcS.d/S99eyespy 2>&1" | tr -d '\r' || true
}

usage() {
    cat <<'EOF'
oe_deploy.sh — build, install, start and verify orbic-eyespy on an RC400L

  --build       cross-compile only
  --install     push + install boot hook + stage assets/splash.png + reboot + report
  --splash PNG  convert PNG -> boot screen, stage it, reboot, verify
  --no-splash   with --install: remove the staged boot screen instead of setting one
  --run         start now through AT+SYSCMD (no reboot; EXPERIMENTAL — the AT
                channel goes mute and answers a ping with a timeout, so a
                "started" here is not proof it is running. Prefer --install)
  --status      daemon state + recent log
  --fb          capture the panel's bottom half -> build/fb_bottom.png
  --stop        stop the daemon
  --uninstall   remove binary, log, boot hook and boot screen

The boot screen is a PNG converted on this machine by scripts/img2rgb565.py and
staged as /data/eyespy/splash.raw; the daemon paints it until the first scan
succeeds, which on this hardware is the ~15 s before wlan1 comes up. Changing it
never requires rebuilding the daemon.

Env: ADB_SERIAL, OE_AT_PY (python with pyusb), OE_PY (python for rendering)
EOF
}

# Splash options are read before any action runs, so `--install --no-splash` means
# the same thing as `--no-splash --install`.
prev=
for arg in "$@"; do
    case "$arg" in
        --no-splash) STAGE_SPLASH=0 ;;
    esac
    [ "$prev" = "--splash" ] && SPLASH_PNG=$arg
    prev=$arg
done

while [ $# -gt 0 ]; do
    case "$1" in
        --build) do_build ;;
        --install) do_install ;;
        --splash)
            [ $# -ge 2 ] || die "--splash needs a PNG path"
            SPLASH_PNG=$2
            shift
            do_splash
            ;;
        --no-splash) STAGE_SPLASH=0 ;;
        --run) do_run ;;
        --status) do_status ;;
        --fb) do_fb ;;
        --stop) do_stop ;;
        --uninstall) do_uninstall ;;
        -h|--help) usage; exit 0 ;;
        *) usage; exit 2 ;;
    esac
    shift
done
