// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// trend.h — which way the signal is moving, as the panel spells it.
//
// eye-spy keeps this next to its display code (mbe_rPush / mbe_rTrend) because the
// question is a display question: a person watching a panel wants to know whether the
// thing they are watching is coming closer, and a raw dBm answers it only if you
// remember the last one. So the daemon keeps a short ring of readings and the renderer
// stays a pure function of the frame it is handed (ADR-0011).
//
// Header-only and free of I/O on purpose: this is the one piece of the panel's
// behaviour that would otherwise only be testable on the glass, and the threshold is
// exactly the kind of constant that gets "tuned" into uselessness without a test.
//
// The threshold is eye-spy's: a 1 dB lead is noise between scans, and a line that
// flips between CLOSER and FARTHER on noise teaches the operator to ignore it.

#ifndef OE_TREND_H
#define OE_TREND_H

struct oe_rssi_trend_t {
    static constexpr int kSamples = 6;  // readings kept; 3 are enough to call a direction
    static constexpr int kDb = 5;       // net change that counts as movement, either way

    int hist[kSamples];
    int n;

    void reset() {
        n = 0;
    }

    /* Feed one reading. rssi >= 0 means the dump carried no signal line, which is not
       a reading of 0 dBm: it is the absence of one, and pushing it would invent a
       collapse in signal that never happened. */
    void push(int rssi) {
        if (rssi >= 0) return;
        if (n == kSamples) {
            for (int i = 1; i < kSamples; i++) hist[i - 1] = hist[i];
            n--;
        }
        hist[n++] = rssi;
    }

    /* +1 approaching, -1 receding, 0 steady (or not enough history yet). Compares the
       newest reading with the oldest in the ring, so it answers "over the last few
       cycles" rather than "since the previous scan". */
    int trend() const {
        if (n < 3) return 0;
        const int delta = hist[n - 1] - hist[0];
        return delta >= kDb ? 1 : delta <= -kDb ? -1 : 0;
    }
};

#endif /* OE_TREND_H */
