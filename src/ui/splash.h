// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2024-2026 the orbic-eyespy authors
//
// splash.h — the boot screen image ("OEI1" blob, RGB565).
//
// The image is produced on the host by scripts/img2rgb565.py and staged next to
// the binary, so changing the boot screen is a file copy rather than a rebuild:
// the static ARM build carries no zlib and no libpng, and the 16 KB of pixels a
// 128x64 image needs are cheaper on the filesystem than in the text segment.
//
// Parsing is pure (no file I/O) so the host test suite can exercise every
// rejection path without a device or an image file.

#ifndef OE_SPLASH_H
#define OE_SPLASH_H

#include <stddef.h>
#include <stdint.h>

/* Largest image accepted. The panel is 128x64; this only has to be big enough
   to be generous and small enough that a corrupt header cannot ask for a
   gigabyte of pixels. */
#define OE_SPLASH_MAX_DIM 1024

typedef struct {
    int w;
    int h;
    uint16_t *px; /* w*h pixels, row-major, top-down; NULL when unloaded */
} oe_splash_t;

/* Parse an "OEI1" blob: magic, u16 width, u16 height, then w*h u16 LE pixels.
   Returns 1 on success (and fills *out), 0 on anything malformed — bad magic,
   zero or absurd dimensions, a short payload, or trailing bytes. `out` is
   zeroed on failure, so a caller's `if (s->px)` stays a valid check. */
int oe_splash_parse(const uint8_t *buf, size_t len, oe_splash_t *out);

void oe_splash_free(oe_splash_t *s);

/* Read and parse a splash file. Returns 1 on success. A missing file is not an
   error worth shouting about (most units will not have one): it returns 0 with
   no message, while a file that exists but does not parse is reported. */
int oe_splash_load(const char *path, oe_splash_t *out);

#endif /* OE_SPLASH_H */
