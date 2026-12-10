// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors

#include "score/es_score.h"

#include <cstdio>
#include <cstring>
#include <ctime>

uint64_t oe_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

namespace {

int severity_of(int score) {
    if (score >= SCORE_ALERT) return OE_SEV_ALERT;
    if (score >= SCORE_CAUTION) return OE_SEV_CAUTION;
    return OE_SEV_CLEAR;
}

void format_mac(const uint8_t mac[6], char out[18]) {
    if (!mac) {
        snprintf(out, 18, "--");
        return;
    }
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3],
             mac[4], mac[5]);
}

// Key the cooldown on engine + the *strongest available identifier*. A MAC when
// we have one, else the SSID: an SSID-only hit has no address to key on, and
// using a stale MAC here would let two different cameras suppress each other.
void build_key(char *key, size_t key_len, const char *engine, const uint8_t mac[6],
               const char *ssid) {
    if (mac) {
        char m[18];
        format_mac(mac, m);
        snprintf(key, key_len, "%s/%s", engine, m);
    } else {
        snprintf(key, key_len, "%s/ssid:%s", engine, ssid ? ssid : "");
    }
}

bool cooldown_active(oe_score_state_t *st, const char *key, uint64_t now_ms) {
    for (int i = 0; i < st->cool_n; i++) {
        if (strcmp(st->cool[i].key, key) == 0) {
            if (now_ms < st->cool[i].until_ms) return true;
            st->cool[i].until_ms = now_ms + DETECTION_RESCORE_MS;
            return false;
        }
    }
    if (st->cool_n < OE_SCORE_COOLDOWN_SLOTS) {
        snprintf(st->cool[st->cool_n].key, sizeof(st->cool[st->cool_n].key), "%s", key);
        st->cool[st->cool_n].until_ms = now_ms + DETECTION_RESCORE_MS;
        st->cool_n++;
    } else {
        // Table full: evict index 0 (oldest insertion). At 32 slots and a 2 min
        // window this only matters during an extreme scan; a missed suppression
        // costs at most one extra re-score, never a false negative.
        snprintf(st->cool[0].key, sizeof(st->cool[0].key), "%s", key);
        st->cool[0].until_ms = now_ms + DETECTION_RESCORE_MS;
    }
    return false;
}

}  // namespace

void oe_score_init(oe_score_state_t *st) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    // Empty, not "none": the panel says "NO DETECTIONS" for an empty label, and a
    // literal "none" on the glass read like a detection called "none".
    st->type[0] = '\0';
    snprintf(st->mac, sizeof(st->mac), "%s", "--");
    st->severity = OE_SEV_CLEAR;
}

int oe_score_add(oe_score_state_t *st, const char *engine, int points,
                 const uint8_t mac[6], const char *ssid, int rssi, uint64_t now_ms) {
    if (!st || !engine) return 0;

    // Display state follows the most recent evidence, even when the cooldown below
    // suppresses the points: a device parked next to you must not drop off the
    // panel just because it is not scoring again yet.
    snprintf(st->type, sizeof(st->type), "%s", engine);
    format_mac(mac, st->mac);
    st->rssi = rssi;

    char key[26];
    build_key(key, sizeof(key), engine, mac, ssid);
    if (cooldown_active(st, key, now_ms)) return 0;

    st->score += points;
    st->last_add_ms = now_ms;

    const int before = st->severity;
    const int after = severity_of(st->score);
    st->severity = after;

    // Tallies count *episodes*: only a crossing upward counts, so a device parked
    // at ALERT for an hour is one alert, not thousands.
    if (after > before) {
        if (after == OE_SEV_ALERT) {
            st->alerts = (st->alerts + 1 > ACTIVITY_COUNT_MAX) ? ACTIVITY_COUNT_MAX : st->alerts + 1;
            st->alerts_last_ms = now_ms;
            st->last_alert_ms = now_ms;
            st->has_alert = true;
            st->hold_until_ms = now_ms + EA_HOLD_MS;
        } else if (after == OE_SEV_CAUTION) {
            st->cautions = (st->cautions + 1 > ACTIVITY_COUNT_MAX) ? ACTIVITY_COUNT_MAX : st->cautions + 1;
            st->cautions_last_ms = now_ms;
        }
    }
    return 1;
}

void oe_score_tick(oe_score_state_t *st, uint64_t now_ms) {
    if (!st) return;

    // -1 point per full decay interval of inactivity.
    while (st->score > 0 && st->last_add_ms + SCORE_DECAY_INTERVAL <= now_ms) {
        st->score--;
        st->last_add_ms += SCORE_DECAY_INTERVAL;
    }
    if (st->score == 0) st->severity = OE_SEV_CLEAR;

    // Tallies decay on their own clock so the panel describes the recent past.
    while (st->alerts > 0 && st->alerts_last_ms + ACTIVITY_DECAY_MS <= now_ms) {
        st->alerts--;
        st->alerts_last_ms += ACTIVITY_DECAY_MS;
    }
    while (st->cautions > 0 && st->cautions_last_ms + ACTIVITY_DECAY_MS <= now_ms) {
        st->cautions--;
        st->cautions_last_ms += ACTIVITY_DECAY_MS;
    }

    const int sev = severity_of(st->score);
    // Never drop a severity we are still holding: the 15 s panel must outlive a
    // decay tick that lands mid-hold.
    if (sev < st->severity && now_ms < st->hold_until_ms) return;
    st->severity = sev;
}
