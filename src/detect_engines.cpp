// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors

#include "detect_engines.h"

#include <cstring>

#include "detect/es_detect.h"
#include "score/es_score.h"

namespace {

// Single source of truth for the on-screen / on-wire label per engine. These
// spellings match eye-spy's serial output so `api/eyespy.py` replays our log
// without a translation table.
const char *label_of(oe_engine_t e) {
    switch (e) {
        case OE_ENG_FLOCK_FW_MAC: return "Flock-FW-MAC";
        case OE_ENG_FLOCK_OUI: return "Flock-cam-OUI";
        case OE_ENG_ALPR_OUI: return "ALPR-OUI";
        case OE_ENG_SOUNDTHINKING_OUI: return "ST-OUI";
        case OE_ENG_FLOCK_SSID: return "Flock-SSID";
        case OE_ENG_ALPR_SSID: return "ALPR-SSID";
        case OE_ENG_CAM_OUI: return "Cam-OUI";
        case OE_ENG_CAM_SSID: return "Cam-SSID";
        case OE_ENG_FLOCK_MFR_OUI: return "Flock-Mfr";
        case OE_ENG_ODID_WIFI: return "Drone-ODID";
        case OE_ENG_NONE:
        default: return "none";
    }
}

}  // namespace

const char *oe_engine_name(oe_engine_t e) { return label_of(e); }

int oe_engine_points(oe_engine_t e) {
    switch (e) {
        case OE_ENG_FLOCK_FW_MAC: return PTS_FW_DEFAULT_MAC;
        case OE_ENG_FLOCK_OUI: return PTS_FLOCK_OUI;
        case OE_ENG_ALPR_OUI: return PTS_ALPR_OUI;
        case OE_ENG_SOUNDTHINKING_OUI: return PTS_SOUNDTHINKING;
        case OE_ENG_FLOCK_SSID: return PTS_FLOCK_SSID;
        case OE_ENG_ALPR_SSID: return PTS_ALPR_SSID;
        case OE_ENG_CAM_OUI: return PTS_CAM_OUI;
        case OE_ENG_CAM_SSID: return PTS_CAM_SSID;
        case OE_ENG_FLOCK_MFR_OUI: return PTS_FLOCK_MFR_OUI;
        case OE_ENG_ODID_WIFI: return PTS_ODID_WIFI;
        case OE_ENG_NONE:
        default: return 0;
    }
}

bool oe_is_odid_nan(const uint8_t dest[6]) {
    if (!dest) return false;
    return memcmp(dest, ODID_WIFI_NAN_DEST, 6) == 0;
}

bool oe_classify_ap(const uint8_t bssid[6], const char *ssid, oe_detection_t *d) {
    if (!bssid || !d) return false;

    // Priority order. A full 6-byte firmware-default MAC outranks everything:
    // it cannot occur on a provisioned camera, so it is the one WiFi signal
    // allowed to reach SCORE_ALERT on its own. The rest are OUI/SSID tiers in
    // descending confidence, so a Flock OUI is reported as Flock rather than as
    // the generic camera OUI its vendor prefix also matches.
    oe_engine_t hit = OE_ENG_NONE;

    if (fwDefaultMacMatch(bssid)) {
        hit = OE_ENG_FLOCK_FW_MAC;
    } else if (ouiMatch(bssid, FLOCK_OUIS, NUM_FLOCK_OUIS)) {
        hit = OE_ENG_FLOCK_OUI;
    } else if (ouiMatch(bssid, ALPR_OUIS, NUM_ALPR_OUIS)) {
        hit = OE_ENG_ALPR_OUI;
    } else if (ouiMatch(bssid, SOUNDTHINKING_OUIS, NUM_SOUNDTHINKING_OUIS)) {
        hit = OE_ENG_SOUNDTHINKING_OUI;
    } else if (ssidHas(ssid, FLOCK_SSID_KW)) {
        hit = OE_ENG_FLOCK_SSID;
    } else if (ssidHas(ssid, ALPR_SSID_KW)) {
        hit = OE_ENG_ALPR_SSID;
    } else if (ouiMatch(bssid, CAM_OUIS, NUM_CAM_OUIS)) {
        hit = OE_ENG_CAM_OUI;
    } else if (ssidHas(ssid, CAM_SSID_KW)) {
        hit = OE_ENG_CAM_SSID;
    } else if (ouiMatch(bssid, FLOCK_MFR_OUIS, NUM_FLOCK_MFR_OUIS)) {
        hit = OE_ENG_FLOCK_MFR_OUI;
    }

    if (hit == OE_ENG_NONE) return false;

    d->engine = hit;
    d->name = label_of(hit);
    d->points = oe_engine_points(hit);
    return true;
}
