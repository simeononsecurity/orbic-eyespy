// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// history.h — what the panel remembers after the scan that saw it.
//
// The v1.1.0 panel described the *last thing scored* and nothing else, which fails in
// the two ways a detection panel must not:
//
//   1. It forgets. A camera that drops out of one scan (it turned, or the scan missed
//      it) took the panel back to NO DETECTIONS — so a person who looked a few seconds
//      later saw a reassuring green panel that had just been red.
//   2. It flickers. Two triggers in one scan overwrite each other, so the panel showed
//      whichever the loop classified last rather than the worst thing present.
//
// So the daemon keeps a small ring of *devices* (not events): keyed on MAC, holding the
// strongest trigger that device has matched, when it was first and last seen, and how
// many scans in a row have seen it. Three questions fall out of that:
//
//   * live or remembered?   seen this cycle, or a memory with an age on it
//   * dwell                 how long has it been here at all        ("SEEN 1:12")
//   * ranking               live first, then the worst trigger, then newest
//
// Ranking live-first is deliberate: a device in front of you beats a memory, and among
// several live ones the heaviest trigger wins (`Flock-FW-MAC` +6 over `Cam-SSID` +2), so
// the panel names the thing worth acting on rather than the last line of the loop.
//
// Header-only and free of I/O, like ui/trend.h: this is the part of "what the panel
// says" that would otherwise only be testable by watching the glass, and every constant
// here is the kind that gets "tuned" into uselessness without an assertion.

#ifndef OE_HISTORY_H
#define OE_HISTORY_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct oe_hist_t {
    static constexpr int kSlots = 12;  // compile-time ceiling; --history N is clamped to it

    /* A gap this long starts a NEW episode: dwell answers "how long has this been going
       on", so a camera that vanished for half a minute and came back is a second visit,
       not one long one. Longer than the 15 s ALERT hold, shorter than the 60 s decay. */
    static constexpr uint64_t kEpisodeGapMs = 20000;

    /* How long a memory survives once nothing is seeing it. Long enough to glance at the
       panel after the fact, short enough that yesterday's camera is not still on it. */
    static constexpr uint64_t kForgetMs = 300000;

    struct entry_t {
        bool used;
        char type[24];  // strongest trigger this device has matched ("Flock-cam-OUI")
        char mac[18];   // "aa:bb:cc:dd:ee:ff", or "--" for an SSID-only trigger
        int points;     // that trigger's weight: what ranking compares
        int rssi;       // last reading; only drawn while live
        uint64_t first_ms;
        uint64_t last_ms;
        unsigned last_cycle;  // the scan that last saw it
        unsigned sightings;   // scans that saw it in this episode

        /* Liveness is counted in SCANS, not seconds. A device that a later scan no longer
           sees is a memory the moment that scan lands — however long the scan took, and
           with no window to tune. The seconds-based alternative ("seen within the last
           7 s") let a camera stay on the panel as if it were still there for two seconds
           after a scan had already proved otherwise, which is the wrong way to be wrong
           about a surveillance device. Pass the current cycle in; the entry only knows
           which cycle last saw it. */
        bool seen_in(unsigned cycle) const { return used && last_cycle == cycle; }

        /* While it is being seen the dwell grows with the clock; once it is not, the
           dwell freezes at how long it was here. A memory cannot keep ageing into a
           longer visit. */
        int dwell_s(bool live, uint64_t now_ms) const {
            const uint64_t end = live ? now_ms : last_ms;
            return end > first_ms ? static_cast<int>((end - first_ms) / 1000) : 0;
        }

        int gone_s(bool live, uint64_t now_ms) const {
            if (live || now_ms < last_ms) return -1;
            return static_cast<int>((now_ms - last_ms) / 1000);
        }
    };

    entry_t e[kSlots];
    int limit;       // --history N: slots in use; 0 disables history entirely
    unsigned cycle;  // the scan currently being recorded; bumped by begin_cycle()

    void init(int n) {
        memset(this, 0, sizeof(*this));
        limit = n < 0 ? 0 : n > kSlots ? kSlots : n;
    }

    void reset() { memset(e, 0, sizeof(e)); }

    /* One scan succeeded: everything noted from now on belongs to this cycle. Called only
       for a scan that returned, never for a failure — a failed scan is the absence of news,
       not news of absence, so it must not turn a live device into a memory. */
    void begin_cycle() { cycle++; }

    bool live(const entry_t &c) const { return c.seen_in(cycle); }

    /* Record one classified device for one scan. Upserts by address, keeping the
       strongest trigger it has matched in this episode, so a camera that matches
       `Flock-OUI` on one scan and `Cam-SSID` on the next keeps saying Flock. */
    void note(const char *type, const char *mac, int points, int rssi, uint64_t now_ms) {
        if (limit <= 0 || !type || !type[0]) return;
        expire(now_ms);

        const bool addressless = !mac || !mac[0] || strcmp(mac, "--") == 0;

        int slot = -1;
        for (int i = 0; i < limit; i++) {
            if (!e[i].used) continue;
            const bool hit = addressless
                                 ? (strcmp(e[i].mac, "--") == 0 && strcmp(e[i].type, type) == 0)
                                 : (strcmp(e[i].mac, mac) == 0);
            if (hit) {
                slot = i;
                break;
            }
        }

        /* Whether this device already has an entry. `vacant()` can hand back a slot that
           is in use (it evicts the weakest), and that slot is *not* this device — so
           identity has to be rewritten for anything it returns. Getting this wrong is
           subtle and was: with the ring full, an arriving device's label and address were
           never written, so the panel went on naming the device that had just been
           evicted, and the newcomer was dropped silently. */
        const bool fresh = slot < 0;
        if (fresh) slot = vacant();
        if (slot < 0) return;

        entry_t &s = e[slot];
        if (fresh || !s.used) {
            s.used = true;
            snprintf(s.type, sizeof(s.type), "%s", type);
            snprintf(s.mac, sizeof(s.mac), "%s", addressless ? "--" : mac);
            s.points = points;
            s.first_ms = now_ms;
            s.sightings = 0;
        } else if (now_ms > s.last_ms + kEpisodeGapMs) {
            /* Back after a gap: a new visit, so dwell starts again. */
            s.first_ms = now_ms;
            s.sightings = 0;
        } else if (points > s.points) {
            /* Same visit, heavier evidence. Equal weight keeps the first label, which
               stops two engines taking turns repainting the line. */
            snprintf(s.type, sizeof(s.type), "%s", type);
            s.points = points;
        }
        s.last_ms = now_ms;
        s.last_cycle = cycle;
        s.rssi = rssi;
        if (s.sightings < 0xffffu) s.sightings++;
    }

    /* The device the panel should be naming: seen by the latest scan first, then the
       heavier trigger, then the most recent. nullptr when nothing is worth showing, which
       the caller draws as NO DETECTIONS. */
    const entry_t *best(uint64_t now_ms) const {
        const entry_t *win = nullptr;
        for (int i = 0; i < limit; i++) {
            const entry_t &c = e[i];
            if (!c.used || is_stale(c, now_ms)) continue;
            if (!win) {
                win = &c;
                continue;
            }
            const bool cl = live(c), wl = live(*win);
            if (cl != wl) {
                if (cl) win = &c;
                continue;
            }
            if (c.points != win->points) {
                if (c.points > win->points) win = &c;
                continue;
            }
            if (c.last_ms > win->last_ms) win = &c;
        }
        return win;
    }

    /* Distinct devices still inside the forget window. Used by the suite to prove the
       ring dedupes; nothing draws it. */
    int count(uint64_t now_ms) const {
        int n = 0;
        for (int i = 0; i < limit; i++) {
            if (e[i].used && !is_stale(e[i], now_ms)) n++;
        }
        return n;
    }

    void expire(uint64_t now_ms) {
        for (int i = 0; i < kSlots; i++) {
            if (e[i].used && is_stale(e[i], now_ms)) e[i].used = false;
        }
    }

   private:
    static bool is_stale(const entry_t &c, uint64_t now_ms) {
        return now_ms > c.last_ms + kForgetMs;
    }

    /* A free slot, else the one worth losing: the weakest trigger, oldest first. Evicting
       the weakest rather than the oldest keeps a wall of cheap `Cam-SSID` neighbours from
       pushing the one Flock camera out of a full ring. */
    int vacant() const {
        for (int i = 0; i < limit; i++) {
            if (!e[i].used) return i;
        }
        if (limit <= 0) return -1;
        int worst = 0;
        for (int i = 1; i < limit; i++) {
            if (e[i].points < e[worst].points ||
                (e[i].points == e[worst].points && e[i].last_ms < e[worst].last_ms)) {
                worst = i;
            }
        }
        return worst;
    }
};

#endif /* OE_HISTORY_H */
