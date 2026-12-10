// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// fb.h — the bottom-half status panel on /dev/fb0.
//
// RayHunter owns the *top* of this screen by writing row 0 of the same 128x128
// RGB565 framebuffer once a second. We therefore never write a full frame: we
// render only the bottom half and pwrite it at that half's byte offset, so the
// two daemons compose without coordinating. If a unit's kernel refuses partial
// framebuffer writes (see docs/decisions.md ADR-0003), oe_fb_open() fails and
// the daemon runs headless rather than fighting RayHunter for the screen.
//
// The half we own is 128x64 on the RC400L, and the layout spends it like this —
// the same information eye-spy puts on its 320x240 panel, re-set for 21 characters
// of 5x7 text per line (see ADR-0011):
//
//   row  0.. 8   band, 9 px      "CLEAR"                 "SCORE:6" / "HOLD:12S"
//   row  9                         (blank: one row of air under the band)
//   row 11..17   PHASE:WIFI APS:41                       scan health
//   row 20..26   FLOCK-FW-MAC                            what was seen
//   row 29..35   MAC 00:03:7F:50:00:01                   which device
//   row 38..44   -44DBM ~1M  STEADY                     how close, and closing?
//   row 47..53   LAST 0:04 SEEN 1:12                     how long — two durations
//   row 56..62   ALERTS:1 CAUTIONS:0                     how much, how bad
//
// The band was 32 rows — half of our half — when it only carried one word. Nine
// rows carry that word *and* the score, and the 23 rows it gives back are four more
// lines of information.
//
// Row 47 is the one that changed in v1.2.0: it used to say "LAST ALERT 0:04" and
// nothing else, so the panel could describe when something last scored but never how
// long it had been there, and a device that dropped out of a scan took the whole line
// back to "--". It now carries two labelled durations and up to three states —
// "LAST 0:04 SEEN 1:12" while the device is live, "GONE 0:07 SEEN 1:12" once it is a
// memory (see ui/history.h) — which is the whole row's worth of width for the pair.

#ifndef OE_FB_H
#define OE_FB_H

#include <stddef.h>
#include <stdint.h>

/* Open /dev/fb0 and read its geometry. Returns 1 on success (a 16-bpp
   framebuffer we can address), 0 when the display is unavailable or not RGB565. */
int oe_fb_open(void);

/* Open an in-memory panel of w x h instead of a device, so the compositor can run
   (and be asserted on) where there is no /dev/fb0: CI, a laptop, and the frames
   behind the README animation. Nothing is ever written to a device in this mode —
   flush_bottom() is a no-op success — and it must be asked for explicitly, because
   a daemon that silently painted a phantom panel would be a bug, not a nicety. */
int oe_fb_open_virtual(int w, int h);
void oe_fb_close(void);
int oe_fb_ready(void);

/* One frame's worth of state. A struct rather than eleven positional arguments:
   the fields below are what eye-spy puts on its 320x240 panel, and adding one
   (the APS count, the signal trend) should not silently rotate everyone's
   arguments into the wrong slot. */
typedef struct {
    int severity;           /* OE_SEV_* (0 clear, 1 caution, 2 alert) */
    const char *type;       /* detection label, e.g. "Flock-cam-OUI"; NULL/"" = none */
    const char *mac;        /* "aa:bb:cc:dd:ee:ff", or NULL/"--" for no address */
    const char *phase;      /* scan phase, e.g. "WIFI"; NULL = "WIFI" */
    int aps;                /* APs in the last successful scan; <0 = not yet scanned */
    int score;              /* live confidence score */
    int rssi;               /* dBm of the scoring AP; 0 = the dump carried no signal */
    int trend;              /* -1 signal receding, 0 steady, +1 approaching */
    unsigned alerts;        /* decaying alert tally */
    unsigned cautions;      /* decaying caution tally */
    int last_alert_s;       /* seconds since the last alert episode; -1 = never */
    int hold_s;             /* seconds left on a pinned critical alert; 0 = not pinned */
    int dwell_s;            /* seconds this device has been continuously seen; -1 = unknown
                               (no history, i.e. --history 0, or nothing detected yet) */
    int gone_s;             /* seconds since it was last seen, when it is no longer being
                               seen; -1 = it is live right now (or nothing to show) */
    int blink_on;           /* 0 + severity ALERT draws the band dark: the band is the
                               only element that blinks, so the text stays readable */
} oe_fb_frame_t;

/* Render the panel for one frame. Pure function of `f`: no history is kept here,
   so what the glass shows is exactly what the caller believed. The trend is
   computed by the caller for that reason. */
void oe_fb_render(const oe_fb_frame_t *f);

/* Free-space path-loss estimate for a signal strength, as "~18M" / "~1KM" / "--"
   (rssi >= 0 means the dump carried no signal line). Exposed because the numbers
   are a claim worth asserting: it is twice as far per 6 dB, and a table a reader
   can check is the only way to keep that honest. Every token is 5 characters or
   fewer, which is what leaves room for the trend word beside it. */
void oe_fb_format_range(int rssi, char *out, size_t len);

/* "0:12" / "1:02:05" — minutes:seconds, hours only when there are any. */
void oe_fb_format_duration(int secs, char *out, size_t len);

/* The same, clamped to "9:59:59". Row 47 spends 21 characters on
   "LAST 0:04 SEEN 1:12" — the dwell token is the last one on the line and the only one
   that can still be growing after hours, so it is the one that has to have a ceiling
   rather than pushing itself off the panel. A clamped dwell is a floor on the truth and
   reads as one ("9:59:59" is "at least this long"), which is the honest direction. */
void oe_fb_format_dwell(int secs, char *out, size_t len);

/* "CLOSER" / "FARTHER" / "STEADY" — the 128-px-wide spelling of eye-spy's
   APPROACHING / RECEDING / STABLE. */
const char *oe_fb_trend_word(int trend);

/* Blank the bottom half (used on shutdown so we do not leave a stale panel). */
void oe_fb_clear(void);

/* Write the composed bottom half to `path` as raw RGB565 — the exact bytes
   flush_bottom() would have written, in the layout scripts/fb_show.py decodes.
   Returns 1 on success.

   Exists so the images and the animation in the README come out of this
   compositor rather than out of a camera pointed at the glass: a demo cannot then
   drift from what the product draws, and there is nothing on a real panel that has
   to be anonymised afterwards (the frames are rendered from the synthetic dumps in
   test/fixtures/). */
int oe_fb_export(const char *path);

/* Paint the boot screen: the image centred vertically, with `title` and
   `status` beside it when there is room for them, otherwise the image alone,
   centred. Draws into the same bottom-half buffer as every other frame (never
   the whole panel: RayHunter owns the top — ADR-0003).
     px, w, h   : RGB565 image, already sized by scripts/img2rgb565.py
     title      : first text line, e.g. "EYESPY"; may be NULL
     status     : second text line, e.g. "STARTING"; may be NULL */
void oe_fb_splash(const uint16_t *px, int w, int h, const char *title, const char *status);

/* Diagnostic: fill the bottom half with a solid colour, write it, then read the
   same bytes back through /dev/fb0 and report what came back. This exists because
   "the write returned 16384" and "the panel shows it" turned out to be different
   claims on this hardware; it is what distinguishes them. */
void oe_fb_selftest(void);

#endif /* OE_FB_H */
