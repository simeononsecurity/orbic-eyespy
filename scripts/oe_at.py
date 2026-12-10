#!/usr/bin/env python3
"""Run one shell command on the Orbic through its AT+SYSCMD channel.

Why this exists: an ADB shell (even escalated through the SUID rootshell) carries
CapEff/CapBnd = 0xc0, so it can never hold CAP_NET_ADMIN or CAP_SYS_BOOT — every
`iw`, `ip link` and `reboot` fails with EPERM. The modem daemon that services
AT+SYSCMD runs from init with the full capability set, so this is the only
privileged execution path a host has on this firmware.

Reuses orbic-firmware-manager's own AT plumbing rather than reimplementing it.

    OE_MANAGER=/path/to/orbic-firmware-manager ./scripts/oe_at.py 'ip link show wlan1'
"""
import os
import subprocess
import sys
import time

# The firmware manager is a sibling checkout, and where it sits on your disk is your
# business -- so it is read from the environment, not baked in. A path in this file
# would publish somebody's home directory in every tarball.
MANAGER = os.environ.get(
    "OE_MANAGER",
    os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir, os.pardir,
                 "orbic-firmware-manager"),
)
sys.path.insert(0, MANAGER)

import orbic  # noqa: E402
import usb.core  # noqa: E402
import usb.util  # noqa: E402


def note(msg: str) -> None:
    """Progress to stderr, unbuffered — a hung USB claim must not look like silence."""
    print(f"at: {msg}", file=sys.stderr, flush=True)


def open_channel():
    """Return a handle holding interface 1, or None.

    macOS keeps the composite bound after adb has touched it, so pyusb can find the
    device and still get nowhere on the AT interface. A libusb port reset — the same
    fix that makes adb itself see a just-switched unit — clears it. Costs ~2 s and
    only happens when the plain attempt fails.
    """
    for product_id in orbic.ADB_COMPOSITIONS:
        handle = usb.core.find(idVendor=orbic.ORBIC_VENDOR, idProduct=product_id)
        if handle is None:
            continue
        note(f"found {orbic.ORBIC_VENDOR:04x}:{product_id:04x}, claiming AT interface")
        try:
            handle.set_configuration()
        except Exception:  # noqa: BLE001 - the kernel usually owns the device already
            pass
        try:
            if handle.is_kernel_driver_active(orbic.AT_INTERFACE):
                handle.detach_kernel_driver(orbic.AT_INTERFACE)
        except Exception:  # noqa: BLE001
            pass
        usb.util.claim_interface(handle, orbic.AT_INTERFACE)
        return handle
    return None


def answer_to(handle, deadline_s: float) -> bool:
    """Ping the channel until it answers, resetting the port once if it stays mute."""
    deadline = time.monotonic() + deadline_s
    reset_done = False
    while time.monotonic() < deadline:
        try:
            if orbic.at_command(handle, "true", attempts=1):
                return True
        except Exception as error:  # noqa: BLE001 - a dead channel surfaces as any pyusb error
            note(f"ping raised {type(error).__name__}: {error}")
        if not reset_done:
            note("channel mute; resetting the USB port")
            try:
                handle.reset()
                time.sleep(2)
                handle.set_configuration()
                usb.util.claim_interface(handle, orbic.AT_INTERFACE)
            except Exception as error:  # noqa: BLE001
                note(f"reset failed: {type(error).__name__}: {error}")
            reset_done = True
        time.sleep(1)
    return False


def main(command: str) -> int:
    # The system adb server holds the composite open, so it has to go before
    # pyusb can claim interface 1; it comes back in the finally block.
    subprocess.run(["adb", "kill-server"], capture_output=True, check=False)
    time.sleep(2)
    handle = open_channel()
    if handle is None:
        note("no unit on the bus in an ADB composition")
        subprocess.run(["adb", "start-server"], capture_output=True, check=False)
        return 2
    ok = False
    try:
        if not answer_to(handle, 40):
            note("the channel never answered")
            return 3
        note(f"running: {command}")
        ok = orbic.at_syscmd(handle, command, timeout=180000)
    finally:
        try:
            usb.util.release_interface(handle, orbic.AT_INTERFACE)
        except Exception:  # noqa: BLE001
            pass
        subprocess.run(["adb", "start-server"], capture_output=True, check=False)
    note(f"at_syscmd: {bool(ok)}")
    return 0 if ok else 1


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("usage: oe_at.py '<shell command>'", file=sys.stderr)
        raise SystemExit(2)
    raise SystemExit(main(sys.argv[1]))
