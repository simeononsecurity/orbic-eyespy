#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
#
# probe-capabilities.sh — capability probe for the RC400L.
#
# Answers the three questions that decide what orbic-eyespy can do on a given
# unit, before any code is committed to a capability:
#   1. Can we draw on the bottom half of /dev/fb0 without a full-frame write?
#   2. Does `iw` active-scan work, and does the radio allow monitor mode?
#   3. Is there any Bluetooth hardware at all (hci0 / firmware / hcitool)?
#
# The probe body — what runs on the device with no argument, which is also what
# `--adb` escalates into — only reads: it creates no interface, and writes nothing
# outside /tmp.
#
# The two host-driven modes are the exception, and each prints what it does:
#   --boot   installs this file as /etc/init.d/oe-probe plus the rcS link, sets the
#            Kajeet ADB mode files so ADB comes back, reboots, and the hook deletes
#            itself once the probe has written /data/oe_probe.log
#   --fetch  prints /data/oe_probe.log and removes the hook; the log stays

set -eu

# Honor an explicit serial when more than one unit is on the bus.
adb_() {
    if [ -n "${ADB_SERIAL:-}" ]; then
        adb -s "$ADB_SERIAL" "$@"
    else
        adb "$@"
    fi
}

if [ "${1:-}" = "--adb" ]; then
    # Derive our own path without a subshell assignment (busybox sh + SC1007).
    case "$0" in
        */*) self_dir=${0%/*} ;;
        *) self_dir=. ;;
    esac
    self_dir=$(cd "$self_dir" && pwd)
    # This minimal MDM image has no /data/local/tmp (adb's usual scratch dir), and
    # /tmp is a symlink to the world-writable /var/tmp, so stage the script there.
    remote=${PROBE_REMOTE:-/tmp/probe-capabilities.sh}
    adb_ push "$self_dir/$(basename -- "$0")" "$remote" >/dev/null
    # A stock ADB shell is uid 2000, but /dev/fb0 and `iw` need root. This firmware
    # exposes root through the SUID /bin/rootshell that the manager installs, so
    # escalate through it rather than reporting a useless all-missing probe.
    if [ "$(adb_ shell id -u 2>/dev/null | tr -d '\r')" = "0" ]; then
        adb_ shell "sh $remote"
    elif adb_ shell "rootshell -c 'id -u'" 2>/dev/null | tr -d '\r' | grep -q '^0$'; then
        echo "probe: escalating through /bin/rootshell" >&2
        adb_ shell "rootshell -c 'sh $remote'"
    else
        echo "probe: this unit has no root, so the radio and framebuffer answers" >&2
        echo "probe: will be incomplete. Install the SUID helper, then re-run:" >&2
        echo "probe:   (cd ../orbic-firmware-manager && venv/bin/python orbic.py --install-rootshell)" >&2
        adb_ shell "sh $remote"
    fi
    exit $?
fi

# --- boot-path mode ------------------------------------------------------
# Radio access needs CAP_NET_ADMIN. An ADB shell can never hold it: rootshell
# gives uid 0 with CapEff/CapBnd = 0xc0 (SETUID|SETGID only), so `ip link up`,
# `iw scan` and `iw ... set type` all return EPERM no matter how root we are.
# init runs with the full set (0x3fffffffff), so the only way to learn what the
# radio can actually do is to run this from a boot script.
#
#   ./probe-capabilities.sh --boot     installs this file as /etc/init.d/oe-probe,
#                                      makes ADB persistent, and reboots
#   ./probe-capabilities.sh --fetch    prints /data/oe_probe.log and cleans up
if [ "${1:-}" = "start" ]; then
    (
        # Wait for the radio rather than racing the rest of init.
        tries=0
        while [ "$tries" -lt 8 ]; do
            tries=$((tries + 1))
            sleep 10
            if ifconfig wlan1 up 2>/dev/null && iw dev wlan1 scan 2>/dev/null | grep -q '^BSS'; then
                break
            fi
        done
        sh "$0" --run > /data/oe_probe.log 2>&1
        rm -f /etc/init.d/oe-probe /etc/rcS.d/S99oe-probe
    ) &
    exit 0
fi

if [ "${1:-}" = "--boot" ]; then
    case "$0" in
        */*) self_dir=${0%/*} ;;
        *) self_dir=. ;;
    esac
    self_dir=$(cd "$self_dir" && pwd)
    adb_ push "$self_dir/$(basename -- "$0")" /tmp/oe-probe.sh >/dev/null
    # rcS only runs /etc/rcS.d/S??* entries, so a bare /etc/init.d file never
    # executes: it needs the S-link that the stock scripts all have.
    adb_ shell "rootshell -c 'cp /tmp/oe-probe.sh /etc/init.d/oe-probe'"
    adb_ shell "rootshell -c 'chown root:root /etc/init.d/oe-probe'"
    adb_ shell "rootshell -c 'chmod 755 /etc/init.d/oe-probe'"
    adb_ shell "rootshell -c 'ln -sf ../init.d/oe-probe /etc/rcS.d/S99oe-probe'"
    # Come back in ADB: every restart the manager triggers writes these first.
    adb_ shell "rootshell -c 'echo 1 > /usrdata/mode.cfg'"
    adb_ shell "rootshell -c 'echo 1 > /usrdata/mode'"
    echo "probe: installed /etc/init.d/oe-probe + rcS.d/S99oe-probe; rebooting" >&2
    echo "probe: when adb is back, run: ./probe-capabilities.sh --fetch" >&2
    # `reboot -f` is EPERM from a uid-0 shell (no CAP_SYS_BOOT); plain `reboot` works.
    adb_ shell "rootshell -c 'reboot'" >/dev/null 2>&1 || true
    exit 0
fi

if [ "${1:-}" = "--fetch" ]; then
    adb_ shell "cat /data/oe_probe.log" 2>&1
    adb_ shell "rootshell -c 'rm -f /etc/init.d/oe-probe /etc/rcS.d/S99oe-probe'" >/dev/null 2>&1 || true
    exit 0
fi

say() { printf '\n=== %s ===\n' "$1"; }
maybe() { "$@" 2>&1 || true; }

say "identity"
maybe uname -a
maybe cat /proc/version

say "display (framebuffer)"
if [ -e /dev/fb0 ]; then
    maybe ls -l /dev/fb0
    maybe cat /sys/class/graphics/fb0/name
    maybe cat /sys/class/graphics/fb0/virtual_size
    maybe cat /sys/class/graphics/fb0/bits_per_pixel
    # Can we seek into the middle of the framebuffer? That is what the bottom-half
    # compositor depends on. Read-only: we read 16 KB starting at row 64 of a
    # 128x128x16 panel and discard it.
    if dd if=/dev/fb0 of=/dev/null bs=16384 skip=1 count=1 2>&1 | grep -q '1+0 records out'; then
        echo "partial-read-at-offset: OK (bottom-half writes should work)"
    else
        echo "partial-read-at-offset: FAILED (plan for full-frame ownership)"
    fi
else
    echo "no /dev/fb0"
fi

say "wifi tooling"
for t in iw ifconfig ip wpa_cli wpa_supplicant; do
    if command -v "$t" >/dev/null 2>&1; then
        echo "$t: $(command -v "$t")"
    else
        echo "$t: MISSING"
    fi
done

say "wifi interfaces"
if command -v iw >/dev/null 2>&1; then
    maybe iw dev
else
    echo "iw dev: skipped (no iw)"
fi
maybe cat /proc/net/wireless

say "wifi scan (the capability Phase 0 depends on)"
if command -v iw >/dev/null 2>&1; then
    maybe ifconfig wlan1 up
    if iw dev wlan1 scan > /tmp/oe_scan.txt 2>&1; then
        echo "scan: OK ($(grep -c '^BSS' /tmp/oe_scan.txt) BSS entries)"
        echo "-- first few --"
        grep -E '^BSS|SSID:' /tmp/oe_scan.txt | head -12
    else
        echo "scan: FAILED"
        head -3 /tmp/oe_scan.txt
    fi
else
    echo "scan: skipped (no iw)"
fi

say "wifi interface modes"
if command -v iw >/dev/null 2>&1; then
    iw phy0 info 2>&1 | sed -n '/Supported interface modes/,/^[ 	]*$/p' | head -12
    if iw phy0 info 2>&1 | grep -q 'monitor'; then
        echo "monitor: supported by this driver"
    else
        echo "monitor: NOT SUPPORTED by this driver build (engine 22 / NaN is out)"
    fi
fi

say "bluetooth hardware"
maybe ls -l /sys/class/bluetooth
if ls /dev/hci* >/dev/null 2>&1; then
    maybe ls -l /dev/hci*
else
    echo "no /dev/hci* node"
fi
for t in hcitool btmgmt bluetoothctl hciconfig; do
    if command -v "$t" >/dev/null 2>&1; then
        echo "$t: $(command -v "$t")"
    else
        echo "$t: MISSING"
    fi
done

# Missing nodes and missing tools are the *weakest* evidence of anything: an image can
# ship every tool and still have no radio, and a node can be absent while the driver is
# loaded. So ask the kernel directly, in order of how hard each answer is to work
# around. BLE needs all of: the BT subsystem compiled in, a transport instanced, and
# firmware staged. Any one missing and the answer is no, whatever is in /usr/bin.
echo "-- kernel BT subsystem (the hard blocker) --"
btcfg=$(zcat /proc/config.gz 2>/dev/null | grep -E '^(CONFIG_BT|# CONFIG_BT)' || true)
if [ -n "$btcfg" ]; then
    printf '%s\n' "$btcfg"
else
    echo "no /proc/config.gz readable at this uid -- rerun through rootshell for a verdict"
fi
maybe lsmod

echo "-- transport: a QCA combo part's BT side is a UART (ttyHS*) or an SDIO function --"
maybe sh -c 'grep -i "serial" /proc/tty/drivers'
if ls /sys/class/tty/ttyHS* >/dev/null 2>&1; then
    maybe ls -l /sys/class/tty/ttyHS*
else
    echo "no ttyHS* instance (driver may be registered with no UART bound to BT)"
fi
# Every SDIO function, with the driver bound to it: one function bound to a *_wlan
# driver means the combo chip's BT side is not wired to this kernel at all.
#
# The single quotes are the mechanism, not a slip: the loop has to run in the child
# shell, where $d exists, not in this one where it does not. Shellcheck 0.9 (what CI
# runs) reads them as a forgotten expansion and calls SC2016; 0.12 does not. The
# directive keeps both quiet without pretending the quoting was accidental.
# shellcheck disable=SC2016
maybe sh -c 'for d in /sys/bus/sdio/devices/*; do echo "$d"; sed "s/^/    /" "$d/uevent" 2>/dev/null; done'

echo "-- firmware staged for BT (blobs + calibration NVM) --"
maybe sh -c 'ls /lib/firmware 2>/dev/null | head -20'
maybe sh -c 'ls /lib/firmware/bt 2>/dev/null || echo "no /lib/firmware/bt directory"'

case "$btcfg" in
    *"# CONFIG_BT is not set"*)
        echo "verdict: BLE is IMPOSSIBLE on this image -- the kernel has no BT subsystem"
        ;;
    *"CONFIG_BT=y"*|*"CONFIG_BT=m"*)
        echo "verdict: the kernel has BT; whether it works depends on the transport"
        echo "         and firmware lines above, and on a userspace HCI in /usr/bin"
        ;;
    *)
        echo "verdict: unknown -- the kernel config was not readable at this uid"
        ;;
esac

echo "-- kernel view --"
maybe cat /proc/net/dev
maybe sh -c "dmesg 2>/dev/null | grep -i -E 'blue|hci|btusb|qca|btqsoc' | tail -20"

say "resources"
maybe free
maybe df -h /data /tmp 2>/dev/null

say "summary"
echo "Paste this whole output back into the repo issue/PR that tracks Phase 0."
