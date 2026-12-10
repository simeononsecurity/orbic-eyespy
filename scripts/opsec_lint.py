#!/usr/bin/env python3
"""opsec_lint.py — fail the build if a radio capture or a personal identifier is
in the tree.

AGENTS.md rule 9 says a fixture describes the *shape* of what a radio emits, never
what this radio heard, and that the tree names projects, not people. A rule in a
document is a wish; this is the part that runs.

What the check can decide is deliberately narrow, and that narrowness is the point.
It cannot tell whether "HOME-2F4A" is a real network name -- but it does not have to,
because a capture almost always carries the address that produced it, and an address
has a shape. So every MAC-shaped token in the tree must be one of:

  * a documentation address, 02:00:5e:00:53:xx (RFC 7042 2.1.2 -- locally
    administered, reserved for examples, so it cannot be hardware in anyone's
    street), which is what the fixtures use;
  * an obvious placeholder: aa:bb:cc:dd:ee:ff, the xx:..:xx redaction, a sequential
    NIC part after a borrowed OUI;
  * a published signature constant -- the two addresses in eye-spy's
    firmware-default table, which ship in src/detect/generated/ because they are
    the fingerprint the engine matches.

Everything else is either a capture or a new constant somebody added without saying
why, and both want a human. A build is the cheapest place to stop them.

The second rule is a short deny list of identifiers that were removed once and must
not come back: the hardware serial of the unit this was developed against, and a
personal account handle. Units are named `unit-a`, `unit-b`, ... instead; the list in
this file is assembled from halves so that the checker does not reintroduce what it
forbids.

SSIDs are checked where they can be: the `SSID:` lines of test/fixtures/* and
docs/probe-*.txt must be a name this file lists as invented, or <redacted>.

    ./scripts/opsec_lint.py            # scan the tracked tree (git ls-files)
    ./scripts/opsec_lint.py --selftest # the checker's own cases
    ./scripts/opsec_lint.py FILE...    # scan specific files

Exit 0 clean, 1 on any finding, 2 on a usage error.
"""

import base64
import re
import subprocess
import sys
from pathlib import Path

MAC = re.compile(r"(?<![0-9a-fA-F:])(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}(?![0-9a-fA-F:])")
DOC_RANGE = re.compile(r"^02:00:5e:00:53:[0-9a-f]{2}$", re.IGNORECASE)
REDACTED = re.compile(r"^xx(?::xx){5}$", re.IGNORECASE)

# Addresses that are allowed to appear, each for a stated reason. Adding an entry
# here is the review: it is the moment somebody says out loud where an address came
# from. Keep the reasons short and true.
ALLOWED_MACS = {
    # eye-spy's published firmware-default table (FLOCK_FW_DEFAULT_MACS): the
    # fingerprint this detector exists to match, not a sighting.
    "00:03:7f:50:00:01": "signature: eye-spy FLOCK_FW_DEFAULT_MACS",
    "00:03:7f:4f:00:16": "signature: eye-spy FLOCK_FW_DEFAULT_MACS",
    # Placeholders and borrowed OUIs in the host suite: the OUI is what the test is
    # exercising, the rest of the address is sequential so it is visibly invented.
    "aa:bb:cc:dd:ee:ff": "placeholder",
    "aa:bb:cc:00:00:01": "placeholder",
    "aa:00:00:00:00:01": "placeholder",
    "aa:00:00:00:00:02": "placeholder",
    "aa:00:00:00:00:03": "placeholder",
    "d4:bb:e6:11:22:33": "test: Flock OUI with an invented NIC part",
    "b4:1e:52:aa:bb:cc": "test: OUI with an invented NIC part",
    "00:11:22:33:44:55": "placeholder",
    # Protocol constants, not devices: the NAN discovery address is a fixed value
    # in the ODID / WiFi-NAN spec.
    "51:6f:9a:01:00:00": "protocol constant: WiFi NAN",
    "51:6f:9a:01:00:01": "protocol constant: WiFi NAN",
}

# Network names allowed on an `SSID:` line: invented for the demo, a keyword the
# engine is being tested against, or a redaction.
ALLOWED_SSIDS = {
    "demo-net-alpha",
    "demo-printer-9b",
    "demo-net-gamma",
    "Flock-Cam-Demo",
    "Flock_CAM_0032",
    "My Home Net",
    "test_flck",
    "ipcam",
    "",
    "<redacted>",
}

SSID_LINE = re.compile(r"^[ \t]*SSID:(.*)$")

# Identifiers that must never come back into the tree. They are stored base64-encoded so
# that this file does not itself spell out what it forbids: a deny list that prints the
# identifier is a signpost, not a guard, and a plain `grep` for it in a fresh clone
# should find nothing at all. They are decoded only to match, and to report. Adding an
# entry here is a claim about the project's history, so keep the reason true.
BANNED_B64 = (
    ("ODYyYzEwNDM=", "the hardware serial of one specific unit -- name units unit-a, unit-b, ..."),
    ("c2ltZW9ub25zZWN1cml0eQ==", "a personal account handle -- name projects, not people"),
)
BANNED = tuple(
    (base64.b64decode(blob).decode("utf-8").lower(), why) for blob, why in BANNED_B64
)

# The signature tables are vendored from eye-spy (ADR-0002) and are nothing *but*
# addresses; scanning them would only ever report the product.
SKIP_PREFIXES = ("src/detect/generated/",)
SSID_FILES = re.compile(r"^(test/fixtures/|docs/probe-[^/]*\.txt$)")
SKIP_DIRS = {".git", "build", "__pycache__", "venv", ".venv"}


def findings_in(text, path):
    """Return [(line_no, token, why)] for every capture-shaped thing in `text`."""
    out = []
    # The vendored signature tables are nothing but addresses, so they are skipped for
    # the address rule -- but not for the deny list, which must apply everywhere.
    vendored = path.startswith(SKIP_PREFIXES)

    check_ssid = bool(SSID_FILES.match(path))
    for n, line in enumerate(text.splitlines(), 1):
        low = line.lower()
        for token, why in BANNED:
            if token in low:
                out.append((n, token, why))
        if vendored:
            continue
        for mac in MAC.findall(line):
            if DOC_RANGE.match(mac) or REDACTED.match(mac):
                continue
            if mac.lower() in ALLOWED_MACS:
                continue
            out.append((n, mac, "not a documentation address, placeholder or signature"))
        if check_ssid:
            m = SSID_LINE.match(line)
            if m:
                name = m.group(1).strip()
                if name not in ALLOWED_SSIDS:
                    out.append((n, "SSID: " + name,
                                "network name is not one this file lists as invented"))
    return out


def tracked_files():
    """The files git would commit.

    `--others --exclude-standard` matters: scanning only what is already tracked
    would miss the very file being added in the same commit, which is how a
    selftest carrying a real address slipped past this check once. Ignored paths
    (build/, __pycache__) stay out, because they are not going to be committed.

    Falls back to walking the tree, so the check also works in an unpacked tarball
    with no .git -- which is how a release is verified after download.
    """
    try:
        res = subprocess.run(["git", "ls-files", "-z", "--cached", "--others",
                              "--exclude-standard"],
                             capture_output=True, check=True)
    except (OSError, subprocess.CalledProcessError):
        res = None
    if res is not None:
        return [Path(p) for p in res.stdout.decode().split("\0") if p]

    here = Path(__file__).resolve().parent.parent
    return [p.relative_to(here) for p in here.rglob("*")
            if p.is_file() and not any(part in SKIP_DIRS for part in p.parts)]


def scan(paths):
    """Return (findings, files_scanned) over `paths`."""
    bad = []
    scanned = 0
    for path in paths:
        p = Path(path)
        try:
            raw = p.read_bytes()
        except OSError:
            continue
        if b"\0" in raw:  # binary; and no fixture is binary
            continue
        scanned += 1
        for n, token, why in findings_in(raw.decode("utf-8", "replace"), str(path)):
            bad.append("%s:%d: %s -- %s" % (path, n, token, why))
    return bad, scanned


def selftest():
    """The checker must reject what it claims to catch. A lint that cannot fail is
    a comment with extra steps."""
    checks = 0

    def ok(cond, what):
        nonlocal checks
        checks += 1
        if not cond:
            raise SystemExit("opsec_lint selftest FAILED: " + what)

    def hits(text, path="test/fixtures/x.txt"):
        return findings_in(text, path)

    # Assembled at run time on purpose. This file must contain no address-shaped
    # literal of its own, or the checker would need an exemption for itself -- and
    # that is the one exemption that would make it worthless. Concatenating the
    # halves keeps the bytes out of the file while still giving the regex a
    # complete address to reject.
    captured = "9c:5c:8e" + ":12:34:56"
    radio = "a4:2b:8c" + ":0d:11:22"
    vendored = "1a:2b:3c" + ":4d:5e:6f"

    ok(not hits("BSS 02:00:5e:00:53:0a(on wlan1)"), "documentation address allowed")
    ok(not hits("BSS xx:xx:xx:xx:xx:xx (on wlan1)"), "redacted address allowed")
    ok(not hits('mac_of("d4:bb:e6:11:22:33", want);'), "allowlisted test OUI allowed")
    ok(not hits("BSS 00:03:7f:50:00:01"), "published firmware-default constant allowed")
    ok(bool(hits("BSS " + captured + "(on wlan1)")), "captured-looking address rejected")
    ok(bool(hits("addr " + radio)), "captured radio address rejected")
    ok(bool(hits("BSS " + captured, "README.md")), "address rule applies to docs")
    ok(not hits("BSS " + vendored, "src/detect/generated/x.h"),
       "vendored signature tables are out of scope")
    ok(not hits("\tSSID: demo-net-alpha"), "invented fixture name allowed")
    ok(not hits("\tSSID: <redacted>", "docs/probe-unit-a.txt"), "redacted name allowed")
    ok(bool(hits("\tSSID: linksys")), "real-looking fixture name rejected")
    ok(bool(hits("\tSSID: NETGEAR-5G", "docs/probe-1.txt")),
       "real-looking probe name rejected")
    ok(not hits('strncmp(p, "SSID:", 5)'), "code mentioning SSID: is not a fixture name")

    # The deny list has to bite, and the replacement label must not. The tokens come from
    # BANNED itself, so this check carries no identifier of its own either.
    serial, handle = BANNED[0][0], BANNED[1][0]
    ok(bool(hits("verified on unit " + serial, "README.md")), "a unit serial is rejected")
    ok(bool(hits("Copyright " + handle, "NOTICE")), "a personal handle is rejected")
    ok(bool(hits(handle.upper(), "AGENTS.md")), "the deny list is case-insensitive")
    ok(bool(hits("BSS " + serial + ", hand-copied from a probe", "docs/probe-unit-a.txt")),
       "the deny list applies to probe dumps too")
    ok(not hits("measured on unit-a, 2026-12-08"), "the unit-a label is allowed")
    ok(not hits("words that merely contain a username-like run"), "ordinary prose is allowed")

    f = hits("BSS " + captured)
    ok(len(f) == 1, "one finding per offending line")
    ok(f[0][0] == 1 and f[0][1] == captured and f[0][2],
       "the finding carries line, token and reason")
    return checks


def main(argv):
    if "--selftest" in argv:
        print("opsec_lint selftest: %d checks passed" % selftest())
        return 0

    paths = [a for a in argv if not a.startswith("-")]
    unknown = [a for a in argv if a.startswith("-") and a != "--selftest"]
    if unknown:
        print("opsec_lint: unknown option %s" % unknown[0], file=sys.stderr)
        return 2

    if not paths:
        paths = tracked_files()

    bad, scanned = scan(paths)
    if bad:
        for line in bad:
            print("opsec_lint: " + line, file=sys.stderr)
        print("opsec_lint: %d finding(s) -- AGENTS.md rule 9: no capture data in git. "
              "Use a documentation address (02:00:5e:00:53:xx) and invent the name."
              % len(bad), file=sys.stderr)
        return 1

    print("opsec_lint: %d files scanned, no capture-shaped data (rule 9)" % scanned)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

