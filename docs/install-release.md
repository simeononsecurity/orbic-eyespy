# Installing a release on a unit

The tarball from a GitHub release contains everything the RC400L needs, because the
unit has no compiler: `orbic-eyespy` (static ARMv7 daemon), `eyespy.initd` (the boot
hook), `splash.raw` (the boot screen), `INSTALL.md` (this file) and `SHA256SUMS`.

These are the commands `scripts/oe_deploy.sh --install` runs, written out for the case
where you have the artifact but not the repository. `rootshell` is the SUID helper
`orbic-firmware-manager --install-rootshell` puts on the unit; without it nothing here
works as uid 2000.

```sh
# 0. verify what you are about to run
sha256sum -c SHA256SUMS

# 1. the daemon: mkdir first (this image has no /data/local/tmp), push to a scratch
#    name, then copy as root
adb shell "rootshell -c 'mkdir -p /data/eyespy'"
adb push orbic-eyespy /data/eyespy/eyespy.stage
adb shell "rootshell -c 'cp /data/eyespy/eyespy.stage /data/eyespy/orbic-eyespy'"
adb shell "rootshell -c 'rm -f /data/eyespy/eyespy.stage'"
adb shell "rootshell -c 'chown root:root /data/eyespy/orbic-eyespy'"
adb shell "rootshell -c 'chmod 755 /data/eyespy/orbic-eyespy'"

# 2. the boot screen, same two-step: `cat` creates it root-owned
adb push splash.raw /data/eyespy/splash.stage
adb shell "rootshell -c 'cat /data/eyespy/splash.stage > /data/eyespy/splash.raw'"
adb shell "rootshell -c 'rm -f /data/eyespy/splash.stage'"
adb shell "rootshell -c 'chmod 644 /data/eyespy/splash.raw'"

# 3. the boot hook, and the symlink that actually makes rcS run it
adb push eyespy.initd /tmp/eyespy.initd
adb shell "rootshell -c 'cp /tmp/eyespy.initd /etc/init.d/eyespy'"
adb shell "rootshell -c 'rm -f /tmp/eyespy.initd'"
adb shell "rootshell -c 'chown root:root /etc/init.d/eyespy'"
adb shell "rootshell -c 'chmod 755 /etc/init.d/eyespy'"
adb shell "rootshell -c 'ln -sf ../init.d/eyespy /etc/rcS.d/S99eyespy'"

# 4. come back in ADB after the reboot (/usrdata/mode.cfg is the Kajeet marker, so the
#    write is guarded), drop the old log and pid, then reboot -- plain `reboot` only:
#    `reboot -f` is `EPERM` from a uid-0 shell (the forced form needs CAP_SYS_BOOT)
adb shell "rootshell -c 'test -e /usrdata/mode.cfg && echo 1 > /usrdata/mode.cfg'"
adb shell "rootshell -c 'test -e /usrdata/mode.cfg && echo 1 > /usrdata/mode'"
adb shell "rootshell -c 'rm -f /data/eyespy/eyespy.log /data/eyespy/eyespy.pid'"
adb shell "rootshell -c 'reboot'"
```

Why the two-step copy: `adb push` leaves the file owned by uid 2000, and uid 0 cannot
`chmod` a file it does not own on this image (no `CAP_FOWNER`). Why the symlink: rcS
only runs `S??*` links, so an `/etc/init.d/eyespy` on its own never executes. Why the
mode files are guarded: only the Kajeet image has `/usrdata/mode.cfg`, and writing it
elsewhere would be cargo cult. Why the log goes: it is appended across boots, so a good
line from the previous boot would make a check after the reboot pass on a boot where
nothing worked.

The daemon cannot scan from an ADB shell at all — `rootshell` carries `CapEff 0xc0` and
`init` carries `0x3fffffffff`, so radio work only happens from rcS. That is the whole
reason this is installed as a boot hook rather than started by hand (ADR-0007).

## What the tarball does not carry

`make dist` carries nothing that identifies the machine that ran it, and it packs its
members in sorted order, so the order `tar` happens to get from the filesystem is not part
of the artifact. Two things that normally ride along in a tar header are deliberately
absent — the account name of whoever ran the build (`--owner=0 --group=0` on GNU tar,
`--uid 0 --gid 0 --uname root --gname root` on bsdtar; `make dist` asks this `tar` which
it understands) and the build clock (every member is stamped `2020-01-01 00:00 UTC`, and
`gzip -n` drops the gzip timestamp). A tarball built on a
laptop therefore says nothing about whose laptop it was, and `make dist` fails outright if
the member order ever stops being sorted.

Different toolchains still produce different bytes, as they must: the same commit built
against macOS's ARM cross-compiler and against the runner's `g++-arm-linux-gnueabihf`
gives two different binaries. So the `.tar.gz.sha256` beside the download identifies the
published asset, and the `SHA256SUMS` inside verifies the unpacked files.

## Verifying it came up

The first ~15 s of every boot fail to scan while `wlan1` comes up. Wait for a scan
before believing anything:

```sh
adb shell '/etc/init.d/eyespy status'                 # -> eyespy: running (pid N)
adb shell 'grep -E "splash|scan ok" /data/eyespy/eyespy.log'
adb shell 'grep "aps=" /data/eyespy/eyespy.log | tail -3'
```

Then look at the glass: the bottom half should be a green CLEAR band with six text
lines, or the boot screen while the radio is still down.

## Removing it

```sh
adb shell "rootshell -c '/etc/init.d/eyespy stop'"
adb shell "rootshell -c 'rm -f /etc/rcS.d/S99eyespy /etc/init.d/eyespy'"
adb shell "rootshell -c 'rm -rf /data/eyespy'"
```
