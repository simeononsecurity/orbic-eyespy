// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors

#include "ui/splash.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr size_t kHeader = 8;  // magic + u16 width + u16 height
constexpr uint8_t kMagic[4] = {'O', 'E', 'I', '1'};

}  // namespace

int oe_splash_parse(const uint8_t *buf, size_t len, oe_splash_t *out) {
    if (!out) return 0;
    out->w = 0;
    out->h = 0;
    out->px = nullptr;
    if (!buf || len < kHeader) return 0;
    if (memcmp(buf, kMagic, sizeof(kMagic)) != 0) return 0;

    /* Explicit little-endian decode rather than a cast: the format is defined
       byte-wise, and this way the parser is correct on any host. */
    const unsigned w = static_cast<unsigned>(buf[4]) | (static_cast<unsigned>(buf[5]) << 8);
    const unsigned h = static_cast<unsigned>(buf[6]) | (static_cast<unsigned>(buf[7]) << 8);
    if (w == 0 || h == 0) return 0;
    if (w > OE_SPLASH_MAX_DIM || h > OE_SPLASH_MAX_DIM) return 0;

    const size_t want = kHeader + static_cast<size_t>(w) * h * 2u;
    /* Exact length: trailing bytes mean the file is not the image it claims to
       be, and a splash is the one thing on this device nobody re-checks. */
    if (len != want) return 0;

    uint16_t *px = static_cast<uint16_t *>(malloc(static_cast<size_t>(w) * h * sizeof(uint16_t)));
    if (!px) return 0;
    for (size_t i = 0; i < static_cast<size_t>(w) * h; i++) {
        const size_t o = kHeader + i * 2;
        px[i] = static_cast<uint16_t>(buf[o] | (static_cast<uint16_t>(buf[o + 1]) << 8));
    }

    out->w = static_cast<int>(w);
    out->h = static_cast<int>(h);
    out->px = px;
    return 1;
}

void oe_splash_free(oe_splash_t *s) {
    if (!s) return;
    free(s->px);
    s->px = nullptr;
    s->w = 0;
    s->h = 0;
}

int oe_splash_load(const char *path, oe_splash_t *out) {
    if (!out) return 0;
    out->w = 0;
    out->h = 0;
    out->px = nullptr;
    if (!path) return 0;

    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;  // absent is normal: no splash configured

    /* The formatter caps at 1024x1024, so 2 MB + header is the most this can be.
       Anything larger is not something this daemon wrote. */
    const size_t cap = kHeader + static_cast<size_t>(OE_SPLASH_MAX_DIM) * OE_SPLASH_MAX_DIM * 2u;
    uint8_t *buf = static_cast<uint8_t *>(malloc(cap));
    if (!buf) {
        fclose(fp);
        return 0;
    }
    const size_t got = fread(buf, 1, cap, fp);
    const bool too_big = !feof(fp);  // filled the buffer without reaching EOF
    fclose(fp);

    if (too_big) {
        fprintf(stderr, "[eyespy] splash: %s is larger than any valid image\n", path);
        free(buf);
        return 0;
    }

    const int ok = oe_splash_parse(buf, got, out);
    free(buf);
    if (!ok) {
        fprintf(stderr, "[eyespy] splash: %s is not a valid OEI1 image "
                        "(regenerate it with scripts/img2rgb565.py)\n", path);
    }
    return ok;
}
