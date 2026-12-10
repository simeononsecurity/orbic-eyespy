// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// detect_engines.h — maps one scanned BSS into at most one scored detection.
//
// The pattern tables and matchers come from the ported es_detect.h; this file
// owns only the *policy*: which engine wins when more than one matches an AP,
// and what each engine is called on screen and in the log. Keeping the policy
// here (not in es_detect.h) is what lets the tables stay a verbatim port.

#ifndef OE_DETECT_ENGINES_H
#define OE_DETECT_ENGINES_H

#include <stdint.h>

typedef enum {
    OE_ENG_NONE = 0,
    OE_ENG_FLOCK_FW_MAC,   /* firmware-default radio MAC — exists only on an
                              unprovisioned camera, so it may alert alone */
    OE_ENG_FLOCK_OUI,
    OE_ENG_ALPR_OUI,
    OE_ENG_SOUNDTHINKING_OUI,
    OE_ENG_FLOCK_SSID,
    OE_ENG_ALPR_SSID,
    OE_ENG_CAM_OUI,
    OE_ENG_CAM_SSID,
    OE_ENG_FLOCK_MFR_OUI,
    OE_ENG_ODID_WIFI
} oe_engine_t;

typedef struct {
    oe_engine_t engine;
    const char *name; /* screen + log label, <= 20 chars */
    int points;
} oe_detection_t;

/* Classify one AP. Returns true and fills d on a hit; false when the AP matches
   nothing (the common case, and deliberately unremarkable). First match wins in
   the priority order declared by the enum above. */
bool oe_classify_ap(const uint8_t bssid[6], const char *ssid, oe_detection_t *d);

/* Classify a raw 802.11 frame destination for the OpenDroneID WiFi NaN beacon
   (engine 22). Returns true when dest is the ASTM F3411 NaN group address. */
bool oe_is_odid_nan(const uint8_t dest[6]);

const char *oe_engine_name(oe_engine_t e);

/* Point weight for an engine, from the PTS_* table in score/es_score.h. */
int oe_engine_points(oe_engine_t e);

#endif /* OE_DETECT_ENGINES_H */
