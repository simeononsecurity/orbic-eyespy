// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// wifi_scan.h — active 802.11 scan over the Orbic's second VAP.
//
// WHY THIS SHAPE: the RC400L runs `iw` and nl80211 active scan on wlan1 while
// wlan0 keeps serving the hotspot (proven by DagShell's wardriving path, and the
// QCA6174 radio supports both virtual interfaces at once). Splitting the `iw`
// subprocess call from the parser keeps the parser unit-testable on a host with
// no radio and no root — the same discipline eye-spy applies to es_detect.h.

#ifndef OE_WIFI_SCAN_H
#define OE_WIFI_SCAN_H

#include <stddef.h>
#include <stdint.h>

#define OE_SSID_MAX 33 /* 32 bytes + NUL, per 802.11 */

/* Interface used for scanning. wlan0 is the hotspot, so scanning it would
   interrupt clients; wlan1 is the spare VAP. Override at build time with
   -DOE_WIFI_IFACE='"wlan0"' if a unit lacks wlan1. */
#ifndef OE_WIFI_IFACE
#define OE_WIFI_IFACE "wlan1"
#endif

typedef struct {
    uint8_t bssid[6];
    char ssid[OE_SSID_MAX];
    int rssi; /* dBm, negative; 0 when the dump carried no signal line */
} oe_ap_t;

/* Parse an `iw dev <iface> scan` dump into out[]. Pure: no subprocess, no I/O.
   Returns the number of APs written (<= max), or -1 if the dump is not
   recognisably iw output. */
int oe_wifi_parse(const char *dump, oe_ap_t *out, int max);

/* Bring the interface up, run the scan, parse it. Returns count (0 allowed when
   the radio reports nothing), or -1 when `iw` is missing, the interface cannot be
   raised, or the scan failed. Expect -1 in any process without CAP_NET_ADMIN: an
   ADB shell holds CapEff 0xc0 and gets EPERM for every nl80211 operation, so call
   this only from a boot script or an AT+SYSCMD-driven context. */
int oe_wifi_scan(oe_ap_t *out, int max);

#endif /* OE_WIFI_SCAN_H */
