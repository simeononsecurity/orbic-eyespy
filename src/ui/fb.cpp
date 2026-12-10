// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors

#include "ui/fb.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr const char *kFbPath = "/dev/fb0";

int g_fd = -1;
bool g_virtual = false;  // in-memory panel: compose, never write to a device
int g_w = 0;
int g_h = 0;      // height of the bottom half (buffer rows), after open
int g_bpp = 0;
uint8_t *g_buf = nullptr;
size_t g_buf_len = 0;
off_t g_offset = 0;
bool g_reported = false;  // one loud write failure, not one per frame

/* RGB565, little-endian — the packing RayHunter uses for this panel. */
constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

constexpr uint16_t kBlack = rgb565(0, 0, 0);
constexpr uint16_t kWhite = rgb565(255, 255, 255);
constexpr uint16_t kGreen = rgb565(0, 255, 0);
constexpr uint16_t kAmber = rgb565(255, 165, 0);
constexpr uint16_t kRed = rgb565(255, 0, 0);
constexpr uint16_t kYellow = rgb565(255, 255, 0);
constexpr uint16_t kLime = rgb565(0x30, 0xFC, 0x00);   /* eye-spy's 0x37E0 */
constexpr uint16_t kGrey = rgb565(0xC6, 0xC6, 0xC6);   /* explanatory text */
constexpr uint16_t kDim = rgb565(0x84, 0x84, 0x84);    /* "nothing to report" */

/* Layout, in rows of the half we own. Every line is 7 rows of glyph with 2 rows of
   air under it; six lines ending at row 62 leave the bottom edge of the panel
   unclipped, which is what the last-ink-row assertion in the suite pins. */
constexpr int kBandH = 9;
constexpr int kLineY[6] = {11, 20, 29, 38, 47, 56};

uint16_t severity_color(int sev) {
    switch (sev) {
        case 2: return kRed;
        case 1: return kAmber;
        default: return kGreen;
    }
}

/* Signal strength is coloured the way eye-spy colours its bars, so "how close is
   this thing" reads without parsing the number. Thresholds are its mbe_rssiColor. */
uint16_t rssi_color(int rssi) {
    if (rssi > -55) return kGreen;
    if (rssi > -65) return kLime;
    if (rssi > -75) return kYellow;
    if (rssi > -85) return kAmber;
    return kRed;
}

/* 5x7 font, column-major, bit 0 = top row. Standard public-domain glyph set,
   limited to the characters the panel actually prints. */
const uint8_t *glyph(char c) {
    static const uint8_t kDigits[10][5] = {
        {0x3E, 0x51, 0x49, 0x45, 0x3E}, {0x00, 0x42, 0x7F, 0x40, 0x00},
        {0x42, 0x61, 0x51, 0x49, 0x46}, {0x21, 0x41, 0x45, 0x4B, 0x31},
        {0x18, 0x14, 0x12, 0x7F, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
        {0x3C, 0x4A, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03},
        {0x36, 0x49, 0x49, 0x49, 0x36}, {0x06, 0x49, 0x49, 0x29, 0x1E},
    };
    static const uint8_t kAlpha[26][5] = {
        {0x7E, 0x11, 0x11, 0x11, 0x7E}, {0x7F, 0x49, 0x49, 0x49, 0x36},
        {0x3E, 0x41, 0x41, 0x41, 0x22}, {0x7F, 0x41, 0x41, 0x22, 0x1C},
        {0x7F, 0x49, 0x49, 0x49, 0x41}, {0x7F, 0x09, 0x09, 0x09, 0x01},
        {0x3E, 0x41, 0x49, 0x49, 0x7A}, {0x7F, 0x08, 0x08, 0x08, 0x7F},
        {0x00, 0x41, 0x7F, 0x41, 0x00}, {0x20, 0x40, 0x41, 0x3F, 0x01},
        {0x7F, 0x08, 0x14, 0x22, 0x41}, {0x7F, 0x40, 0x40, 0x40, 0x40},
        {0x7F, 0x02, 0x0C, 0x02, 0x7F}, {0x7F, 0x04, 0x08, 0x10, 0x7F},
        {0x3E, 0x41, 0x41, 0x41, 0x3E}, {0x7F, 0x09, 0x09, 0x09, 0x06},
        {0x3E, 0x41, 0x51, 0x21, 0x5E}, {0x7F, 0x09, 0x19, 0x29, 0x46},
        {0x46, 0x49, 0x49, 0x49, 0x31}, {0x01, 0x01, 0x7F, 0x01, 0x01},
        {0x3F, 0x40, 0x40, 0x40, 0x3F}, {0x1F, 0x20, 0x40, 0x20, 0x1F},
        {0x3F, 0x40, 0x38, 0x40, 0x3F}, {0x63, 0x14, 0x08, 0x14, 0x63},
        {0x07, 0x08, 0x70, 0x08, 0x07}, {0x61, 0x51, 0x49, 0x45, 0x43},
    };
    static const uint8_t kSpace[5] = {0, 0, 0, 0, 0};
    static const uint8_t kColon[5] = {0x00, 0x36, 0x36, 0x00, 0x00};
    static const uint8_t kDash[5] = {0x08, 0x08, 0x08, 0x08, 0x08};
    static const uint8_t kDot[5] = {0x00, 0x60, 0x60, 0x00, 0x00};
    static const uint8_t kSlash[5] = {0x20, 0x10, 0x08, 0x04, 0x02};
    static const uint8_t kHash[5] = {0x14, 0x7F, 0x14, 0x7F, 0x14};
    /* "~" — the range estimate reads "~56M", not " 56M". Without this glyph an
       unsupported character falls through to kSpace and the approximation mark
       quietly vanishes, which would make a guess look like a measurement. */
    static const uint8_t kTilde[5] = {0x08, 0x04, 0x08, 0x10, 0x08};

    if (c >= '0' && c <= '9') return kDigits[c - '0'];
    if (c >= 'A' && c <= 'Z') return kAlpha[c - 'A'];
    if (c >= 'a' && c <= 'z') return kAlpha[c - 'a'];  // labels are upper-case; accept both
    switch (c) {
        case ':': return kColon;
        case '-': return kDash;
        case '.': return kDot;
        case '/': return kSlash;
        case '#': return kHash;
        case '~': return kTilde;
        default: return kSpace;
    }
}

}  // namespace

namespace {

/* Plot into the bottom-half buffer. y is relative to the top of that buffer. */
inline void put_px(int x, int y, uint16_t color) {
    if (!g_buf || x < 0 || y < 0 || x >= g_w || y >= g_h) return;
    const size_t off = (static_cast<size_t>(y) * static_cast<size_t>(g_w) +
                        static_cast<size_t>(x)) * 2;
    if (off + 1 >= g_buf_len) return;
    g_buf[off] = static_cast<uint8_t>(color & 0xFF);
    g_buf[off + 1] = static_cast<uint8_t>(color >> 8);
}

void fill_rect(int x, int y, int w, int h, uint16_t color) {
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++) put_px(xx, yy, color);
}

void draw_text(int x, int y, const char *s, uint16_t fg, uint16_t bg) {
    if (!s) return;
    for (; *s; s++) {
        const uint8_t *g = glyph(*s);
        for (int col = 0; col < 5; col++) {
            for (int row = 0; row < 7; row++) {
                const bool on = ((g[col] >> row) & 1) != 0;
                put_px(x + col, y + row, on ? fg : bg);
            }
        }
        x += 6;  // 5 px glyph + 1 px spacing
    }
}

/* Width of a string in pixels at 5x7 with 1 px of air: 21 characters fit 128 px. */
int text_w(const char *s) { return s ? static_cast<int>(strlen(s)) * 6 : 0; }

void draw_text_right(int x_right, int y, const char *s, uint16_t fg, uint16_t bg) {
    draw_text(x_right - text_w(s), y, s, fg, bg);
}

/* Read "W,H" from /sys/class/graphics/fb0/{virtual_size,bits_per_pixel}. The
   kernel files are authoritative; 128x128x16 is only the fallback. */
void read_geometry(int *w, int *h, int *bpp) {
    *w = 128;
    *h = 128;
    *bpp = 16;

    if (FILE *vs = fopen("/sys/class/graphics/fb0/virtual_size", "r")) {
        int pw = 0, ph = 0;
        if (fscanf(vs, "%d,%d", &pw, &ph) == 2 && pw > 0 && ph > 0) {
            *w = pw;
            *h = ph;
        }
        fclose(vs);
    }
    if (FILE *bp = fopen("/sys/class/graphics/fb0/bits_per_pixel", "r")) {
        int pb = 0;
        if (fscanf(bp, "%d", &pb) == 1 && pb > 0) *bpp = pb;
        fclose(bp);
    }
}

}  // namespace

/* Push the bottom-half buffer to /dev/fb0.

   pwrite on the long-lived descriptor is what this panel wants: measured good on
   unit-a (the panel holds the pixels and reads them back). What made this
   look broken for a while was two other things entirely — a daemon that exited
   clearing the panel with oe_fb_clear(), and a capture that pulled a stale file.
   Both are worth remembering before blaming the driver.

   The return value is checked and reported once: a failed or short write leaves
   the previous frame on the glass, which looks exactly like a compositor bug. */
bool flush_bottom(void) {
    if (g_virtual) return true;  // composed, deliberately going nowhere
    const ssize_t n = pwrite(g_fd, g_buf, g_buf_len, g_offset);
    if (n != static_cast<ssize_t>(g_buf_len)) {
        if (!g_reported) {
            g_reported = true;
            fprintf(stderr, "[eyespy] fb: wrote %ld of %zu bytes at %ld: %s\n",
                    static_cast<long>(n), g_buf_len, static_cast<long>(g_offset),
                    n < 0 ? strerror(errno) : "short write");
        }
        return false;
    }
    return true;
}

int oe_fb_open(void) {
    if (g_fd >= 0) return 1;

    read_geometry(&g_w, &g_h, &g_bpp);
    if (g_bpp != 16) return 0;  // only RGB565 panels are supported

    g_fd = open(kFbPath, O_WRONLY | O_CLOEXEC);
    if (g_fd < 0) return 0;

    // Bottom half: rows [h/2, h). Offset and length are derived from the real
    // geometry, never hardcoded, so a different panel cannot silently overwrite
    // the half RayHunter owns.
    const int half = g_h / 2;
    const size_t row_bytes = static_cast<size_t>(g_w) * 2;
    g_offset = static_cast<off_t>(half) * static_cast<off_t>(row_bytes);
    g_buf_len = static_cast<size_t>(g_h - half) * row_bytes;
    g_h = g_h - half;  // subsequent y coordinates are buffer-relative
    g_buf = static_cast<uint8_t *>(calloc(g_buf_len, 1));
    if (!g_buf) {
        close(g_fd);
        g_fd = -1;
        return 0;
    }
    return 1;
}

int oe_fb_open_virtual(int w, int h) {
    if (g_buf) return 1;
    // Same limits as the splash parser: a panel this code can address, and no
    // allocation a typo can turn into an OOM.
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) return 0;
    g_w = w;
    g_h = h - h / 2;  // bottom half only: rows we own, buffer-relative
    g_bpp = 16;
    g_offset = 0;
    g_buf_len = static_cast<size_t>(g_h) * static_cast<size_t>(w) * 2;
    g_buf = static_cast<uint8_t *>(calloc(g_buf_len, 1));
    if (!g_buf) return 0;
    g_virtual = true;
    return 1;
}

void oe_fb_close(void) {
    if (g_buf) {
        free(g_buf);
        g_buf = nullptr;
    }
    g_buf_len = 0;
    g_virtual = false;
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
}

int oe_fb_ready(void) { return (g_fd >= 0 || g_virtual) && g_buf != nullptr; }

void oe_fb_format_range(int rssi, char *out, size_t len) {
    if (!out || len == 0) return;
    /* eye-spy's free-space path-loss estimate (mbe_estimateDistanceM), same two
       constants: transmitter power at 1 m = -40 dBm, path-loss exponent 2.

           d = 10 ^ ((-40 - rssi) / 20)

       Tabulated in 5 dB steps instead of computed, for two reasons: this binary is
       linked -static and a powf() call is the only reason it would need libm, and a
       table is reviewable — every entry is a distance a reader can check with a
       calculator. A bucket takes the stronger signal, so the estimate errs toward
       "closer than this", the direction that does not get anyone hurt. Indoor
       multipath makes real ranges shorter than free space predicts, which is the
       same direction: treat it as a hint, not a measurement. */
    static const unsigned kMetres[] = {1, 2, 3, 6, 10, 18, 32, 56, 100, 178, 316, 562, 1000};
    if (rssi >= 0) {  // 0 is what the parser stores when the dump had no signal line
        snprintf(out, len, "--");
        return;
    }
    const int last = static_cast<int>(sizeof(kMetres) / sizeof(kMetres[0])) - 1;
    int idx = (-40 - rssi) / 5;
    if (idx < 0) idx = 0;
    if (idx > last) idx = last;
    const unsigned m = kMetres[idx];
    /* Every token here is at most 5 characters ("~100M"), because the signal line is
       "<dBm> <range>" on the left and the trend word on the right of 128 px: the
       longest pair is "-100DBM ~1KM" (72 px) + "FARTHER" (42 px) = 114 of the 128
       available. A 6-character token would push the trend off the panel at exactly
       the distances where knowing which way the signal is moving matters most. */
    if (m < 1000) {
        snprintf(out, len, "~%uM", m);
    } else if (m % 1000 == 0) {
        snprintf(out, len, "~%uKM", m / 1000);
    } else {
        snprintf(out, len, "~%u.%uKM", m / 1000, (m % 1000) / 100);
    }
}

void oe_fb_format_duration(int secs, char *out, size_t len) {
    if (!out || len == 0) return;
    if (secs < 0) {
        snprintf(out, len, "--");
        return;
    }
    const int h = secs / 3600;
    const int m = (secs % 3600) / 60;
    const int s = secs % 60;
    if (h > 0) {
        snprintf(out, len, "%d:%02d:%02d", h, m, s);
    } else {
        snprintf(out, len, "%d:%02d", m, s);
    }
}

void oe_fb_format_dwell(int secs, char *out, size_t len) {
    if (!out || len == 0) return;
    if (secs < 0) {
        snprintf(out, len, "--");
        return;
    }
    /* 9:59:59 is the widest token that still leaves "LAST 0:04 SEEN " room on a 128 px
       row: 14 + 7 = 21 characters of 6 px = 126 px, plus the 2 px left margin. The dwell
       is the only field on the panel that keeps growing forever, so it is the one that
       gets a ceiling; everything above it is a duration that ends. */
    const int cap = 9 * 3600 + 59 * 60 + 59;
    oe_fb_format_duration(secs > cap ? cap : secs, out, len);
}

const char *oe_fb_trend_word(int trend) {
    return trend > 0 ? "CLOSER" : trend < 0 ? "FARTHER" : "STEADY";
}

void oe_fb_render(const oe_fb_frame_t *f) {
    if (!oe_fb_ready() || !f) return;

    memset(g_buf, 0, g_buf_len);

    const int sev = f->severity;

    // Band: the only element that blinks. A dark frame during an ALERT blink still
    // leaves the six lines below readable, which is the whole point of never
    // blinking the text itself.
    const bool lit = (sev != 2) || f->blink_on;
    const uint16_t band = lit ? severity_color(sev) : kBlack;
    const uint16_t on_band = (sev == 2 && lit) ? kWhite : kBlack;
    fill_rect(0, 0, g_w, kBandH, band);

    const char *word = sev == 2 ? "ALERT" : sev == 1 ? "CAUTION" : "CLEAR";
    draw_text(2, 1, word, on_band, band);

    /* Right side of the band: the score, or the hold countdown while a critical
       alert is pinned. The countdown replaces the score rather than sitting beside
       it because "12S" and "6" would be two numbers meaning different things on one
       row — and the score's magnitude is still readable from the band's colour. */
    char right[16];
    if (f->hold_s > 0) {
        snprintf(right, sizeof(right), "HOLD:%dS", f->hold_s);
    } else {
        snprintf(right, sizeof(right), "SCORE:%d", f->score);
    }
    draw_text_right(g_w - 2, 1, right, on_band, band);

    char line[32];

    /* 1. Scan health, first: a panel that reports nothing is only reassuring if you
       can see that the radio is in fact scanning. A dash means no scan has succeeded
       yet, which is a different state from "a quiet street". */
    if (f->aps < 0) {
        snprintf(line, sizeof(line), "PHASE:%s APS:--", f->phase ? f->phase : "WIFI");
    } else {
        snprintf(line, sizeof(line), "PHASE:%s APS:%d", f->phase ? f->phase : "WIFI",
                 f->aps);
    }
    draw_text(2, kLineY[0], line, kGrey, kBlack);

    /* 2. What was seen. Yellow, like eye-spy's detection line, and it stays on the
       panel after the score has decayed to CLEAR: "what was it" should not vanish
       before the memory of it does. */
    const bool have_type = f->type && f->type[0];
    draw_text(2, kLineY[1], have_type ? f->type : "NO DETECTIONS",
              have_type ? kYellow : kDim, kBlack);

    /* 3. Which device. The address is the actionable part; "--" means the trigger
       carried none (an SSID-only match). Reusing a previous address here would
       misidentify an innocent device, which is the confusion this line removes. */
    const bool have_mac = f->mac && f->mac[0] && strcmp(f->mac, "--") != 0;
    if (have_mac) {
        snprintf(line, sizeof(line), "MAC %s", f->mac);
    } else {
        snprintf(line, sizeof(line), "MAC --");
    }
    draw_text(2, kLineY[2], line, have_mac ? severity_color(sev) : kDim, kBlack);

    /* 4. How close, and whether it is closing. eye-spy draws signal bars, a range
       estimate and a trend arrow; 128 px of 5x7 text holds the number and one word,
       so the dBm carries the colour the bars would have carried. dBm is negative by
       definition, and 0 is what the parser stores when the dump had no signal line —
       so "known" is rssi < 0, not "truthy". */
    if (f->rssi < 0) {
        char range[8];
        oe_fb_format_range(f->rssi, range, sizeof(range));
        snprintf(line, sizeof(line), "%dDBM %s", f->rssi, range);
        draw_text(2, kLineY[3], line, rssi_color(f->rssi), kBlack);

        // Right-aligned trend. The range token is capped at 5 characters so this
        // always has room (see oe_fb_format_range); the gate stays as a guard, since
        // dropping the word is better than painting half of it over the panel edge.
        const char *trend = oe_fb_trend_word(f->trend);
        const int tx = g_w - 2 - text_w(trend);
        if (2 + text_w(line) + 4 <= tx) {
            const uint16_t tc = f->trend > 0 ? kRed : f->trend < 0 ? kGreen : kDim;
            draw_text(tx, kLineY[3], trend, tc, kBlack);
        }
    } else {
        draw_text(2, kLineY[3], "SIGNAL --", kDim, kBlack);
    }

    /* 5. How long — the row that history made possible. Two durations, both labelled,
       because the panel has one row for "how long" and there are two questions a person
       asks in that row: how long since this thing last raised the panel, and how long it
       has been here at all. A device that has been sitting there for ten minutes is a
       different situation from one that just appeared, and v1.1.0 could not say it.

       Without history (dwell_s < 0, i.e. --history 0) this falls back to exactly the
       v1.1.0 line, so the flag is a real off switch rather than a different panel. */
    if (f->dwell_s < 0) {
        if (f->last_alert_s < 0) {
            draw_text(2, kLineY[4], "LAST ALERT --", kDim, kBlack);
        } else if (f->last_alert_s < 5) {
            draw_text(2, kLineY[4], "LAST ALERT NOW", kRed, kBlack);
        } else {
            char when[16];
            oe_fb_format_duration(f->last_alert_s, when, sizeof(when));
            snprintf(line, sizeof(line), "LAST ALERT %s", when);
            draw_text(2, kLineY[4], line, kGrey, kBlack);
        }
    } else {
        char seen[16];
        oe_fb_format_dwell(f->dwell_s, seen, sizeof(seen));

        if (f->gone_s >= 0) {
            /* A memory, dimmed: "we watched it for 1:12 and lost it 0:07 ago". The colour
               is the same grey as a decayed label, so a panel that is telling you about
               something that is no longer there cannot be mistaken for a live reading. */
            char ago[16];
            oe_fb_format_dwell(f->gone_s, ago, sizeof(ago));
            snprintf(line, sizeof(line), "GONE %s SEEN %s", ago, seen);
            draw_text(2, kLineY[4], line, kDim, kBlack);
        } else if (f->last_alert_s < 0) {
            snprintf(line, sizeof(line), "LAST -- SEEN %s", seen);
            draw_text(2, kLineY[4], line, kGrey, kBlack);
        } else if (f->last_alert_s < 5) {
            /* NOW for five seconds, then it becomes a clock: a line that always shouts
               stops being read. */
            snprintf(line, sizeof(line), "LAST NOW SEEN %s", seen);
            draw_text(2, kLineY[4], line, kRed, kBlack);
        } else {
            char when[16];
            oe_fb_format_dwell(f->last_alert_s, when, sizeof(when));
            snprintf(line, sizeof(line), "LAST %s SEEN %s", when, seen);
            draw_text(2, kLineY[4], line, kGrey, kBlack);
        }
    }

    /* 6. The decaying tallies, coloured by what they count. Eye Spy replaced a bare
       "total events" counter with these because the old figure was widely misread as
       an alert count. Both pegged at 99 fits the width exactly. */
    char tallies[24];
    snprintf(tallies, sizeof(tallies), "ALERTS:%u", f->alerts);
    draw_text(2, kLineY[5], tallies, kRed, kBlack);
    snprintf(line, sizeof(line), " CAUTIONS:%u", f->cautions);
    draw_text(2 + text_w(tallies), kLineY[5], line, kYellow, kBlack);

    // A short write only drops this frame; the next tick re-renders.
    const bool wrote = flush_bottom();
    // OE_FB_DEBUG=1 answers "did we compose anything at all" and "did the driver
    // keep it", which are different questions from "did write() succeed" — and the
    // two that actually cost time here.
    if (getenv("OE_FB_DEBUG")) {
        size_t nz = 0;
        for (size_t i = 0; i < g_buf_len; i++) {
            if (g_buf[i]) nz++;
        }
        uint8_t back[4] = {0, 0, 0, 0};
        const int fd = open(kFbPath, O_RDONLY | O_CLOEXEC);
        if (fd >= 0 && lseek(fd, g_offset, SEEK_SET) >= 0) {
            (void)read(fd, back, sizeof(back));
        }
        if (fd >= 0) close(fd);
        fprintf(stderr, "[eyespy] fb: composed %zu/%zu nz, wrote=%d, readback=%02x %02x %02x %02x\n",
                nz, g_buf_len, wrote ? 1 : 0, back[0], back[1], back[2], back[3]);
    }
}

/* The boot screen. Shown from the first moment the panel is open until the first
   scan succeeds — measured on unit-a, that window is ~15 s on every boot
   because rcS starts the daemon before wlan1 is up, and until then there is no
   status to show. So this is not decoration: it is what the glass says while the
   radio is still coming up, and it replaces "blank panel" in that window. */
void oe_fb_splash(const uint16_t *px, int w, int h, const char *title, const char *status) {
    if (!oe_fb_ready() || !px || w <= 0 || h <= 0) return;

    memset(g_buf, 0, g_buf_len);

    const int text_w = (title || status) ? 6 * 8 : 0;  // up to 8 chars of 6 px
    const int gutter = 6;
    const bool beside = text_w > 0 && w + gutter + text_w <= g_w;
    const int x0 = beside ? 2 : (g_w - w) / 2;
    const int y0 = (g_h - h) / 2;

    for (int yy = 0; yy < h; yy++) {
        for (int xx = 0; xx < w; xx++) {
            put_px(x0 + xx, y0 + yy, px[yy * w + xx]);
        }
    }

    if (beside) {
        const int tx = x0 + w + gutter;
        const int ty = g_h / 2 - 8;
        if (title) draw_text(tx, ty, title, kWhite, kBlack);
        if (status) draw_text(tx, ty + 10, status, kGreen, kBlack);
    }

    (void)flush_bottom();
}

void oe_fb_clear(void) {
    if (!oe_fb_ready()) return;
    memset(g_buf, 0, g_buf_len);
    (void)flush_bottom();
}

int oe_fb_export(const char *path) {
    if (!path || !g_buf || g_buf_len == 0) return 0;
    FILE *fp = fopen(path, "wb");
    if (!fp) return 0;
    const size_t wrote = fwrite(g_buf, 1, g_buf_len, fp);
    const bool closed = fclose(fp) == 0;
    return (closed && wrote == g_buf_len) ? 1 : 0;
}

void oe_fb_selftest(void) {
    printf("[eyespy] fb: path=%s geom=%dx%d bpp=%d bottom_h=%d offset=%ld len=%zu ready=%d\n",
           kFbPath, g_w, g_h, g_bpp, g_h, static_cast<long>(g_offset), g_buf_len,
           oe_fb_ready());
    if (!oe_fb_ready()) {
        printf("[eyespy] fb: not ready — cannot test\n");
        return;
    }

    // Solid green, the CLEAR band colour, so a success is unmistakable.
    for (size_t i = 0; i + 1 < g_buf_len; i += 2) {
        g_buf[i] = 0xE0;      // RGB565 0x07E0 = pure green, little-endian
        g_buf[i + 1] = 0x07;
    }
    const bool wrote = flush_bottom();
    printf("[eyespy] fb: write %s\n", wrote ? "reported success" : "FAILED");

    const int fd = open(kFbPath, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        printf("[eyespy] fb: readback open failed: %s\n", strerror(errno));
        return;
    }
    if (lseek(fd, g_offset, SEEK_SET) < 0) {
        printf("[eyespy] fb: readback seek failed: %s\n", strerror(errno));
        close(fd);
        return;
    }
    uint8_t *chk = static_cast<uint8_t *>(calloc(g_buf_len, 1));
    if (!chk) {
        close(fd);
        return;
    }
    const ssize_t got = read(fd, chk, g_buf_len);
    close(fd);
    size_t nonzero = 0;
    for (size_t i = 0; i < g_buf_len; i++) {
        if (chk[i]) nonzero++;
    }
    printf("[eyespy] fb: readback %ld bytes, %zu non-zero, first=%02x %02x %02x %02x\n",
           static_cast<long>(got), nonzero, chk[0], chk[1], chk[2], chk[3]);
    printf("[eyespy] fb: verdict %s\n",
           (got == static_cast<ssize_t>(g_buf_len) && nonzero > 0)
               ? "the driver holds our pixels"
               : "the driver did NOT keep our pixels");
    free(chk);
}

