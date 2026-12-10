// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// main.cpp — orbic-eyespy daemon.
//
// Phase 0 is WiFi-only: one active scan per cycle, every AP classified, the
// score decayed and the bottom-half panel redrawn once a second. BLE slots into
// the same scheduler behind -DOE_ENABLE_BLE once a probe proves the radio
// exists on this firmware (docs/decisions.md ADR-0001).
//
// Log lines are deliberately byte-compatible with eye-spy's serial output so
// `api/eyespy.py` can replay a captured log with no translation layer.

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sys/stat.h>
#include <unistd.h>

#include "detect_engines.h"
#include "radio/wifi_scan.h"
#include "score/es_score.h"
#include "ui/fb.h"
#include "ui/history.h"
#include "ui/splash.h"
#include "ui/trend.h"

namespace {

volatile sig_atomic_t g_stop = 0;

void on_signal(int) { g_stop = 1; }

constexpr int kMaxAps = 64;
constexpr int kDisplayTicks = 5;  // seconds of panel time per scan cycle
constexpr int kPanelW = 128;      // the RC400L's /dev/fb0 geometry; --virtual-panel
constexpr int kPanelH = 128;      // uses it when there is no device to ask
// Release identity, and the only place it is written down: the tag, the tarball in
// `make dist` and this string all come from here (see the release checklist in
// AGENTS.md). A binary that cannot say what it is makes a bug report guesswork.
constexpr const char *kVersion = "1.2.2";
// Where the deploy script stages a converted boot screen. Absent on a unit that
// never had one staged, which is why loading it is allowed to fail quietly.
constexpr const char *kDefaultSplash = "/data/eyespy/splash.raw";
// Devices the panel remembers (`--history N`). 0 turns history off and restores the
// v1.1.0 panel exactly: one device, the last one scored, no age and no dwell.
constexpr int kHistoryDefault = 8;

/* --fake-clock advances the daemon's clock by one panel second per rendered frame
   instead of reading CLOCK_MONOTONIC. Everything the panel says about time — decay,
   the hold countdown, how long a device has been there — comes from this one function,
   so a demo can show "SEEN 1:12" without waiting seventy-two seconds, and two runs of
   `make demo` produce the same bytes. Off by default and refused without
   --virtual-panel: a daemon on the glass must report the real clock. */
bool g_fake_clock = false;
uint64_t g_fake_now = 0;

uint64_t now_ms() { return g_fake_clock ? g_fake_now : oe_now_ms(); }

/* --replay: classify captured `iw dev <iface> scan` dumps instead of scanning.
   Everything downstream — parse, classify, score, history, render — is the same code
   that runs live. Two reasons it exists: a host can drive the daemon to a known ALERT
   without a radio, and on a unit with nothing to find it is the only way to see the
   ALERT panel without inventing an access point.

   A comma-separated list advances one dump per scan cycle, which is what lets the demo
   show a device being seen and then lost — the two states history exists to tell
   apart — out of fixtures, with no radio involved. */
constexpr int kReplayMax = 8;
char *g_replay[kReplayMax] = {nullptr};
int g_replay_n = 0;
int g_replay_i = 0;

const char *replay_dump(void) {
    return g_replay_n ? g_replay[g_replay_i % g_replay_n] : nullptr;
}

char *load_file(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return nullptr;
    const size_t cap = 512 * 1024;
    char *buf = static_cast<char *>(malloc(cap));
    if (!buf) {
        fclose(fp);
        return nullptr;
    }
    const size_t got = fread(buf, 1, cap - 1, fp);
    buf[got] = '\0';
    fclose(fp);
    return buf;
}

void sleep_ms(long ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, nullptr);
}

/* Sleep in slices so SIGTERM interrupts within 250 ms, not a whole tick. */
void idle_second(void) {
    for (int i = 0; i < 4 && !g_stop; i++) sleep_ms(250);
}

/* --dump-frames DIR: one raw RGB565 file per rendered frame, frame_000.raw upward.
   This is how the README animation is built — the frames come out of the same
   compositor that drives the glass, which is what keeps a demo from drifting away
   from the product, and means no captured panel has to be scrubbed of real
   addresses afterwards. Silently does nothing if the directory cannot be created,
   because a demo is not worth failing a daemon over. */
void dump_frame(const char *dir, int seq) {
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof path, "%s/frame_%03d.raw", dir, seq);
    if (!oe_fb_export(path)) fprintf(stderr, "[eyespy] cannot export %s\n", path);
}

const char *severity_word(int sev) {
    return sev == OE_SEV_ALERT ? "ALERT" : sev == OE_SEV_CAUTION ? "CAUTION" : "CLEAR";
}

/* Signal trend for the panel's "CLOSER / FARTHER / STEADY": the ring, the ±5 dB
   threshold and the "no signal line is not a reading" rule live in ui/trend.h so the
   host suite can assert them (ADR-0011). This is just the daemon's one instance. */
oe_rssi_trend_t g_trend = {};

/* The ring of remembered devices (ui/history.h). One instance, sized by --history. */
oe_hist_t g_hist = {};

/* The address the trend ring belongs to. Comparing it each frame is what stops a
   second device inheriting the first one's direction of travel. */
char g_shown_mac[18] = "";

/* One scan cycle: scan, classify, score. Returns APs seen, or -1 on scan error. */
int run_scan(oe_score_state_t *st, oe_ap_t *aps) {
    const char *dump = replay_dump();
    const int n = dump ? oe_wifi_parse(dump, aps, kMaxAps) : oe_wifi_scan(aps, kMaxAps);
    if (n < 0) return -1;
    if (dump) g_replay_i++;  // next cycle replays the next dump in the list
    /* Only a scan that returned opens a new cycle: history decides "still there" by
       comparing the scan that saw a device with the latest one, so a failure to scan
       must not age everything into a memory. */
    g_hist.begin_cycle();

    for (int i = 0; i < n; i++) {
        oe_detection_t d;
        if (!oe_classify_ap(aps[i].bssid, aps[i].ssid, &d)) continue;

        const uint64_t now = now_ms();
        const int added = oe_score_add(st, d.name, d.points, aps[i].bssid, aps[i].ssid,
                                       aps[i].rssi, now);
        /* Note it to history whatever the cooldown said: `st->mac` has just been
           refreshed by the call above, so the entry and the score state name the same
           device, and a camera that is still there keeps its dwell going. */
        g_hist.note(d.name, st->mac, d.points, aps[i].rssi, now);
        /* Trend the address the panel is actually showing, not "whichever AP was
           classified last": st->rssi is refreshed for a suppressed re-score too, so
           the ring and the dBm on the glass stay the same device. */
        g_trend.push(st->rssi);
        if (added) {
            printf("[eyespy] +%d (%s)  score=%d\n", d.points, d.name, st->score);
        } else {
            printf("[eyespy] %s  rssi=%d  (cooldown, score=%d)\n", d.name, aps[i].rssi,
                   st->score);
        }
        fflush(stdout);
    }
    return n;
}

/* The panel frame, assembled from the score state plus what only the loop knows:
   how many APs the last scan returned, and which device the panel is about.
   `aps` is -1 until a scan succeeds, which the panel draws as APS:-- — a different
   claim from "0 APs", and the reason it is not defaulted to 0. */
void render(const oe_score_state_t *st, int aps, int tick, bool steady) {
    const uint64_t now = now_ms();
    oe_fb_frame_t f;
    memset(&f, 0, sizeof(f));
    f.severity = st->severity;
    f.phase = "WIFI";
    f.aps = aps;
    f.score = st->score;
    f.alerts = st->alerts;
    f.cautions = st->cautions;

    /* Which device, decided by history rather than by "whichever AP the loop
       classified last": live first, then the heaviest trigger, then the newest. Two
       cameras in one scan therefore stop taking turns repainting the line, and a
       device that has just dropped out of the scan stays named — with an age on it —
       instead of the panel falling back to NO DETECTIONS and reading as all-clear.
       With --history 0 the ring is empty and this is the score state's single slot,
       which is exactly the v1.1.0 panel. */
    const oe_hist_t::entry_t *e = g_hist.best(now);
    if (e) {
        const bool here = g_hist.live(*e);
        f.type = e->type;
        f.mac = e->mac;
        /* A memory has no current signal reading. Drawing the last dBm it ever had
           would claim a device that is no longer being seen is still 1 m away. */
        f.rssi = here ? e->rssi : 0;
        f.dwell_s = e->dwell_s(here, now);
        f.gone_s = e->gone_s(here, now);
        if (strcmp(e->mac, g_shown_mac) != 0) {
            /* The ring behind CLOSER/FARTHER belongs to one address. Handed another
               device's readings it would report a switch as "approaching". */
            g_trend.reset();
            snprintf(g_shown_mac, sizeof(g_shown_mac), "%s", e->mac);
        }
    } else {
        f.type = st->type;
        f.mac = st->mac;
        f.rssi = st->rssi;
        f.dwell_s = -1;  // unknown: no history, or the ring has nothing to show
        f.gone_s = -1;
    }

    f.trend = g_trend.trend();
    f.last_alert_s = st->has_alert ? static_cast<int>((now - st->last_alert_ms) / 1000)
                                   : -1;
    if (st->hold_until_ms > now) {
        f.hold_s = static_cast<int>((st->hold_until_ms - now + 999) / 1000);
    }
    // 1 Hz blink, and only while the panel is pinned at ALERT. --steady freezes it
    // lit: a blinking panel is a coin flip to photograph, and two six-frame capture
    // runs here both landed on the dark phase and looked like a rendering bug.
    f.blink_on = (steady || (tick % 2) == 0) ? 1 : 0;
    oe_fb_render(&f);
}

}  // namespace

int main(int argc, char **argv) {
    bool use_fb = true;
    bool once = false;
    bool fb_test = false;
    bool keep_frame = false;
    bool steady = false;
    int splash_hold_s = 0;  // >0 forces the boot screen to stay up this long
    int frames = -1;
    int history_n = kHistoryDefault;  // devices the panel remembers; 0 = v1.1.0 panel
    const char *replay_path = nullptr;
    const char *splash_path = nullptr;  // explicit --splash; NULL means the default
    const char *dump_dir = nullptr;     // --dump-frames DIR
    bool virtual_panel = false;         // --virtual-panel: compose, no device
    bool no_splash = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--no-fb") == 0) {
            use_fb = false;
        } else if (strcmp(argv[i], "--once") == 0) {
            once = true;
        } else if (strcmp(argv[i], "--fb-test") == 0) {
            fb_test = true;
        } else if (strcmp(argv[i], "--keep-frame") == 0) {
            keep_frame = true;
        } else if (strcmp(argv[i], "--steady") == 0) {
            steady = true;
        } else if (strcmp(argv[i], "--no-splash") == 0) {
            no_splash = true;
        } else if (strcmp(argv[i], "--splash") == 0 && i + 1 < argc) {
            splash_path = argv[++i];
        } else if (strcmp(argv[i], "--splash-hold") == 0 && i + 1 < argc) {
            splash_hold_s = atoi(argv[++i]);
            if (splash_hold_s < 0) {
                fprintf(stderr, "--splash-hold needs a non-negative count\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = atoi(argv[++i]);
            if (frames <= 0) {
                fprintf(stderr, "--frames needs a positive count\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--replay") == 0 && i + 1 < argc) {
            replay_path = argv[++i];
            /* One path, or a comma-separated list consumed one dump per scan cycle. */
            char *list = const_cast<char *>(replay_path);
            while (*list && g_replay_n < kReplayMax) {
                char *comma = strchr(list, ',');
                if (comma) *comma = '\0';
                g_replay[g_replay_n] = load_file(list);
                if (!g_replay[g_replay_n]) {
                    fprintf(stderr, "cannot read %s\n", list);
                    return 2;
                }
                g_replay_n++;
                if (!comma) break;
                list = comma + 1;
            }
        } else if (strcmp(argv[i], "--history") == 0 && i + 1 < argc) {
            history_n = atoi(argv[++i]);
            if (history_n < 0 || history_n > oe_hist_t::kSlots) {
                fprintf(stderr, "--history needs 0..%d\n", oe_hist_t::kSlots);
                return 2;
            }
        } else if (strcmp(argv[i], "--fake-clock") == 0) {
            g_fake_clock = true;
        } else if (strcmp(argv[i], "--dump-frames") == 0 && i + 1 < argc) {
            dump_dir = argv[++i];
        } else if (strcmp(argv[i], "--virtual-panel") == 0) {
            virtual_panel = true;
        } else if (strcmp(argv[i], "--version") == 0) {
            // Deliberately not folded into the startup banner: ADR-0004 pins the
            // `[eyespy] …` log lines as a wire format that eye-spy's log reader
            // replays, so the banner stays byte-identical and the version gets its
            // own command instead.
            printf("orbic-eyespy %s\n", kVersion);
            return 0;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("usage: %s [--once] [--no-fb] [--history N] [--replay FILE[,FILE...]]\n",
                   argv[0]);
            printf("  --once        run a single scan cycle and exit (no panel)\n");
            printf("  --no-fb       never touch /dev/fb0 (compose-free run)\n");
            printf("  --replay FILE[,FILE...]\n");
            printf("                classify captured `iw dev wlan1 scan` dumps instead of\n");
            printf("                scanning, one per scan cycle; same parse/score/render\n");
            printf("                path, so a comma-separated list can show a device\n");
            printf("                arriving and then leaving\n");
            printf("  --history N   remember the last N devices, so the panel can age a\n");
            printf("                detection instead of forgetting it (default %d; 0 = the\n",
                   kHistoryDefault);
            printf("                v1.1.0 panel: last device only, no dwell)\n");
            printf("  --frames N    render N one-second frames, then exit (implies panel)\n");
            printf("  --steady      never blink the band (for screenshots of an ALERT)\n");
            printf("  --dump-frames DIR  write each rendered frame to DIR/frame_NNN.raw\n");
            printf("  --virtual-panel compose a 128x128 panel in memory, never a device\n");
            printf("  --fake-clock  one panel second per rendered frame instead of the real\n");
            printf("                clock (needs --virtual-panel; reproducible demos)\n");
            printf("  --splash FILE paint FILE (an OEI1 blob from img2rgb565.py) as the\n");
            printf("                boot screen until the first scan succeeds\n");
            printf("  --no-splash   never paint a boot screen\n");
            printf("  --splash-hold N keep the boot screen up for at least N seconds\n");
            printf("  --fb-test     write a solid colour to the bottom half, read it back,\n");
            printf("                print the verdict, exit\n");
            printf("  --version     print the version and exit\n");
            return 0;
        } else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 2;
        }
    }
    if (once) use_fb = false;
    if (g_fake_clock && !virtual_panel) {
        /* A daemon on the glass must report the real clock: "SEEN 1:12" and the decay
           that feeds the band are both derived from it, and a fake one would make the
           panel fiction. Demo-only, therefore, and refused rather than warned about. */
        fprintf(stderr, "--fake-clock needs --virtual-panel\n");
        return 2;
    }

    setvbuf(stdout, nullptr, _IOLBF, 0);  // line-buffered so a piped log is live

    if (dump_dir && mkdir(dump_dir, 0777) != 0 && errno != EEXIST) {
        fprintf(stderr, "cannot create %s: %s\n", dump_dir, strerror(errno));
        return 2;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    oe_score_state_t st;
    oe_score_init(&st);
    g_hist.init(history_n);

    static oe_ap_t aps[kMaxAps];

    printf("[eyespy] orbic-eyespy starting  (phase=WIFI  iface=%s)\n", OE_WIFI_IFACE);
    if (replay_path) printf("[eyespy] replaying %s\n", replay_path);

    if (use_fb) {
        const bool opened = virtual_panel ? oe_fb_open_virtual(kPanelW, kPanelH) : oe_fb_open();
        if (opened) {
            printf("[eyespy] panel: %s\n", virtual_panel ? "128x128 in memory (--virtual-panel)"
                                                         : "bottom half of /dev/fb0");
        } else {
            printf("[eyespy] panel unavailable (no /dev/fb0 or not 16 bpp) — headless\n");
        }
    } else {
        printf("[eyespy] panel disabled by flag\n");
    }

    /* Boot screen: staged by `oe_deploy.sh --install`, converted on the host by
       scripts/img2rgb565.py. An explicit --splash that will not load is a hard
       error (the caller named that file); the default path is allowed to be
       absent, because most units never have one staged. */
    oe_splash_t splash = {0, 0, nullptr};
    if (use_fb && !no_splash) {
        const char *path = splash_path ? splash_path : kDefaultSplash;
        if (oe_splash_load(path, &splash)) {
            printf("[eyespy] splash: %s %dx%d\n", path, splash.w, splash.h);
        } else if (splash_path) {
            fprintf(stderr, "[eyespy] --splash %s: cannot load\n", splash_path);
            oe_fb_close();
            return 2;
        }
    }

    if (fb_test) {
        oe_fb_selftest();
        oe_fb_close();
        return 0;
    }

    /* The boot screen stays up until the first scan actually succeeds — on
       unit-a that is ~15 s after rcS starts this daemon, and before then there
       is no status worth drawing. Painted before the first scan attempt so the
       glass never holds the previous process's frame. */
    const bool have_splash = use_fb && splash.px != nullptr;
    if (have_splash) oe_fb_splash(splash.px, splash.w, splash.h, "EYESPY", "STARTING");
    int dumped = 0;
    if (have_splash && dump_dir) dump_frame(dump_dir, dumped++);

    bool scan_ok = false;
    const uint64_t start_ms = now_ms();
    auto splash_visible = [&]() {
        if (!have_splash) return false;
        if (!scan_ok) return true;  // still waiting for the radio
        return splash_hold_s > 0 &&
               (now_ms() - start_ms) < static_cast<uint64_t>(splash_hold_s) * 1000u;
    };

    int tick = 0;
    int rendered = 0;  // one per displayed second; the --frames budget
    int fail_streak = 0;
    int last_aps = -1;  // APs in the last *successful* scan; the panel draws -1 as "--"
    while (!g_stop) {
        const int n = run_scan(&st, aps);
        if (n < 0) {
            /* Measured: an ADB shell carries CapEff 0xc0, so `iw scan` fails with
               EPERM even as uid 0. Only a boot script or AT+SYSCMD can scan. */
            if (fail_streak++ == 0) {
                printf("[eyespy] scan failed on %s — no `iw`, or no CAP_NET_ADMIN "
                       "(an ADB shell never has it; start from /etc/rcS.d)\n",
                       OE_WIFI_IFACE);
                fflush(stdout);
            }
            /* Retry on a 1 s cadence rather than a 5 s display cycle, and say
               nothing more until it works: rcS starts this daemon before wlan1 is
               up, so on unit-a the first ~30 s of scans fail on every boot. The
               old code logged the same paragraph once per cycle for that whole
               window, which read like a broken daemon instead of a boot race.
               A bounded run (--frames) keeps going through the cycle instead: its
               budget is counted in rendered frames, so skipping them would make it
               wait forever when there is no radio at all. */
            /* Repaint on every failed attempt while we are still waiting for the
               radio. Measured: RayHunter starts its UI a few seconds into the boot
               and paints the whole panel, which erases a boot screen that was
               painted only once — and that one-shot version is exactly what the
               first capture of this feature showed (RayHunter's own splash frame,
               not ours). At 1 Hz ours is the frame the window ends on. */
            if (use_fb && have_splash && !scan_ok) {
                oe_fb_splash(splash.px, splash.w, splash.h, "EYESPY", "STARTING");
            }
            if (!once && frames <= 0) {
                for (int i = 0; i < 4 && !g_stop; i++) sleep_ms(250);
                continue;
            }
        } else {
            if (fail_streak > 0) {
                printf("[eyespy] scan ok on %s after %d failed attempt%s\n", OE_WIFI_IFACE,
                       fail_streak, fail_streak == 1 ? "" : "s");
                fail_streak = 0;
            }
            if (!scan_ok && have_splash) printf("[eyespy] splash: done — first scan\n");
            scan_ok = true;
            last_aps = n;
            printf("[eyespy] status  score=%d  %s  phase=WIFI  aps=%d  alerts=%u cautions=%u\n",
                   st.score, severity_word(st.severity), n, st.alerts, st.cautions);
        }
        fflush(stdout);

        const int ticks = once ? 1 : kDisplayTicks;
        for (int t = 0; t < ticks && !g_stop; t++) {
            oe_score_tick(&st, now_ms());
            if (use_fb) {
                if (splash_visible()) {
                    oe_fb_splash(splash.px, splash.w, splash.h, "EYESPY",
                                 scan_ok ? "SCANNING" : "STARTING");
                } else {
                    render(&st, last_aps, tick, steady);
                }
                if (dump_dir) dump_frame(dump_dir, dumped++);
            } else {
                idle_second();
            }
            /* Advance the demo clock one panel second per frame, after the frame that
               read it — so frame 0 is t=0 and "SEEN 0:00" is honest rather than one
               second stale. */
            if (g_fake_clock) g_fake_now += 1000;
            tick++;
            rendered++;
            /* Counted explicitly: a `break` here would skip the loop update and
               leave the counter behind, which is how the first version of this
               ran forever. */
            if (frames > 0 && rendered >= frames) break;
            if (once) break;
        }
        if (once) break;
        if (frames > 0 && rendered >= frames) break;
    }

    if (use_fb) {
        // Leave no stale panel behind by default: a daemon that dies must not leave
        // an ALERT on the glass. --keep-frame is for screenshots and for comparing
        // what the panel held against what the log said it held.
        if (!keep_frame) oe_fb_clear();
        oe_fb_close();
    }
    oe_splash_free(&splash);
    printf("[eyespy] stopped\n");
    return 0;
}
