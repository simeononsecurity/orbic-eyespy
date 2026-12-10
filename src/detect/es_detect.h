// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// es_detect.h — Eye Spy detection pattern tables + pure matching helpers
//
// WHY THIS FILE EXISTS (de-monolithic refactor, mirrors flock-you-esp32's
// fy_detect.h): all of the OUI/SSID/BLE-name/UUID pattern data, plus the
// pure string/byte matching functions that consume it, are hardware- and
// state-independent — they take plain buffers/strings in and return a
// bool/match result out, with no Arduino/ESP-IDF calls, no globals, and no
// side effects. Isolating them here means:
//   1. Adding/editing a pattern (e.g. a new Flock OUI) cannot accidentally
//      break scoring or phase-state logic, and vice versa.
//   2. These functions are trivially unit-testable on a host machine (no
//      ESP32 hardware required) if/when a native test target is added —
//      the same role flock-you-esp32's fy_detect.h plays for its
//      test/test_ble_matching and test/test_uuid_matching suites.
//
// Public interface expected by main.cpp:
//   Pattern tables: CAM_OUIS/NUM_CAM_OUIS, FLOCK_OUIS/NUM_FLOCK_OUIS,
//     FLOCK_MFR_OUIS/NUM_FLOCK_MFR_OUIS,
//     FLOCK_FW_DEFAULT_MACS/NUM_FLOCK_FW_DEFAULT_MACS,
//     SOUNDTHINKING_OUIS/NUM_SOUNDTHINKING_OUIS, ALPR_OUIS/NUM_ALPR_OUIS,
//     FLOCK_SSID_KW, ALPR_SSID_KW, CAM_SSID_KW, FLOCK_BLE_NAMES,
//     RAVEN_UUIDS, RAVEN_SVC_MIN/RAVEN_SVC_MAX, FLOCK_GATT_UUIDS,
//     SKIMMER_NAMES
//   Matching helpers: ouiMatch(), ssidHas(), strContainsCI(), ciEquals(),
//     fwDefaultMacMatch(), bleNameShapeMatch(), ravenServiceInRange(),
//     ravenService16FromUuidString(), ravenUuidInRange()

#pragma once

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cctype>

#include "generated/es_signatures_generated.h"

// ── Pure matching helpers ─────────────────────────────────────────────────

// Case-insensitive substring search. `hay` is copied into a 64-byte scratch
// buffer (truncated if longer) — fine for BLE device names, which are short.
static inline bool strContainsCI(const char* hay, const char* needle) {
    if (!hay || !needle) return false;
    char low[64]; size_t i=0;
    while (i<63 && hay[i]) { low[i]=(char)tolower((unsigned char)hay[i]); i++; }
    low[i]='\0';
    return strstr(low, needle) != nullptr;
}

// Returns true if `bssid`'s first 3 bytes match any OUI in `tbl` (cnt entries).
static inline bool ouiMatch(const uint8_t* bssid, const uint8_t tbl[][3], size_t cnt) {
    for (size_t i = 0; i < cnt; i++)
        if (bssid[0]==tbl[i][0] && bssid[1]==tbl[i][1] && bssid[2]==tbl[i][2])
            return true;
    return false;
}

// Returns true if `ssid` contains (case-insensitively) any keyword in the
// nullptr-terminated `kws` array. SSID truncated to 32 chars per 802.11 spec.
static inline bool ssidHas(const char* ssid, const char** kws) {
    if (!ssid || !ssid[0]) return false;
    char low[33]; size_t i=0;
    while (i<32 && ssid[i]) { low[i]=(char)tolower((unsigned char)ssid[i]); i++; }
    low[i]='\0';
    for (const char** kw=kws; *kw; kw++)
        if (strstr(low,*kw)) return true;
    return false;
}

// ── Firmware-derived matching helpers (Flock camera firmware dump, 2026-09-16) ─

// Exact match on a full 6-byte firmware-default radio MAC (see
// FLOCK_FW_DEFAULT_MACS). Applied to a scanned BSSID.
static inline bool fwDefaultMacMatch(const uint8_t* mac6) {
    if (!mac6) return false;
    for (size_t i = 0; i < NUM_FLOCK_FW_DEFAULT_MACS; i++) {
        if (memcmp(mac6, FLOCK_FW_DEFAULT_MACS[i], 6) == 0) return true;
    }
    return false;
}

// Case-insensitive string equality, hand-rolled rather than using strcasecmp:
// strcasecmp is POSIX, not ISO C, so pulling it in would make this header
// (which must compile identically for the ESP32 target and the host test
// build) depend on _GNU_SOURCE.
static inline bool ciEquals(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

// Case-insensitive prefix match for generated string constants such as BLE
// address and device-name prefixes.
static inline bool ciStartsWith(const char* value, const char* prefix) {
    if (!value || !prefix) return false;
    while (*prefix) {
        if (!*value ||
            tolower((unsigned char)*value) != tolower((unsigned char)*prefix)) {
            return false;
        }
        value++;
        prefix++;
    }
    return true;
}

static inline bool uint8Match(uint8_t value, const uint8_t* table, size_t count) {
    if (!table) return false;
    for (size_t i = 0; i < count; i++) {
        if (table[i] == value) return true;
    }
    return false;
}

static inline bool uint16Match(uint16_t value, const uint16_t* table, size_t count) {
    if (!table) return false;
    for (size_t i = 0; i < count; i++) {
        if (table[i] == value) return true;
    }
    return false;
}

static inline bool flockBleMfrIdMatch(uint16_t companyId) {
    return uint16Match(companyId, FLOCK_BLE_MFR_IDS, NUM_FLOCK_BLE_MFR_IDS);
}

static inline bool bleNameShapeMatch(const char* name);
static inline bool ravenUuidInRange(const char* uuid);

static inline bool bleFlockNameMatch(const char* name) {
    if (!name || !name[0]) return false;
    for (const char** keyword = FLOCK_BLE_NAMES; *keyword; keyword++) {
        if (strContainsCI(name, *keyword)) return true;
    }
    return bleNameShapeMatch(name);
}

static inline bool bleSkimmerNameMatch(const char* name) {
    if (!name || !name[0]) return false;
    for (const char** candidate = SKIMMER_NAMES; *candidate; candidate++) {
        if (strcmp(name, *candidate) == 0) return true;
    }
    return false;
}

static inline bool bleManufacturerCompanyId(
    const uint8_t* data,
    size_t length,
    uint16_t* companyId
) {
    if (!data || length < 2 || !companyId) return false;
    *companyId = (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
    return true;
}

static inline bool bleAppleTrackerManufacturerMatch(
    const uint8_t* data,
    size_t length
) {
    uint16_t companyId = 0;
    return bleManufacturerCompanyId(data, length, &companyId) &&
        companyId == APPLE_COMPANY_ID && length >= 3 &&
        uint8Match(data[2], APPLE_TRACKER_SUBTYPES,
                   NUM_APPLE_TRACKER_SUBTYPES);
}

static inline bool bleIBeaconManufacturerMatch(
    const uint8_t* data,
    size_t length
) {
    uint16_t companyId = 0;
    return bleManufacturerCompanyId(data, length, &companyId) &&
        companyId == APPLE_COMPANY_ID && length >= 4 &&
        data[2] == IBEACON_MFR_HEADER[0] &&
        data[3] == IBEACON_MFR_HEADER[1];
}

static inline bool bleAirTagRawPayloadMatch(
    const uint8_t* payload,
    size_t length
) {
    if (!payload || length < 4) return false;
    const uint8_t appleLo = (uint8_t)(APPLE_COMPANY_ID & 0xff);
    const uint8_t appleHi = (uint8_t)(APPLE_COMPANY_ID >> 8);
    size_t offset = 0;
    while (offset < length) {
        const uint8_t elementLength = payload[offset];
        if (!elementLength) break;
        const size_t elementEnd = offset + (size_t)elementLength + 1;
        if (elementEnd > length) return false;
        if (elementLength >= 3 && payload[offset + 1] == 0xFF &&
            payload[offset + 2] == appleLo &&
            payload[offset + 3] == appleHi) {
            if (elementLength == 0x1E) return true;
            if (elementLength >= 4 &&
                uint8Match(payload[offset + 4], APPLE_TRACKER_SUBTYPES,
                           NUM_APPLE_TRACKER_SUBTYPES)) return true;
        }
        offset = elementEnd;
    }
    return false;
}

static inline bool bleOdidRawPayloadMatch(
    const uint8_t* payload,
    size_t length
) {
    size_t i = 0;
    while (payload && i + 1 < length) {
        const uint8_t elementLength = payload[i];
        if (!elementLength) break;
        if (i + elementLength < length && elementLength >= 4 &&
            payload[i + 1] == 0x16 && payload[i + 2] == 0xFA &&
            payload[i + 3] == 0xFF &&
            (elementLength < 5 || payload[i + 4] == 0x0D)) return true;
        i += (size_t)(elementLength + 1);
    }
    return false;
}

static inline bool bleUuidTableMatch(const char* uuid, const char** table) {
    if (!uuid || !table) return false;
    for (const char** candidate = table; *candidate; candidate++) {
        if (ciEquals(uuid, *candidate)) return true;
    }
    return false;
}

static inline bool bleRavenUuidMatch(const char* uuid) {
    return bleUuidTableMatch(uuid, RAVEN_UUIDS) || ravenUuidInRange(uuid);
}

static inline bool bleFlockGattUuidMatch(const char* uuid) {
    return bleUuidTableMatch(uuid, FLOCK_GATT_UUIDS);
}

static inline bool service16IsStandardSvc(uint16_t svc16) {
    return uint16Match(svc16, SERVICE16_STANDARD, NUM_SERVICE16_STANDARD);
}

// BLE device-name *shape* match — the firmware-derived naming forms a substring
// keyword list cannot express, because a bare serial number contains no
// distinguishing text to search for:
//   "Penguin-NNNNNNNNNN" — exactly 10 digits after the dash
//   "NNNNNNNNNN"         — a bare 10-digit serial, nothing else
//   "FS Ext Battery"     — exact (case-insensitive)
//   "DfuTarg"            — exact; Nordic legacy DFU target, advertised by the
//                          Penguin pack while it is being firmware-updated
static inline bool bleNameShapeMatch(const char* name) {
    if (!name || !name[0]) return false;
    for (const char** exact = FLOCK_BLE_NAME_SHAPE_EXACT; *exact; exact++) {
        if (ciEquals(name, *exact)) return true;
    }

    // "penguin-" prefix (any case) + exactly 10 digits + end of string.
    static const char* kPrefix = FLOCK_BLE_NAME_SHAPE_PREFIX;
    if (ciStartsWith(name, kPrefix)) {
        const char* p = name + strlen(kPrefix);
        int d = 0;
        while (p[d] >= '0' && p[d] <= '9') d++;
        if (d == FLOCK_BLE_NAME_SHAPE_DIGITS &&
            p[FLOCK_BLE_NAME_SHAPE_DIGITS] == '\0') return true;
    }

    // Bare 10-digit serial.
    if (FLOCK_BLE_NAME_SHAPE_ALLOW_BARE_DIGITS) {
        int d = 0;
        while (name[d] >= '0' && name[d] <= '9') d++;
        if (d == FLOCK_BLE_NAME_SHAPE_DIGITS &&
            name[FLOCK_BLE_NAME_SHAPE_DIGITS] == '\0') return true;
    }
    return false;
}

// True when a 16-bit service UUID falls in the Raven camera range.
//
// A standard Bluetooth SIG service is explicitly rejected even though none of
// the 0x3100-0x3500 range is a SIG assignment today: this is the invariant that
// keeps "a standard service is never Raven evidence" true if the range is ever
// widened or a standard UUID is added to the table. See SERVICE16_STANDARD.
static inline bool ravenServiceInRange(uint16_t svc16) {
    if (service16IsStandardSvc(svc16)) return false;
    return svc16 >= RAVEN_SVC_MIN && svc16 <= RAVEN_SVC_MAX;
}

// Extracts the 16-bit service value from either UUID string shape NimBLE hands
// us: the canonical "00003101-0000-1000-8000-00805f9b34fb" expansion, or a
// short "0x3101" / "3101". Returns -1 when the string is neither (e.g. a real
// 128-bit vendor UUID). Hand-rolled hex parsing keeps this header free of
// <cstdlib>/strtol.
static inline int ravenService16FromUuidString(const char* uuid) {
    if (!uuid) return -1;
    while (*uuid == ' ') uuid++;
    if (uuid[0] == '0' && (uuid[1] == 'x' || uuid[1] == 'X')) uuid += 2;

    static const char* kBase = "-0000-1000-8000-00805f9b34fb";
    const size_t n = strlen(uuid);

    if (n != 4 && !(n == 8 + strlen(kBase) && ciEquals(uuid + 8, kBase)))
        return -1;

    // 16-bit value = LOW half of the 8-hex-digit group ("00003101" → 0x3101).
    const int digits = (n == 4) ? 4 : 8;
    int v = 0;
    for (int i = 0; i < digits; i++) {
        char c = uuid[i];
        int h = (c >= '0' && c <= '9') ? c - '0'
              : (c >= 'a' && c <= 'f') ? c - 'a' + 10
              : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (h < 0) return -1;
        v = (v << 4) | h;
    }
    return v & 0xFFFF;
}

// Convenience wrapper: does this UUID string denote an in-range Raven service?
static inline bool ravenUuidInRange(const char* uuid) {
    const int svc = ravenService16FromUuidString(uuid);
    return svc >= 0 && ravenServiceInRange((uint16_t)svc);
}
