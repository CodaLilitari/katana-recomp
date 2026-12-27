/* Recognise the visible part of a movie surface at draw time. No game addresses,
 * filenames, stream clock, or reads from decoder state. Also used by test_cinema.c.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_CINEMA_H
#define KR_CINEMA_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    float x, y, q, u, v;                /* texture coordinates here are in source pixels */
} kr_cinema_corner;

/* Two unwarped triangles, no repeats, all four corners, using the whole
 * stride and the top rows of a linear, clamped YUV texture. The library
 * insets one edge by a fraction of a pixel when doubling an axis. */
static unsigned kr_cinema_rows(uint32_t tsp, uint32_t tcw, unsigned stride, unsigned rows,
                               const kr_cinema_corner p[6]) {
    if (!p || (tcw & 0xfe000000u) != 0x1e000000u || (tsp & 0x1e000u) != 0x1a000u ||
        !stride || stride > 1024 || stride % 32 || !rows || rows > 1024) return 0;
    float x0 = p[0].x, y0 = p[0].y, x1 = x0, y1 = y0;
    float u0 = p[0].u, v0 = p[0].v, u1 = u0, v1 = v0;
    for (unsigned i = 0; i < 6; i++) {
        if (!isfinite(p[i].x) || !isfinite(p[i].y) || !isfinite(p[i].u) || !isfinite(p[i].v) ||
            !isfinite(p[i].q) || p[i].q <= 0 || p[i].q != p[0].q) return 0;
        if (p[i].x < x0) x0 = p[i].x;
        if (p[i].y < y0) y0 = p[i].y;
        if (p[i].x > x1) x1 = p[i].x;
        if (p[i].y > y1) y1 = p[i].y;
        if (p[i].u < u0) u0 = p[i].u;
        if (p[i].v < v0) v0 = p[i].v;
        if (p[i].u > u1) u1 = p[i].u;
        if (p[i].v > v1) v1 = p[i].v;
    }
    if (u0 < 0 || u0 > .5f || v0 < 0 || v0 > .5f || u1 <= stride - 1.0f || u1 > stride ||
        v1 < 15.25f || v1 > rows || x1 - x0 < u1 - u0 || y1 - y0 < v1 - v0) return 0;
    unsigned height = (unsigned)ceilf(v1);
    if (height % 16) return 0;
    unsigned masks[2] = {0};
    for (unsigned i = 0; i < 6; i++) {
        unsigned x = p[i].x == x1, y = p[i].y == y1;
        if ((!x && p[i].x != x0) || (!y && p[i].y != y0) ||
            p[i].u != (x ? u1 : u0) || p[i].v != (y ? v1 : v0)) return 0;
        unsigned bit = 1u << (x + 2*y);
        if (masks[i / 3] & bit) return 0;
        masks[i / 3] |= bit;
    }
    unsigned shared = masks[0] & masks[1];
    return shared == 6 || shared == 9 ? height : 0;  /* common diagonal */
}

/* Two 32-bit banks, each holding alternate U Y V Y groups. Only copy
 * active lines. The converter for a 4:2:0 movie repeats chroma on the next
 * row. Decline other layouts rather than interpreting e.g. live 4:2:2 as a film. */
static int kr_cinema_copy(uint8_t *dst, const uint8_t *vram, size_t size, uint32_t tcw,
                          unsigned w, unsigned h) {
    size_t start = (size_t)(tcw & 0x1fffffu) * 4u;
    if (!dst || !vram || !w || w % 4 || !h || h % 2 || w > 1024 || h > 1024 ||
        size < 0x800000u || start > 0x400000u - (size_t)w*h) return 0;
    const uint8_t *a = vram + start, *b = a + 0x400000u;
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x += 4) {
            memcpy(dst + x*2, a + x, 4);
            memcpy(dst + x*2 + 4, b + x, 4);
        }
        if (y & 1) {
            const uint8_t *above = dst - w * 2;
            for (unsigned i = 0; i < w * 2; i += 2)
                if (dst[i] != above[i]) return 0;
        }
        a += w;
        b += w;
        dst += w * 2;
    }
    return 1;
}

#endif
