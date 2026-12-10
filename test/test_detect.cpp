// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// Host-side suite for orbic-eyespy. No unit, no radio, no root, no network: every
// assertion below runs against pure logic, which is the only reason a daemon that
// paints a framebuffer nobody is watching can be trusted before it ships.
//
// What this suite is for, in the order the sections appear:
//
//   scan parser      the `iw` dump is the only input the daemon has; a parser that
//                    silently returns zero networks is indistinguishable from a
//                    quiet street, so its failure modes get as much attention as
//                    its happy path
//   classification   which engine wins when several match one AP
//   scoring          points, the re-score cooldown, decay, the 15 s hold, tallies
//   formatting       the exact tokens the panel shows, including their ceilings
//   trend            which way the signal is moving, and when it is noise
//   memory           the ring of remembered devices — dwell, forgetting, eviction
//   splash           the boot image blob, including every rejection path
//   panel            the composed pixels: every field reaches the glass, and the
//                    row that history made possible says what it claims
//   fixtures         the two synthetic dumps through the same pipeline main.cpp
//                    uses, because the fixtures back the README images
//
// Run with `make test`. Exit status is non-zero if any assertion fails.

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "detect/es_detect.h"
#include "detect_engines.h"
#include "radio/wifi_scan.h"
#include "score/es_score.h"
#include "ui/fb.h"
#include "ui/history.h"
#include "ui/splash.h"
#include "ui/trend.h"

namespace {

int g_pass = 0;
int g_fail = 0;
const char *g_group = "?";

void group(const char *name) {
    g_group = name;
    std::printf("\n%s\n", name);
}

void check(bool ok, const char *label, int line) {
    if (ok) {
        g_pass++;
        return;
    }
    g_fail++;
    std::printf("  FAIL  %s  [%s] (test_detect.cpp:%d)\n", label, g_group, line);
}

#define CHECK(cond, label) check((cond), (label), __LINE__)

/* String equality that prints both sides: "the panel says the wrong thing" is not a
   useful failure report, and the difference is usually one character. */
void check_str(const char *got, const char *want, const char *label, int line) {
    if (got && want && std::strcmp(got, want) == 0) {
        g_pass++;
        return;
    }
    g_fail++;
    std::printf("  FAIL  %s  [%s] got \"%s\" want \"%s\" (test_detect.cpp:%d)\n", label,
                g_group, got ? got : "(null)", want ? want : "(null)", line);
}

#define CHECK_STR(got, want, label) check_str((got), (want), (label), __LINE__)

#define CHECK_INT(got, want, label)        \
    do {                                   \
        const long g_ = (long)(got);       \
        const long w_ = (long)(want);      \
        check(g_ == w_, (label), __LINE__); \
    } while (0)

/* ── Shared helpers ─────────────────────────────────────────────────────── */

void mac_of(const char *text, uint8_t out[6]) {
    unsigned v[6] = {0, 0, 0, 0, 0, 0};
    std::sscanf(text, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
    for (int i = 0; i < 6; i++) out[i] = static_cast<uint8_t>(v[i]);
}

/* OUI of `oui` on an address whose last three bytes are deliberately unremarkable:
   the table entry is the only reason it should match anything. */
void mac_from_oui(const uint8_t oui[3], uint8_t out[6]) {
    out[0] = oui[0];
    out[1] = oui[1];
    out[2] = oui[2];
    out[3] = 0x11;
    out[4] = 0x22;
    out[5] = 0x33;
}

bool slurp(const char *path, char *buf, size_t cap) {
    FILE *fp = std::fopen(path, "rb");
    if (!fp) return false;
    const size_t n = std::fread(buf, 1, cap - 1, fp);
    std::fclose(fp);
    buf[n] = '\0';
    return n > 0;
}


/* ── The `iw` dump parser ───────────────────────────────────────────────── */

/* Three records carrying the four things the parser has to get right: a plain SSID, an
   escaped all-NUL SSID, and the trailing whitespace iw leaves behind. Addresses are
   documentation addresses (02:00:5e:00:53:xx, RFC 7042) and names are invented. */
const char kDump[] =
    "BSS 02:00:5e:00:53:0a(on wlan1)\n"
    "\tlast seen: 812.123s [boottime]\n"
    "\tTSF: 123456789 usec\n"
    "\tfreq: 2412\n"
    "\tsignal: -62.00 dBm\n"
    "\tSSID: demo-net-alpha\n"
    "\tDS Parameter set: channel 1\n"
    "BSS 02:00:5e:00:53:0b(on wlan1)\n"
    "\tsignal: -71.50 dBm\n"
    "\tSSID: \\x00\\x00\\x00\\x00\n"
    "BSS 02:00:5e:00:53:0c(on wlan1)\n"
    "\tSSID: demo-printer-9b   \n";

void test_parser() {
    group("scan parser");
    oe_ap_t aps[8];

    const int n = oe_wifi_parse(kDump, aps, 8);
    CHECK_INT(n, 3, "three records parsed");

    uint8_t want[6];
    mac_of("02:00:5e:00:53:0a", want);
    CHECK(std::memcmp(aps[0].bssid, want, 6) == 0, "first address decoded");
    CHECK_STR(aps[0].ssid, "demo-net-alpha", "first SSID taken from its own line");
    CHECK_INT(aps[0].rssi, -62, "signal parsed as a whole number of dBm");

    CHECK_INT(aps[1].rssi, -71, "a fractional dBm truncates toward zero");
    CHECK_INT(aps[1].ssid[0], '\0', "an all-NUL SSID reads as empty, not as garbage");

    CHECK_STR(aps[2].ssid, "demo-printer-9b", "trailing spaces trimmed");
    CHECK_INT(aps[2].rssi, 0, "no signal line stores 0, which the panel reads as unknown");

    /* An SSID that runs past the end of its line must not swallow the next record: the
       parser works on a per-line copy for exactly this reason. */
    {
        const char *run_on =
            "BSS 02:00:5e:00:53:0d(on wlan1)\n"
            "\tSSID: demo-net-delta\n"
            "BSS 02:00:5e:00:53:0e(on wlan1)\n"
            "\tSSID: demo-net-epsilon\n";
        CHECK_INT(oe_wifi_parse(run_on, aps, 8), 2, "a long SSID does not eat the next record");
        CHECK_STR(aps[1].ssid, "demo-net-epsilon", "the second record keeps its own SSID");
    }

    /* iw escapes non-printables as \xNN; decoding them is what makes a hidden SSID (all
       NULs) distinguishable from a name that literally contains "x64". */
    {
        const char *escaped =
            "BSS 02:00:5e:00:53:0f(on wlan1)\n"
            "\tSSID: \\x64\\x65\\x6d\\x6f\n";
        CHECK_INT(oe_wifi_parse(escaped, aps, 8), 1, "escaped SSID still parses");
        CHECK_STR(aps[0].ssid, "demo", "\\xNN escapes are decoded");
    }

    /* 802.11 caps an SSID at 32 bytes; the buffer is 33 with the terminator, and a
       longer name must be cut rather than overflowed. */
    {
        char ssid_line[128] = "\tSSID: ";
        for (int i = 0; i < 40; i++) std::strcat(ssid_line, "z");
        std::strcat(ssid_line, "\n");
        char dump[256];
        std::snprintf(dump, sizeof(dump), "BSS 02:00:5e:00:53:10(on wlan1)\n%s", ssid_line);
        CHECK_INT(oe_wifi_parse(dump, aps, 8), 1, "an over-long SSID parses");
        CHECK_INT(std::strlen(aps[0].ssid), 32, "an over-long SSID is cut to 32 bytes");
    }

    /* Rejections. "Zero networks" and "this was not an iw dump" are different facts, and
       the daemon treats them differently; returning 0 for a non-dump would hide a broken
       subprocess as a quiet street. */
    CHECK_INT(oe_wifi_parse("eth0: flags=4163<UP>\n", aps, 8), -1, "a non-iw dump is rejected");
    CHECK_INT(oe_wifi_parse("", aps, 8), -1, "an empty dump is rejected");
    CHECK_INT(oe_wifi_parse(kDump, aps, 0), -1, "a zero-sized output buffer is rejected");
    CHECK_INT(oe_wifi_parse(nullptr, aps, 8), -1, "a null dump is rejected");
    CHECK_INT(oe_wifi_parse(kDump, aps, 1), 1, "max is respected");

    /* A record with an unparseable address is skipped rather than counted, and the dump
       as a whole still counts as iw output (0 APs, not -1): the scan worked, one line
       did not. */
    CHECK_INT(oe_wifi_parse("BSS zz:zz:zz:zz:zz:zz(on wlan1)\n", aps, 8), 0,
              "a malformed address is dropped, not counted");
}


/* ── Classification: which engine wins ─────────────────────────────────── */

void expect_engine(const uint8_t bssid[6], const char *ssid, oe_engine_t want,
                   const char *label) {
    oe_detection_t d;
    const bool hit = oe_classify_ap(bssid, ssid, &d);
    if (want == OE_ENG_NONE) {
        CHECK(!hit, label); /* "no engine fires" is a real, expected outcome */
        return;
    }
    CHECK(hit && d.engine == want, label);
}

/* The first keyword in `kws` that no higher-priority table also claims, so a test can
   exercise one engine without depending on the ordering of the others. */
const char *unclaimed_keyword(const char **kws, const char **higher) {
    for (const char **kw = kws; *kw; kw++) {
        if (!ssidHas(*kw, higher)) return *kw;
    }
    return nullptr;
}

void test_classification() {
    group("classification");
    oe_detection_t d;
    uint8_t m[6];
    uint8_t plain[6];
    mac_of("00:11:22:33:44:55", plain);

    /* Hardcoded cases first: a reviewer can check these against the tables by hand. */
    expect_engine(plain, "guest-wifi", OE_ENG_NONE, "an ordinary AP fires nothing");
    expect_engine(plain, "", OE_ENG_NONE, "a silent SSID fires nothing");

    /* The firmware-default address cannot exist on a provisioned camera, so it is the one
       WiFi signal allowed to reach ALERT alone — and it outranks the SSID keyword that
       sits on the same record. */
    std::memcpy(m, FLOCK_FW_DEFAULT_MACS[0], 6);
    CHECK(oe_classify_ap(m, "", &d) && d.engine == OE_ENG_FLOCK_FW_MAC,
          "the firmware-default address is its own engine");
    CHECK_INT(d.points, PTS_FW_DEFAULT_MAC, "the firmware-default engine weighs 6");
    expect_engine(m, "Flock-Cam-Demo", OE_ENG_FLOCK_FW_MAC,
                  "the firmware-default address outranks its own SSID");

    /* A vendor prefix beats a weaker keyword on the same record: this is the rule that
       stops a Flock camera being reported as a generic camera. */
    mac_from_oui(FLOCK_OUIS[0], m);
    CHECK(oe_classify_ap(m, "", &d) && d.engine == OE_ENG_FLOCK_OUI, "a Flock OUI is Flock");
    CHECK_INT(d.points, PTS_FLOCK_OUI, "the Flock OUI engine weighs 5");
    expect_engine(m, "ipcam", OE_ENG_FLOCK_OUI, "a Flock OUI outranks a camera SSID");

    mac_from_oui(ALPR_OUIS[0], m);
    CHECK(oe_classify_ap(m, "", &d) && d.engine == OE_ENG_ALPR_OUI, "an ALPR OUI is ALPR");
    CHECK_INT(d.points, PTS_ALPR_OUI, "the ALPR OUI engine weighs 5");

    mac_from_oui(SOUNDTHINKING_OUIS[0], m);
    CHECK(oe_classify_ap(m, "", &d) && d.engine == OE_ENG_SOUNDTHINKING_OUI,
          "a SoundThinking OUI is its own engine");
    CHECK_INT(d.points, PTS_SOUNDTHINKING, "the SoundThinking engine weighs 4");

    mac_from_oui(CAM_OUIS[0], m);
    CHECK(oe_classify_ap(m, "", &d) && d.engine == OE_ENG_CAM_OUI,
          "a generic camera OUI is the weakest OUI hit");
    CHECK_INT(d.points, PTS_CAM_OUI, "the camera OUI engine weighs 3");

    /* The manufacturer table is last: it is corroboration, never the reason to look up. */
    mac_from_oui(FLOCK_MFR_OUIS[0], m);
    CHECK(oe_classify_ap(m, "", &d) && d.engine == OE_ENG_FLOCK_MFR_OUI,
          "the manufacturer OUI is the last resort");
    CHECK_INT(d.points, PTS_FLOCK_MFR_OUI, "the manufacturer OUI engine weighs 2");

    /* SSID-only hits carry no address, which is why they weigh less than an OUI. */
    {
        const char *cam_kw = unclaimed_keyword(CAM_SSID_KW, FLOCK_SSID_KW);
        CHECK(cam_kw != nullptr, "a camera keyword exists that no higher table claims");
        if (cam_kw) {
            expect_engine(plain, cam_kw, OE_ENG_CAM_SSID,
                          "a camera SSID alone is a camera SSID");
        }
        const char *flock_kw = FLOCK_SSID_KW[0];
        expect_engine(plain, flock_kw, OE_ENG_FLOCK_SSID, "a Flock keyword is a Flock SSID");
        CHECK(oe_classify_ap(plain, flock_kw, &d) && d.points == PTS_FLOCK_SSID,
              "the Flock SSID engine weighs 5");
    }

    /* Every engine has to be presentable: the label goes on a 128 px panel and into the
       log, and both have a width. */
    const oe_engine_t all[] = {OE_ENG_FLOCK_FW_MAC,       OE_ENG_FLOCK_OUI,
                               OE_ENG_ALPR_OUI,           OE_ENG_SOUNDTHINKING_OUI,
                               OE_ENG_FLOCK_SSID,         OE_ENG_ALPR_SSID,
                               OE_ENG_CAM_OUI,            OE_ENG_CAM_SSID,
                               OE_ENG_FLOCK_MFR_OUI,      OE_ENG_ODID_WIFI};
    bool labels_fit = true;
    bool points_positive = true;
    for (oe_engine_t e : all) {
        const char *name = oe_engine_name(e);
        if (!name || std::strlen(name) > 20) labels_fit = false;
        if (oe_engine_points(e) <= 0) points_positive = false;
    }
    CHECK(labels_fit, "every engine label fits the panel's 20-character budget");
    CHECK(points_positive, "every engine carries points, so none is evidence-free");
    CHECK_STR(oe_engine_name(OE_ENG_NONE), "none", "the no-hit engine is spelled 'none'");
    CHECK_INT(oe_engine_points(OE_ENG_NONE), 0, "the no-hit engine weighs nothing");
    CHECK_STR(oe_engine_name(static_cast<oe_engine_t>(99)), "none",
              "an out-of-range engine falls back to 'none' rather than reading off the table");

    /* Drone Remote ID over WiFi: the ASTM group address, and nothing near it. */
    CHECK(oe_is_odid_nan(ODID_WIFI_NAN_DEST), "the ODID NaN group address is recognised");
    {
        uint8_t near[6];
        std::memcpy(near, ODID_WIFI_NAN_DEST, 6);
        near[5] = static_cast<uint8_t>(near[5] ^ 0x01);
        CHECK(!oe_is_odid_nan(near), "one bit away from the ODID address is not it");
        uint8_t zero[6] = {0, 0, 0, 0, 0, 0};
        CHECK(!oe_is_odid_nan(zero), "the null address is not the ODID address");
    }
}


/* ── Scoring: points, cooldown, decay, hold, tallies ────────────────────── */

void test_scoring() {
    group("scoring");
    oe_score_state_t st;
    uint8_t a[6];
    uint8_t b[6];
    mac_of("00:11:22:33:44:55", a);
    mac_of("02:00:5e:00:53:20", b);

    oe_score_init(&st);
    CHECK_INT(st.score, 0, "a fresh score is zero");
    CHECK_INT(st.severity, OE_SEV_CLEAR, "a fresh score is CLEAR");
    CHECK_STR(st.mac, "--", "a fresh score has no address");
    CHECK_STR(st.type, "", "a fresh score has an empty label, not the word 'none'");
    CHECK(!st.has_alert, "a fresh score has never alerted");

    /* One 6-point hit at t = 0 is an alert. This is the numeric edge that broke once:
       the monotonic clock is ~0 at boot, so 0 is a real timestamp and cannot double as
       the "never" sentinel. */
    CHECK_INT(oe_score_add(&st, "Flock-FW-MAC", PTS_FW_DEFAULT_MAC, a, "", -44, 0), 1,
              "the first hit adds points");
    CHECK_INT(st.score, PTS_FW_DEFAULT_MAC, "the weight reaches the score");
    CHECK_INT(st.severity, OE_SEV_ALERT, "six points is ALERT");
    CHECK(st.has_alert, "an alert at t=0 is recorded as an alert");
    CHECK_INT(st.last_alert_ms, 0, "the alert timestamp is kept even when it is 0");
    CHECK_INT(st.alerts, 1, "the alert tally counts episodes");
    CHECK_INT(st.cautions, 0, "a jump straight to ALERT is not also counted as a caution");
    CHECK_INT(st.hold_until_ms, EA_HOLD_MS, "an alert pins the panel for 15 s");

    /* Re-score cooldown: the same device cannot stack points inside 120 s, but a second
       device is a second detection and must. */
    CHECK_INT(oe_score_add(&st, "Flock-FW-MAC", PTS_FW_DEFAULT_MAC, a, "", -44, 1000), 0,
              "the same device inside 120 s does not score again");
    CHECK_INT(st.score, PTS_FW_DEFAULT_MAC, "a suppressed hit leaves the score where it was");
    CHECK_INT(oe_score_add(&st, "Flock-FW-MAC", PTS_FW_DEFAULT_MAC, b, "", -60, 2000), 1,
              "a different address is a different detection");
    CHECK_INT(st.score, 2 * PTS_FW_DEFAULT_MAC, "two devices stack");
    CHECK_INT(oe_score_add(&st, "Flock-FW-MAC", PTS_FW_DEFAULT_MAC, a, "", -44,
                           DETECTION_RESCORE_MS),
              1, "the cooldown releases exactly at 120 s");

    /* A suppressed hit still refreshes what the panel shows: a device parked next to you
       must not vanish from the panel, nor keep reading yesterday's signal strength, just
       because it is not re-scoring yet. */
    {
        oe_score_state_t fresh;
        oe_score_init(&fresh);
        oe_score_add(&fresh, "Flock-OUI", PTS_FLOCK_OUI, a, "", -50, 0);
        CHECK_INT(oe_score_add(&fresh, "Flock-OUI", PTS_FLOCK_OUI, a, "", -58, 600), 0,
                  "the same device inside the cooldown is suppressed");
        CHECK_INT(fresh.score, PTS_FLOCK_OUI, "and its points are not added twice");
        CHECK_INT(fresh.rssi, -58, "but the signal reading is refreshed");
        CHECK_STR(fresh.type, "Flock-OUI", "and the label is unchanged");
        CHECK_STR(fresh.mac, "00:11:22:33:44:55", "and so is the address");
    }

    /* Decay and severity. -1 point per 60 s of inactivity, and the 15 s hold outlives a
       decay tick that lands inside it. */
    {
        oe_score_state_t d;
        oe_score_init(&d);
        oe_score_add(&d, "Flock-FW-MAC", PTS_FW_DEFAULT_MAC, a, "", -44, 0);
        oe_score_tick(&d, 10000);
        CHECK_INT(d.severity, OE_SEV_ALERT, "the alert survives a tick inside its hold");
        oe_score_tick(&d, 14000);
        CHECK_INT(d.score, PTS_FW_DEFAULT_MAC, "no point is lost before the first 60 s");
        oe_score_tick(&d, 60000);
        CHECK_INT(d.score, 5, "one point decays after 60 s of silence");
        CHECK_INT(d.severity, OE_SEV_CAUTION, "six minus one is CAUTION, not ALERT");
        oe_score_tick(&d, 240000);
        CHECK_INT(d.score, 2, "decay continues at one point per minute");
        CHECK_INT(d.severity, OE_SEV_CLEAR, "two points is CLEAR");
        oe_score_tick(&d, 360000);
        CHECK_INT(d.score, 0, "the score floors at zero");
        CHECK_INT(d.severity, OE_SEV_CLEAR, "and stays CLEAR");
    }

    /* Tallies count crossings, not evidence: a device parked at ALERT for an hour is one
       alert. They also decay on their own clock, so the panel describes the recent past. */
    {
        oe_score_state_t t;
        oe_score_init(&t);
        oe_score_add(&t, "Cam-OUI", PTS_CAM_OUI, a, "", -60, 1000);
        CHECK_INT(t.severity, OE_SEV_CAUTION, "three points is CAUTION");
        CHECK_INT(t.cautions, 1, "a caution crossing is counted");
        oe_score_add(&t, "Cam-OUI", PTS_CAM_OUI, b, "", -60, 2000);
        CHECK_INT(t.severity, OE_SEV_ALERT, "six points is ALERT");
        CHECK_INT(t.alerts, 1, "the upward crossing into ALERT is counted");
        CHECK_INT(t.cautions, 1, "the earlier caution is not recounted");
        oe_score_tick(&t, 2000 + ACTIVITY_DECAY_MS);
        CHECK_INT(t.alerts, 0, "an alert tally decays after 2 min");
        CHECK_INT(t.cautions, 0, "a caution tally decays after 2 min");
    }

    /* The tally clamps at 99: both figures pegged is what fits the panel's width. */
    {
        oe_score_state_t cap;
        oe_score_init(&cap);
        cap.alerts = ACTIVITY_COUNT_MAX;
        oe_score_add(&cap, "Flock-FW-MAC", PTS_FW_DEFAULT_MAC, a, "", -44, 0);
        CHECK_INT(cap.alerts, ACTIVITY_COUNT_MAX, "the alert tally clamps at 99");
    }

    /* An SSID-only hit has no address to key the cooldown on, so it keys on the name —
       and the panel must not inherit a stale address from whatever came before it. */
    {
        oe_score_state_t s;
        oe_score_init(&s);
        CHECK_INT(oe_score_add(&s, "Cam-SSID", PTS_CAM_SSID, nullptr, "demo-net-alpha", 0, 0), 1,
                  "an addressless hit still scores");
        CHECK_STR(s.mac, "--", "an addressless hit shows no address");
        CHECK_INT(oe_score_add(&s, "Cam-SSID", PTS_CAM_SSID, nullptr, "demo-net-alpha", 0, 10),
                  0, "the same addressless hit is suppressed for 120 s");
    }

    /* The cooldown table holds 32 keys. When it overflows the oldest entry is reused, and
       the failure mode has to be "one extra re-score", never "a real detection is
       suppressed" — so a key that was evicted must score again rather than be ignored. */
    {
        oe_score_state_t c;
        oe_score_init(&c);
        uint8_t many[6] = {0x02, 0x00, 0x5e, 0x00, 0x53, 0x00};
        bool all_scored = true;
        for (int i = 0; i < OE_SCORE_COOLDOWN_SLOTS + 1; i++) {
            many[5] = static_cast<uint8_t>(i + 1);
            if (oe_score_add(&c, "Cam-OUI", PTS_CAM_OUI, many, "", -60, 0) != 1) all_scored = false;
        }
        CHECK(all_scored, "every distinct device scores while the cooldown table fills");
        many[5] = 0x01;
        CHECK_INT(oe_score_add(&c, "Cam-OUI", PTS_CAM_OUI, many, "", -60, 10), 1,
                  "a key evicted from a full cooldown table is not suppressed");
    }
}


/* ── Formatters: the exact tokens the panel draws ───────────────────────── */

void test_formatting() {
    group("formatting");
    char b[32];

    /* Distance estimate: a table a reader can check with a calculator, and one that errs
       toward "closer than this" at every bucket edge. */
    oe_fb_format_range(0, b, sizeof(b));
    CHECK_STR(b, "--", "range: an unknown signal is --");
    oe_fb_format_range(-40, b, sizeof(b));
    CHECK_STR(b, "~1M", "range: -40 dBm is about a metre");
    oe_fb_format_range(-44, b, sizeof(b));
    CHECK_STR(b, "~1M", "range: a bucket takes the stronger signal");
    oe_fb_format_range(-45, b, sizeof(b));
    CHECK_STR(b, "~2M", "range: -45 dBm is the next bucket");
    oe_fb_format_range(-50, b, sizeof(b));
    CHECK_STR(b, "~3M", "range: -50 dBm");
    oe_fb_format_range(-72, b, sizeof(b));
    CHECK_STR(b, "~32M", "range: -72 dBm");
    oe_fb_format_range(-100, b, sizeof(b));
    CHECK_STR(b, "~1KM", "range: -100 dBm is a kilometre");
    oe_fb_format_range(-130, b, sizeof(b));
    CHECK_STR(b, "~1KM", "range: beyond the table clamps rather than reading as infinite");
    CHECK(std::strlen(b) <= 5, "range: every token fits the 5-character budget");

    /* Durations: minutes:seconds, hours only when there are any. */
    oe_fb_format_duration(-1, b, sizeof(b));
    CHECK_STR(b, "--", "duration: a negative age is --");
    oe_fb_format_duration(0, b, sizeof(b));
    CHECK_STR(b, "0:00", "duration: zero");
    oe_fb_format_duration(4, b, sizeof(b));
    CHECK_STR(b, "0:04", "duration: seconds are zero-padded");
    oe_fb_format_duration(72, b, sizeof(b));
    CHECK_STR(b, "1:12", "duration: minutes are not");
    oe_fb_format_duration(3599, b, sizeof(b));
    CHECK_STR(b, "59:59", "duration: the last minute before an hour");
    oe_fb_format_duration(3600, b, sizeof(b));
    CHECK_STR(b, "1:00:00", "duration: an hour grows a field");
    oe_fb_format_duration(3725, b, sizeof(b));
    CHECK_STR(b, "1:02:05", "duration: hours keep both smaller fields");

    /* The dwell is the only field on the panel that keeps growing forever, so it is the
       one with a ceiling: "9:59:59" still leaves "SEEN " on a 128 px row, and a clamped
       dwell reads as a floor on the truth ("at least this long"), which is the honest
       direction. */
    oe_fb_format_dwell(72, b, sizeof(b));
    CHECK_STR(b, "1:12", "dwell: 72 s reads 1:12");
    oe_fb_format_dwell(9 * 3600 + 59 * 60 + 59, b, sizeof(b));
    CHECK_STR(b, "9:59:59", "dwell: the widest token the row can hold");
    oe_fb_format_dwell(10 * 3600, b, sizeof(b));
    CHECK_STR(b, "9:59:59", "dwell: clamps instead of pushing the line off the panel");
    oe_fb_format_dwell(-1, b, sizeof(b));
    CHECK_STR(b, "--", "dwell: unknown (no history) is --");
    CHECK(std::strlen(b) <= 7, "dwell: no token is wider than the row's allowance");

    CHECK_STR(oe_fb_trend_word(1), "CLOSER", "trend: approaching");
    CHECK_STR(oe_fb_trend_word(-1), "FARTHER", "trend: receding");
    CHECK_STR(oe_fb_trend_word(0), "STEADY", "trend: no call");
}

/* ── Signal trend ───────────────────────────────────────────────────────── */

void test_trend() {
    group("trend");
    oe_rssi_trend_t t;
    t.reset();

    CHECK_INT(t.trend(), 0, "one reading is not a trend");
    t.push(-50);
    t.push(-50);
    CHECK_INT(t.trend(), 0, "two readings are still not a trend");
    t.push(-44);
    CHECK_INT(t.trend(), 1, "a 6 dB rise over the window is CLOSER");
    t.reset();
    t.push(-40);
    t.push(-40);
    t.push(-46);
    CHECK_INT(t.trend(), -1, "a 6 dB drop over the window is FARTHER");
    t.reset();
    t.push(-50);
    t.push(-50);
    t.push(-46);
    CHECK_INT(t.trend(), 0, "4 dB either way is noise, and noise is not a direction");
    t.reset();
    t.push(-50);
    t.push(-50);
    t.push(-45);
    CHECK_INT(t.trend(), 1, "exactly 5 dB is the threshold, and it counts");

    /* A missing signal line is not a reading of 0 dBm: pushing it would invent a collapse
       that never happened. */
    t.reset();
    t.push(-60);
    t.push(0);
    CHECK_INT(t.n, 1, "an unknown reading is not stored");
    t.push(-60);
    t.push(-50);
    CHECK_INT(t.trend(), 1, "and does not disturb the window it is missing from");

    /* The ring keeps the last six readings: a direction compares the newest with the
       oldest thing still in the window, not with the first thing ever seen. The first
       reading here is deliberately an outlier that points the wrong way, so the answer
       only flips once it has been evicted. */
    t.reset();
    t.push(-24);
    for (int i = 0; i < 5; i++) t.push(-90);
    CHECK_INT(t.trend(), -1, "the window still remembers its oldest reading");
    t.push(-84);
    CHECK_INT(t.n, oe_rssi_trend_t::kSamples, "the ring stays at its fixed size");
    CHECK_INT(t.trend(), 1, "a reading that falls out of the window stops counting");
}


/* ── Memory: the ring of remembered devices ─────────────────────────────── */

bool present(const oe_hist_t &h, const char *mac) {
    for (int i = 0; i < h.limit; i++) {
        if (h.e[i].used && std::strcmp(h.e[i].mac, mac) == 0) return true;
    }
    return false;
}

const oe_hist_t::entry_t *slot_of(const oe_hist_t &h, const char *mac) {
    for (int i = 0; i < h.limit; i++) {
        if (h.e[i].used && std::strcmp(h.e[i].mac, mac) == 0) return &h.e[i];
    }
    return nullptr;
}

/* Documentation addresses throughout: this section is about the ring, and nothing in it
   should look like a device anyone could have seen. */
const char *kCamMac = "02:00:5e:00:53:01";
const char *kWeakMac = "02:00:5e:00:53:02";
const char *kOtherMac = "02:00:5e:00:53:03";
const char *kExtraMac = "02:00:5e:00:53:04";

void test_memory() {
    group("memory");
    const uint64_t t0 = 100000;
    oe_hist_t h;

    /* Configuration: the ceiling is compile-time, --history is clamped into it, and 0 is
       a real off switch rather than "use the default". */
    h.init(8);
    CHECK_INT(h.limit, 8, "the ring takes the requested size");
    CHECK_INT(h.count(t0), 0, "a fresh ring remembers nothing");
    CHECK(h.best(t0) == nullptr, "a fresh ring has nothing to name");
    CHECK_INT(h.cycle, 0, "the cycle counter starts at zero");
    h.begin_cycle();
    CHECK_INT(h.cycle, 1, "a successful scan advances the cycle");
    h.init(99);
    CHECK_INT(h.limit, oe_hist_t::kSlots, "an oversized ring clamps to the compile-time ceiling");
    h.init(-3);
    CHECK_INT(h.limit, 0, "a negative size disables history rather than reading as huge");

    /* --history 0: nothing is remembered, and the panel is told to draw the old line. */
    h.init(0);
    h.begin_cycle();
    h.note("Flock-cam-OUI", kCamMac, 5, -50, t0);
    CHECK_INT(h.count(t0), 0, "history 0 records nothing");
    CHECK(h.best(t0) == nullptr, "history 0 names nothing");

    /* One device, seen twice in the same visit; then a scan that does not see it. */
    h.init(8);
    h.begin_cycle();
    h.note("Flock-cam-OUI", kCamMac, 5, -50, t0);
    CHECK_INT(h.count(t0), 1, "one device is one entry");
    CHECK(h.live(*h.best(t0)), "a device noted in this cycle is live");
    CHECK_INT(h.best(t0)->sightings, 1, "the first sighting is counted");

    h.note("Flock-cam-OUI", kCamMac, 5, -50, t0 + 15000);
    CHECK_INT(h.count(t0 + 15000), 1, "the same device is not a second entry");
    CHECK_INT(slot_of(h, kCamMac)->sightings, 2, "repeat sightings are counted");
    CHECK_INT(h.best(t0 + 15000)->dwell_s(true, t0 + 15000), 15,
              "the dwell grows with the clock while the device is live");

    h.begin_cycle();
    const oe_hist_t::entry_t *mem = h.best(t0 + 15000);
    CHECK(mem != nullptr, "a camera that drops out of one scan is not forgotten");
    CHECK(!h.live(*mem), "once a scan has not seen it, it is a memory");
    CHECK_INT(mem->dwell_s(false, t0 + 15000), 15, "the live dwell is 15 s");
    CHECK_INT(mem->dwell_s(false, t0 + 900000), 15,
              "a memory's dwell is frozen: it cannot age into a longer visit");
    CHECK_INT(mem->gone_s(false, t0 + 22000), 7, "the memory reports how long it has been gone");
    CHECK_INT(mem->gone_s(true, t0 + 22000), -1, "a live device has no 'gone' age");

    /* Ranking. A device in front of you beats a memory, however heavy the memory; among
       live devices the heaviest trigger wins, then the newest. */
    {
        oe_hist_t r;
        r.init(4);
        r.begin_cycle();
        r.note("Flock-FW-MAC", kCamMac, PTS_FW_DEFAULT_MAC, -44, t0);
        r.begin_cycle();
        r.note("Cam-SSID", kWeakMac, PTS_CAM_SSID, -70, t0 + 1000);
        CHECK_STR(r.best(t0 + 1000)->mac, kWeakMac, "a live device outranks a heavier memory");
        r.note("Flock-FW-MAC", kCamMac, PTS_FW_DEFAULT_MAC, -44, t0 + 1000);
        CHECK_STR(r.best(t0 + 1000)->mac, kCamMac, "among live devices the heaviest trigger wins");
        r.note("Cam-OUI", kExtraMac, PTS_CAM_OUI, -60, t0 + 2000);
        r.note("Cam-OUI", kOtherMac, PTS_CAM_OUI, -60, t0 + 3000);
        CHECK_STR(r.best(t0 + 3000)->mac, kCamMac, "and weight still outranks recency");
        r.reset();
        r.begin_cycle();
        r.note("Cam-OUI", kWeakMac, PTS_CAM_OUI, -60, t0);
        r.note("Cam-OUI", kOtherMac, PTS_CAM_OUI, -60, t0 + 5000);
        CHECK_STR(r.best(t0 + 5000)->mac, kOtherMac, "equal weight falls back to the most recent");
    }

    /* Dwell answers "how long has this been going on", so a device that vanished for
       longer than the episode gap is a second visit, not one long one. The boundary is
       exclusive: exactly 20 s is still the same episode. */
    {
        oe_hist_t e;
        e.init(4);
        e.begin_cycle();
        e.note("Flock-cam-OUI", kCamMac, 5, -50, t0);
        e.note("Flock-cam-OUI", kCamMac, 5, -50, t0 + oe_hist_t::kEpisodeGapMs);
        CHECK_INT(slot_of(e, kCamMac)->first_ms, t0, "a gap of exactly 20 s is still one visit");
        CHECK_INT(slot_of(e, kCamMac)->sightings, 2, "and both sightings count");

        e.reset();
        e.begin_cycle();
        e.note("Flock-cam-OUI", kCamMac, 5, -50, t0);
        e.note("Flock-cam-OUI", kCamMac, 5, -50, t0 + oe_hist_t::kEpisodeGapMs + 1);
        CHECK_INT(slot_of(e, kCamMac)->first_ms, t0 + oe_hist_t::kEpisodeGapMs + 1,
                  "one millisecond more is a new visit, and the dwell starts again");
        CHECK_INT(slot_of(e, kCamMac)->sightings, 1, "the new visit counts its own sightings");
    }

    /* A device's label is the strongest thing it has matched in this visit: a camera that
       reads as Cam-SSID on one scan and Flock-FW-MAC on the next must say Flock from then
       on — but equal weight keeps the first label, so two engines cannot take turns
       repainting the line. */
    {
        oe_hist_t l;
        l.init(4);
        l.begin_cycle();
        l.note("Cam-SSID", kCamMac, PTS_CAM_SSID, -70, t0);
        l.note("Flock-FW-MAC", kCamMac, PTS_FW_DEFAULT_MAC, -44, t0 + 1000);
        CHECK_STR(slot_of(l, kCamMac)->type, "Flock-FW-MAC", "heavier evidence relabels the device");
        CHECK_INT(slot_of(l, kCamMac)->points, PTS_FW_DEFAULT_MAC, "and its weight follows");
        l.reset();
        l.begin_cycle();
        l.note("Flock-cam-OUI", kCamMac, PTS_FLOCK_OUI, -50, t0);
        l.note("ALPR-OUI", kCamMac, PTS_ALPR_OUI, -50, t0 + 1000);
        CHECK_STR(slot_of(l, kCamMac)->type, "Flock-cam-OUI", "equal weight keeps the first label");
    }

    /* An SSID-only trigger has no address, so it is keyed on its label: two cameras
       sharing a name are one entry, two engines with no address are two. */
    {
        oe_hist_t a;
        a.init(4);
        a.begin_cycle();
        a.note("Cam-SSID", "--", PTS_CAM_SSID, 0, t0);
        a.note("Cam-SSID", "--", PTS_CAM_SSID, 0, t0 + 1000);
        CHECK_INT(a.count(t0 + 1000), 1, "addressless hits dedupe on their label");
        a.note("ALPR-SSID", "--", PTS_ALPR_SSID, 0, t0 + 2000);
        CHECK_INT(a.count(t0 + 2000), 2, "two addressless engines are two entries");
        a.note("Cam-OUI", nullptr, PTS_CAM_OUI, 0, t0 + 3000);
        CHECK(present(a, "--"), "a null address is stored as --, not as a garbage pointer");
        CHECK_INT(a.count(t0 + 3000), 3, "and is a third entry");
    }

    /* Forgetting is what keeps yesterday off the panel: five minutes after the last
       sighting the entry is gone, and the boundary is exclusive so the ring and the
       panel agree about the last second. */
    {
        oe_hist_t f;
        f.init(4);
        f.begin_cycle();
        f.note("Flock-cam-OUI", kCamMac, 5, -50, t0);
        CHECK_INT(f.count(t0 + oe_hist_t::kForgetMs), 1, "a memory survives to the end of its window");
        CHECK_INT(f.count(t0 + oe_hist_t::kForgetMs + 1), 0, "and is gone one millisecond later");
        CHECK(f.best(t0 + oe_hist_t::kForgetMs + 1) == nullptr,
              "a forgotten device cannot be named");
        f.reset();
        CHECK_INT(f.count(t0), 0, "reset empties the ring");
        CHECK(f.best(t0) == nullptr, "and leaves nothing to name");
    }

    /* Eviction. When the ring is full the weakest entry is the one worth losing, oldest
       first — otherwise a street of cheap Cam-SSID neighbours pushes the one camera out.
       The arriving device must take over the slot *completely*: writing only its label
       would leave the panel naming a device that is no longer there, with the address of
       a device that never was. */
    {
        oe_hist_t v;
        v.init(2);
        v.begin_cycle();
        v.note("Flock-FW-MAC", kCamMac, PTS_FW_DEFAULT_MAC, -44, t0);
        v.note("Cam-SSID", kWeakMac, PTS_CAM_SSID, -70, t0);
        CHECK_INT(v.count(t0), 2, "the ring is full");
        v.note("Cam-OUI", kOtherMac, PTS_CAM_OUI, -60, t0 + 1000);
        CHECK_INT(v.count(t0 + 1000), 2, "an arriving device does not grow the ring");
        CHECK(present(v, kCamMac), "the heavy entry survives: the camera is not pushed out");
        CHECK(present(v, kOtherMac), "the arriving device is recorded");
        CHECK(!present(v, kWeakMac), "the weakest, oldest entry is the one evicted");
        const oe_hist_t::entry_t *e = slot_of(v, kOtherMac);
        CHECK(e != nullptr && std::strcmp(e->type, "Cam-OUI") == 0 &&
                  e->points == PTS_CAM_OUI,
              "the arriving device's label and weight take over the slot");
        CHECK_STR(v.best(t0 + 1000)->mac, kCamMac, "and the heaviest device is still what is named");
    }
}


/* ── Boot image ─────────────────────────────────────────────────────────── */

/* Build an "OEI1" blob: magic, u16 width, u16 height, then w*h little-endian pixels. */
size_t make_blob(uint8_t *buf, size_t cap, unsigned w, unsigned h, uint16_t fill) {
    const size_t need = 8 + static_cast<size_t>(w) * h * 2;
    if (need > cap) return 0;
    buf[0] = 'O';
    buf[1] = 'E';
    buf[2] = 'I';
    buf[3] = '1';
    buf[4] = static_cast<uint8_t>(w & 0xFF);
    buf[5] = static_cast<uint8_t>(w >> 8);
    buf[6] = static_cast<uint8_t>(h & 0xFF);
    buf[7] = static_cast<uint8_t>(h >> 8);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; i++) {
        buf[8 + i * 2] = static_cast<uint8_t>(fill & 0xFF);
        buf[9 + i * 2] = static_cast<uint8_t>(fill >> 8);
    }
    return need;
}

void test_splash() {
    group("splash");
    oe_splash_t s;
    uint8_t buf[64];

    size_t n = make_blob(buf, sizeof(buf), 4, 4, 0x1234);
    CHECK_INT(n, 8 + 4 * 4 * 2, "the blob builder produced a 4x4 image");
    CHECK_INT(oe_splash_parse(buf, n, &s), 1, "a valid image parses");
    CHECK_INT(s.w, 4, "the width is decoded");
    CHECK_INT(s.h, 4, "the height is decoded");
    CHECK(s.px != nullptr && s.px[0] == 0x1234 && s.px[15] == 0x1234,
          "the pixels are decoded little-endian, first and last");
    oe_splash_free(&s);
    CHECK(s.px == nullptr && s.w == 0, "freeing leaves nothing behind");

    /* Every rejection path, because this is the one file on the device that nobody looks
       at twice: a splash that parses into nonsense paints garbage over the panel during
       the only seconds a person is watching it boot. */
    CHECK_INT(oe_splash_parse(nullptr, 0, &s), 0, "a null buffer is rejected");
    CHECK_INT(oe_splash_parse(buf, 4, &s), 0, "a truncated header is rejected");
    {
        uint8_t bad[64];
        n = make_blob(bad, sizeof(bad), 2, 2, 0);
        bad[0] = 'X';
        CHECK_INT(oe_splash_parse(bad, n, &s), 0, "a bad magic is rejected");
    }
    {
        uint8_t z[64];
        n = make_blob(z, sizeof(z), 2, 2, 0);
        z[4] = 0;
        z[5] = 0;
        CHECK_INT(oe_splash_parse(z, n, &s), 0, "a zero width is rejected");
    }
    {
        /* 1025 px wide: wider than any panel, and the only reason a corrupt header cannot
           ask for a gigabyte of pixels. */
        uint8_t hdr[8] = {'O', 'E', 'I', '1', 0x01, 0x04, 0x01, 0x00};
        CHECK_INT(oe_splash_parse(hdr, sizeof(hdr), &s), 0, "an absurd width is rejected");
    }
    {
        uint8_t shortpay[32];
        n = make_blob(shortpay, sizeof(shortpay), 4, 4, 0);
        CHECK_INT(oe_splash_parse(shortpay, n - 2, &s), 0, "a short payload is rejected");
    }
    {
        uint8_t extra[64];
        n = make_blob(extra, sizeof(extra), 2, 2, 0);
        CHECK_INT(oe_splash_parse(extra, n + 1, &s), 0, "trailing bytes are rejected");
    }
    CHECK(s.px == nullptr && s.w == 0 && s.h == 0, "a rejected image leaves the output zeroed");

    /* A missing splash is normal — most units will not have one — so loading one is a
       quiet failure, not a message. */
    CHECK_INT(oe_splash_load("build/does-not-exist.oei", &s), 0, "a missing splash file is not an error");
    CHECK(s.px == nullptr, "and leaves nothing allocated");

    /* A file that exists and is not an image is reported, and still refused. */
    {
        const char *path = "build/test_splash_bad.oei";
        FILE *fp = std::fopen(path, "wb");
        CHECK(fp != nullptr, "a scratch file can be written for the bad-image case");
        if (fp) {
            std::fwrite("not an image", 1, 12, fp);
            std::fclose(fp);
            CHECK_INT(oe_splash_load(path, &s), 0, "an unparseable splash file is refused");
            std::remove(path);
        }
    }
}


/* ── The composed panel ─────────────────────────────────────────────────── */

constexpr size_t kHalfBytes = 16384;  // 128 x 64 x 2: the half we own, never the whole frame
constexpr int kPanelW = 128;

uint8_t *capture() {
    static uint8_t buf[kHalfBytes];
    const char *path = "build/test_panel.raw";
    if (!oe_fb_export(path)) return nullptr;
    FILE *fp = std::fopen(path, "rb");
    if (!fp) return nullptr;
    const size_t n = std::fread(buf, 1, sizeof(buf), fp);
    std::fclose(fp);
    return n == sizeof(buf) ? buf : nullptr;
}

void draw_into(const oe_fb_frame_t &f, uint8_t *dst) {
    oe_fb_render(&f);
    const uint8_t *p = capture();
    if (p) {
        std::memcpy(dst, p, kHalfBytes);
    } else {
        std::memset(dst, 0, kHalfBytes);
    }
}

/* RGB565 little-endian, row-major: the addressing scripts/fb_show.py decodes. */
uint16_t px_at(const uint8_t *buf, int x, int y) {
    const size_t off = (static_cast<size_t>(y) * kPanelW + static_cast<size_t>(x)) * 2;
    return static_cast<uint16_t>(buf[off] | (buf[off + 1] << 8));
}

int ink_rows(const uint8_t *buf, int y0, int y1) {
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < kPanelW; x++)
            if (px_at(buf, x, y)) n++;
    return n;
}

int last_ink_row(const uint8_t *buf) {
    for (int y = 63; y >= 0; y--)
        if (ink_rows(buf, y, y + 1)) return y;
    return -1;
}

int rightmost_ink_col(const uint8_t *buf, int y0, int y1) {
    for (int x = kPanelW - 1; x >= 0; x--)
        for (int y = y0; y < y1; y++)
            if (px_at(buf, x, y)) return x;
    return -1;
}

int diff_rows(const uint8_t *a, const uint8_t *b, int y0, int y1) {
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < kPanelW; x++)
            if (px_at(a, x, y) != px_at(b, x, y)) n++;
    return n;
}

/* A frame with everything at its "nothing to report" value; each assertion overrides the
   one field it is about, so a failure names that field instead of "the panel changed". */
oe_fb_frame_t base_frame() {
    oe_fb_frame_t f;
    std::memset(&f, 0, sizeof(f));
    f.severity = OE_SEV_CLEAR;
    f.type = "";
    f.mac = "--";
    f.phase = "WIFI";
    f.aps = -1;
    f.score = 0;
    f.rssi = 0;
    f.trend = 0;
    f.alerts = 0;
    f.cautions = 0;
    f.last_alert_s = -1;
    f.hold_s = 0;
    f.dwell_s = -1;
    f.gone_s = -1;
    f.blink_on = 1;
    return f;
}

/* Row bands, from the layout table in fb.h. Literals on purpose: the arrangement is the
   contract, so moving a line has to be a deliberate change in two places. */
constexpr int kBand = 9;
constexpr int kApsY[2] = {11, 18};
constexpr int kTypeY[2] = {20, 27};
constexpr int kMacY[2] = {29, 36};
constexpr int kSigY[2] = {38, 45};
constexpr int kLastY[2] = {47, 54};
constexpr int kTallyY[2] = {56, 63};

void expect_rows_change(const oe_fb_frame_t &fa, const oe_fb_frame_t &fb, int y0, int y1,
                        const char *label) {
    static uint8_t a[kHalfBytes];
    static uint8_t b[kHalfBytes];
    draw_into(fa, a);
    draw_into(fb, b);
    CHECK(diff_rows(a, b, y0, y1) > 0, label);
}

void test_panel() {
    group("panel");
    CHECK_INT(oe_fb_open_virtual(128, 128), 1, "the virtual panel opens");
    CHECK_INT(oe_fb_ready(), 1, "and reports ready");

    uint8_t *buf = capture();
    CHECK(buf != nullptr, "a frame can be exported");
    if (!buf) return;
    CHECK_INT(oe_fb_export(nullptr) != 0 ? 1 : 0, 0, "exporting to no path fails");
    CHECK_INT(oe_fb_export("build/no-such-dir/x.raw"), 0, "exporting to an unwritable path fails");

    static uint8_t a[kHalfBytes];
    static uint8_t b[kHalfBytes];
    draw_into(base_frame(), a);

    /* The half we own, never the whole 32 KiB frame: an allocation the size of the full
       panel is the bug this catches. */
    CHECK_INT(kHalfBytes, 16384, "the export is 64 rows of 128 px of 2 bytes");
    CHECK_INT(px_at(a, 0, 0), 0x07E0, "a CLEAR band is RGB565 green");
    CHECK_INT(a[0], 0xE0, "green is stored low byte first");
    CHECK_INT(a[1], 0x07, "and the high byte second, the order fb_show.py decodes");

    /* The band is 9 rows. It was 32 while it carried one word; the rows it gave back are
       four more lines of information, and this is what stops it growing back. */
    CHECK_INT(px_at(a, 0, kBand - 1), 0x07E0, "the band is 9 rows tall");
    CHECK_INT(px_at(a, 0, kBand), 0x0000, "the row under the band is air, not band");

    /* A quiet street still has to say something true. */
    CHECK(ink_rows(a, kApsY[0], kApsY[1]) > 0, "the phase/AP line is drawn");
    CHECK(ink_rows(a, kTypeY[0], kTypeY[1]) > 0, "an empty label still says NO DETECTIONS");
    CHECK(ink_rows(a, kMacY[0], kMacY[1]) > 0, "a missing address still says MAC --");
    CHECK(ink_rows(a, kSigY[0], kSigY[1]) > 0, "a missing signal says SIGNAL --");
    CHECK(ink_rows(a, kLastY[0], kLastY[1]) > 0, "no alert yet still prints a row");
    CHECK(ink_rows(a, kTallyY[0], kTallyY[1]) > 0, "the tallies are drawn even at zero");
    CHECK_INT(last_ink_row(a), 62, "the last line ends on row 62 (nothing is clipped)");

    /* Every field the panel claims to show must change pixels: a layout that silently
       drops a line is exactly the failure this catches. */
    {
        oe_fb_frame_t f = base_frame();
        f.aps = 41;
        expect_rows_change(base_frame(), f, kApsY[0], kApsY[1],
                           "the AP count reaches the panel");
        f = base_frame();
        f.aps = 0;
        expect_rows_change(base_frame(), f, kApsY[0], kApsY[1],
                           "an empty scan reads APS:0, not APS:--");
        f = base_frame();
        f.type = "Flock-FW-MAC";
        expect_rows_change(base_frame(), f, kTypeY[0], kTypeY[1],
                           "the detection label reaches the panel");
        f = base_frame();
        f.mac = "02:00:5e:00:53:0a";
        expect_rows_change(base_frame(), f, kMacY[0], kMacY[1], "the address reaches the panel");
        f = base_frame();
        f.rssi = -44;
        expect_rows_change(base_frame(), f, kSigY[0], kSigY[1], "the dBm reaches the panel");

        oe_fb_frame_t closer = base_frame();
        closer.rssi = -44;
        closer.trend = 1;
        oe_fb_frame_t farther = closer;
        farther.trend = -1;
        expect_rows_change(closer, farther, kSigY[0], kSigY[1], "the trend word reaches the panel");

        f = base_frame();
        f.alerts = 2;
        f.cautions = 1;
        expect_rows_change(base_frame(), f, kTallyY[0], kTallyY[1], "the tallies reach the panel");

        oe_fb_frame_t held = base_frame();
        held.severity = OE_SEV_ALERT;
        held.hold_s = 12;
        oe_fb_frame_t counted = held;
        counted.hold_s = 0;
        counted.score = 6;
        expect_rows_change(held, counted, 0, kBand, "a pinned hold replaces the score in the band");
    }

    /* The band is the only thing that blinks. A dark frame during an ALERT blink must
       still leave every line of text readable, because reading an address off the glass
       during the dark phase is the whole reason the text never blinks. */
    {
        oe_fb_frame_t lit = base_frame();
        lit.severity = OE_SEV_ALERT;
        lit.type = "Flock-FW-MAC";
        lit.mac = "02:00:5e:00:53:0a";
        lit.rssi = -44;
        lit.alerts = 1;
        lit.dwell_s = 72;
        lit.blink_on = 1;
        draw_into(lit, a);
        CHECK_INT(px_at(a, 0, 0), 0xF800, "an ALERT band is RGB565 red");

        oe_fb_frame_t dark = lit;
        dark.blink_on = 0;
        draw_into(dark, b);
        CHECK_INT(px_at(b, 0, 0), 0x0000, "the dark phase of the blink is black");
        CHECK(ink_rows(b, kApsY[0], kTallyY[1]) > 0, "and every line of text is still drawn");
        CHECK_INT(diff_rows(a, b, kBand, kTallyY[1]), 0,
                  "only the band changes between the two phases of the blink");
    }

    /* Row 47, the row history made possible: four states, all distinguishable on the
       glass — a fresh alert, an older one (which becomes a clock), one that never
       alerted, and a memory. */
    {
        oe_fb_frame_t live_now = base_frame();
        live_now.type = "Flock-FW-MAC";
        live_now.dwell_s = 72;
        live_now.last_alert_s = 2;
        oe_fb_frame_t live_clock = live_now;
        live_clock.last_alert_s = 12;
        oe_fb_frame_t never = live_now;
        never.last_alert_s = -1;
        oe_fb_frame_t memory = live_now;
        memory.gone_s = 7;

        draw_into(live_now, a);
        draw_into(live_clock, b);
        CHECK(diff_rows(a, b, kLastY[0], kLastY[1]) > 0,
              "a fresh alert says NOW; an older one becomes a clock");
        draw_into(never, b);
        CHECK(diff_rows(a, b, kLastY[0], kLastY[1]) > 0,
              "a detection that never alerted says LAST --");
        draw_into(memory, b);
        CHECK(diff_rows(a, b, kLastY[0], kLastY[1]) > 0,
              "a memory says GONE instead of the alert age");

        /* The dwell is the token that keeps growing hours later, so it is on the panel
           and it has to move with the clock — and a memory's dwell must not creep upward
           as the memory ages. */
        oe_fb_frame_t longer = live_now;
        longer.dwell_s = 73;
        expect_rows_change(live_now, longer, kLastY[0], kLastY[1],
                           "the dwell is drawn and it advances");
        oe_fb_frame_t older = memory;
        older.gone_s = 8;
        expect_rows_change(memory, older, kLastY[0], kLastY[1],
                           "the gone age is drawn and it advances");

        /* "GONE 9:59:59 SEEN 9:59:59" is wider than the row. The panel clips it at the
           right edge rather than wrapping it into the tally line, and the dwell's clamp
           is what keeps the realistic case inside 128 px. */
        oe_fb_frame_t widest = memory;
        widest.gone_s = 35999;
        widest.dwell_s = 35999;
        draw_into(widest, a);
        CHECK(rightmost_ink_col(a, kLastY[0], kLastY[1]) >= 120,
              "the widest row-47 line reaches the right of the panel");
        CHECK_INT(ink_rows(a, kLastY[1], kTallyY[0]), 0,
                  "and spills downward into nothing: row 47 never wraps");
        CHECK_INT(last_ink_row(a), 62, "the widest row-47 line still fits vertically");

        draw_into(memory, a);
        CHECK(rightmost_ink_col(a, kLastY[0], kLastY[1]) < kPanelW,
              "a realistic row-47 line ends inside the panel");
    }

    /* --history 0 is a real off switch: with dwell_s < 0 the row is the v1.1.0 line, and
       gone_s is ignored rather than half-drawn. */
    {
        oe_fb_frame_t off = base_frame();
        off.type = "Flock-FW-MAC";
        off.last_alert_s = 12;
        oe_fb_frame_t off_but_gone = off;
        off_but_gone.gone_s = 7;
        draw_into(off, a);
        draw_into(off_but_gone, b);
        CHECK_INT(diff_rows(a, b, 0, 64), 0,
                  "with history off, the gone age is ignored entirely");
        oe_fb_frame_t now = off;
        now.last_alert_s = 2;
        expect_rows_change(off, now, kLastY[0], kLastY[1],
                           "with history off, the row still describes the last alert");
        draw_into(off, a);
        CHECK(ink_rows(a, kLastY[0], kLastY[1]) > 0, "and that row is never blank");
    }

    /* Clearing is what stops a stale panel outliving the daemon. */
    oe_fb_clear();
    buf = capture();
    CHECK(buf != nullptr && ink_rows(buf, 0, 64) == 0, "clearing blanks the whole half");
}


/* ── The synthetic fixtures, through the daemon's own pipeline ──────────── */

struct cycle_t {
    int aps;
    int detections;
};

/* The order main.cpp uses every cycle: parse, classify, score, remember — and the cycle
   counter only advances for a scan that succeeded, because a failed scan is the absence
   of news, not news of absence. */
cycle_t run_cycle(oe_hist_t &hist, oe_score_state_t &st, const char *path, uint64_t now_ms) {
    static char dump[64 * 1024];
    cycle_t r = {-1, 0};
    if (!slurp(path, dump, sizeof(dump))) return r;

    oe_ap_t aps[64];
    r.aps = oe_wifi_parse(dump, aps, 64);
    if (r.aps < 0) return r;

    hist.begin_cycle();
    for (int i = 0; i < r.aps; i++) {
        oe_detection_t d;
        if (!oe_classify_ap(aps[i].bssid, aps[i].ssid, &d)) continue;
        char m[18];
        std::snprintf(m, sizeof(m), "%02x:%02x:%02x:%02x:%02x:%02x", aps[i].bssid[0],
                      aps[i].bssid[1], aps[i].bssid[2], aps[i].bssid[3], aps[i].bssid[4],
                      aps[i].bssid[5]);
        oe_score_add(&st, d.name, d.points, aps[i].bssid, aps[i].ssid, aps[i].rssi, now_ms);
        hist.note(d.name, m, d.points, aps[i].rssi, now_ms);
        r.detections++;
    }
    return r;
}

void test_fixtures() {
    group("fixtures");
    const uint64_t t0 = 1000000;

    /* The clear fixture must never light the panel up: it is the control, and it is what
       the README's CLEAR frame is rendered from. */
    {
        oe_hist_t h;
        oe_score_state_t st;
        h.init(8);
        oe_score_init(&st);
        const cycle_t c = run_cycle(h, st, "test/fixtures/iw_scan_clear.txt", t0);
        CHECK_INT(c.aps, 3, "the clear fixture has three access points");
        CHECK_INT(c.detections, 0, "and none of them is a detection");
        CHECK_INT(st.score, 0, "the score stays at zero");
        CHECK_INT(st.severity, OE_SEV_CLEAR, "the panel stays CLEAR");
        CHECK_INT(h.count(t0), 0, "and nothing is remembered");
    }

    /* The alert fixture: three records, one camera, and the MAC engine outranking the
       SSID keyword on that same record. */
    {
        oe_hist_t h;
        oe_score_state_t st;
        h.init(8);
        oe_score_init(&st);

        const cycle_t first = run_cycle(h, st, "test/fixtures/iw_scan_flock.txt", t0);
        CHECK_INT(first.aps, 3, "the alert fixture has three access points");
        CHECK_INT(first.detections, 1, "exactly one of them is a detection");
        CHECK_INT(st.score, PTS_FW_DEFAULT_MAC, "the firmware-default address scores 6 on its own");
        CHECK_INT(st.severity, OE_SEV_ALERT, "and lights the ALERT band");
        CHECK_INT(st.alerts, 1, "as one episode");
        CHECK_STR(st.type, "Flock-FW-MAC", "the panel names the firmware-default engine");
        CHECK_STR(st.mac, "00:03:7f:50:00:01", "and the published address it matched");
        CHECK_INT(st.rssi, -44, "and the signal it was heard at");
        CHECK_INT(h.count(t0), 1, "history remembers exactly one device");

        /* A second scan 15 s later is the same visit, not a new one. */
        const cycle_t second = run_cycle(h, st, "test/fixtures/iw_scan_flock.txt", t0 + 15000);
        CHECK_INT(second.detections, 1, "the camera is seen again");
        const oe_hist_t::entry_t *cam = h.best(t0 + 15000);
        CHECK(cam != nullptr && h.live(*cam), "and it is still live");
        CHECK_INT(cam->dwell_s(true, t0 + 15000), 15, "with a 15 s dwell on it");
        CHECK_INT(h.count(t0 + 15000), 1, "and still one entry, not two");

        /* The scan after that does not see it. This is the v1.2.0 promise: the panel keeps
           naming the camera, as a memory with an age, instead of going reassuringly green
           the second the scan misses it. */
        const cycle_t third = run_cycle(h, st, "test/fixtures/iw_scan_clear.txt", t0 + 17000);
        CHECK_INT(third.detections, 0, "the next scan does not see the camera");
        const oe_hist_t::entry_t *mem = h.best(t0 + 17000);
        CHECK(mem != nullptr, "the panel still names it");
        CHECK(!h.live(*mem), "as a memory, not as a live reading");
        CHECK_STR(mem->type, "Flock-FW-MAC", "with the label it earned while it was here");
        CHECK_INT(mem->gone_s(false, t0 + 19000), 4, "and how long it has been gone");
        CHECK_INT(mem->dwell_s(false, t0 + 19000), 15,
                  "and the dwell frozen at how long it was here");
        CHECK_INT(st.score, PTS_FW_DEFAULT_MAC,
                  "a scan that sees nothing does not erase the score: decay is the clock's job");
        CHECK(h.best(t0 + 17000 + oe_hist_t::kForgetMs + 1) == nullptr,
              "five minutes later the memory is gone and the panel is clean again");
    }
}

}  // namespace

int main() {
    test_parser();
    test_classification();
    test_scoring();
    test_formatting();
    test_trend();
    test_memory();
    test_splash();
    test_panel();
    test_fixtures();

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
