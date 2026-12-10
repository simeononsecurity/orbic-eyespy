// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// es_score.h — confidence scoring: weights, decay, re-score cooldown, tallies.
//
// Every numeric constant below is copied VERBATIM from eye-spy's
// src/es_confidence.h / src/activity_counts.h / src/alert_hold.h, so a reviewer
// can diff the two implementations 1:1 and be sure a device scoring 6 on the
// M5Stack also scores 6 on the Orbic. Do not "tidy" these numbers.
//
// The BLE weights are declared here even though Phase 0 scores WiFi only: when
// the BLE engines land behind -DOE_ENABLE_BLE they must not introduce a second
// set of numbers that could drift from eye-spy.

#ifndef OE_ES_SCORE_H
#define OE_ES_SCORE_H

#include <stdint.h>

/* ── Thresholds ─────────────────────────────────────────────────────────── */
#define SCORE_ALERT 6
#define SCORE_CAUTION 3
#define SCORE_DECAY_INTERVAL 60000U   /* ES_EVIDENCE_DECAY_MS: -1 point / 60 s */
#define DETECTION_RESCORE_MS 120000U  /* ES_ENTITY_REPORT_INTERVAL_MS: cooldown */
#define ACTIVITY_DECAY_MS 120000U     /* tallies lose 1 every 2 min */
#define ACTIVITY_COUNT_MAX 99
#define EA_HOLD_MS 15000U             /* critical panel holds 15 s */

/* ── Per-engine weights ─────────────────────────────────────────────────── */
#define PTS_AXON 5
#define PTS_RAYBAN 5
#define PTS_FLOCK_BLE 5
#define PTS_FLOCK_BLE_MFR 5
#define PTS_RAVEN_BLE 5
#define PTS_FLOCK_GATT 5
#define PTS_SKIMMER 5
#define PTS_TRACKER_FOLLOW 6
#define PTS_ODID_BLE 4
#define PTS_ODID_WIFI 4
#define PTS_SOUNDTHINKING 4
#define PTS_MESHCORE 2
#define PTS_IBEACON 2
#define PTS_PERSIST 2
#define PTS_FLOCK_OUI 5
#define PTS_FW_DEFAULT_MAC 6 /* may alert alone: only an unprovisioned camera */
#define PTS_ALPR_OUI 5
#define PTS_FLOCK_SSID 5
#define PTS_ALPR_SSID 4
#define PTS_CAM_OUI 3
#define PTS_CAM_SSID 2
#define PTS_FLOCK_MFR_OUI 2

/* ── Severity ───────────────────────────────────────────────────────────── */
enum { OE_SEV_CLEAR = 0, OE_SEV_CAUTION = 1, OE_SEV_ALERT = 2 };

#define OE_SCORE_COOLDOWN_SLOTS 32

typedef struct {
    int score;
    int severity;          /* OE_SEV_* */
    unsigned alerts;       /* decaying episode tallies */
    unsigned cautions;
    char type[24];         /* last scored detection label; empty until one scores */
    char mac[18];          /* "aa:bb:cc:dd:ee:ff", or "--" when addressless */
    int rssi;              /* dBm of that AP; 0 when the dump carried no signal line */
    uint64_t hold_until_ms; /* while now < this, the panel is pinned */
    uint64_t last_alert_ms; /* when severity last rose to ALERT; meaningless until
                               has_alert. Kept separately from alerts_last_ms because
                               the tally also moves when it decays, and the panel's
                               "how long ago" must not jump forward on a decay tick. */
    bool has_alert;         /* an alert episode has happened. A separate flag because
                               0 is a legal timestamp: the monotonic clock is ~0 at
                               boot, so "last_alert_ms == 0" cannot mean "never" — the
                               first version read a real alert at t=0 as no alert. */

    /* internals */
    uint64_t last_add_ms;
    uint64_t alerts_last_ms;
    uint64_t cautions_last_ms;
    struct {
        char key[26];
        uint64_t until_ms;
    } cool[OE_SCORE_COOLDOWN_SLOTS];
    int cool_n;
} oe_score_state_t;

void oe_score_init(oe_score_state_t *st);

/* Score one detection. Returns 1 when points were added, 0 when the re-score
   cooldown suppressed it (same engine + same key inside 120 s). The panel's
   type/mac/rssi are refreshed even on a suppressed hit, so a still-present device
   keeps being displayed — and keeps reading the same signal strength. */
int oe_score_add(oe_score_state_t *st, const char *engine, int points,
                 const uint8_t mac[6], const char *ssid, int rssi, uint64_t now_ms);

/* Apply time-based decay and re-evaluate severity. Call once per second. */
void oe_score_tick(oe_score_state_t *st, uint64_t now_ms);

/* Monotonic milliseconds (CLOCK_MONOTONIC), the clock all of the above uses. */
uint64_t oe_now_ms(void);

#endif /* OE_ES_SCORE_H */
