// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors

#include "radio/wifi_scan.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "aa:bb:cc:dd:ee:ff" -> 6 bytes. Returns true on a complete parse.
bool parse_mac(const char *s, uint8_t m[6]) {
    for (int i = 0; i < 6; i++) {
        const int hi = hexval(s[0]);
        const int lo = hexval(s[1]);
        if (hi < 0 || lo < 0) return false;
        m[i] = static_cast<uint8_t>((hi << 4) | lo);
        s += 2;
        if (i < 5) {
            if (*s != ':' && *s != '-') return false;
            s++;
        }
    }
    return true;
}

// iw escapes non-printable SSID bytes as \xNN. Decode in place into dst.
void decode_ssid(const char *src, char *dst, size_t dst_len) {
    size_t o = 0;
    for (const char *p = src; *p && o + 1 < dst_len;) {
        if (p[0] == '\\' && p[1] == 'x' && isxdigit(static_cast<unsigned char>(p[2])) &&
            isxdigit(static_cast<unsigned char>(p[3]))) {
            const int b = (hexval(p[2]) << 4) | hexval(p[3]);
            dst[o++] = static_cast<char>(b);
            p += 4;
        } else {
            dst[o++] = *p++;
        }
    }
    dst[o] = '\0';
    // Trim trailing spaces iw leaves behind, then treat an all-NUL SSID as empty.
    while (o > 0 && dst[o - 1] == ' ') dst[--o] = '\0';
    bool any = false;
    for (size_t i = 0; i < o; i++) {
        if (dst[i] != '\0') { any = true; break; }
    }
    if (!any) dst[0] = '\0';
}

}  // namespace

int oe_wifi_parse(const char *dump, oe_ap_t *out, int max) {
    if (!dump || !out || max <= 0) return -1;

    int count = 0;
    int current = -1;  // index into out[] of the AP currently being filled
    bool saw_any = false;

    const char *line = dump;
    while (*line) {
        const char *eol = strchr(line, '\n');
        const size_t len = eol ? static_cast<size_t>(eol - line) : strlen(line);

        // Work on a NUL-terminated copy of the line. Parsing the raw slice would
        // let an SSID value run past the newline and swallow the rest of the
        // dump — which is exactly the bug this buffer prevents.
        char lw[256];
        const size_t cp = len < sizeof(lw) - 1 ? len : sizeof(lw) - 1;
        memcpy(lw, line, cp);
        lw[cp] = '\0';

        // "BSS aa:bb:cc:dd:ee:ff(on wlan1)" starts a new record.
        if (strncmp(lw, "BSS ", 4) == 0) {
            saw_any = true;
            if (count < max) {
                oe_ap_t *ap = &out[count];
                memset(ap, 0, sizeof(*ap));
                if (parse_mac(lw + 4, ap->bssid)) {
                    current = count++;
                } else {
                    current = -1;
                }
            } else {
                current = -1;  // list full; keep scanning for the "any" signal
            }
        } else if (current >= 0) {
            const char *p = lw;
            while (*p == '\t' || *p == ' ') p++;
            if (strncmp(p, "signal:", 7) == 0) {
                out[current].rssi = static_cast<int>(strtol(p + 7, nullptr, 10));
            } else if (strncmp(p, "SSID:", 5) == 0) {
                const char *v = p + 5;
                while (*v == ' ') v++;
                decode_ssid(v, out[current].ssid, sizeof(out[current].ssid));
            }
        }

        if (!eol) break;
        line = eol + 1;
    }

    if (!saw_any) return -1;
    return count;
}

int oe_wifi_scan(oe_ap_t *out, int max) {
    if (!out || max <= 0) return -1;

    // wlan1 may start administratively down; `iw scan` fails with ENETDOWN.
    char up[128];
    snprintf(up, sizeof(up), "ifconfig %s up 2>/dev/null || ip link set %s up 2>/dev/null",
             OE_WIFI_IFACE, OE_WIFI_IFACE);
    if (system(up) != 0) {
        /* not fatal: the interface is usually already up */
    }

    char cmd[128];
    snprintf(cmd, sizeof(cmd), "iw dev %s scan 2>/dev/null", OE_WIFI_IFACE);
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;

    // 256 KB ceiling: a dense urban scan is ~40-80 KB of text.
    const size_t cap = 256 * 1024;
    char *dump = static_cast<char *>(malloc(cap));
    if (!dump) {
        pclose(fp);
        return -1;
    }
    size_t got = fread(dump, 1, cap - 1, fp);
    dump[got] = '\0';
    const int rc = pclose(fp);

    int n = -1;
    if (rc == 0 && got > 0) n = oe_wifi_parse(dump, out, max);
    free(dump);
    return n;
}
