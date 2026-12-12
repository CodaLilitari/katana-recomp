/* Dreamcast/Dev.Box System Architecture, sections 3.7.9.1 and 3.7.9.2.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_material.h"

#include <math.h>

int kr_depth_test(uint32_t isp, double incoming, double stored) {
    /* Reciprocal depth increases toward the viewer. Bit 26 masks writes only. */
    switch (isp >> 29) {
    case 0: return 0;
    case 1: return incoming < stored;
    case 2: return incoming == stored;
    case 3: return incoming <= stored;
    case 4: return incoming > stored;
    case 5: return incoming != stored;
    case 6: return incoming >= stored;
    default: return 1;
    }
}

int kr_culled(uint32_t isp, double determinant, double threshold) {
    /* A zero-area triangle cannot be interpolated even with culling off. */
    if (!isfinite(determinant) || determinant == 0.0) return 1;
    unsigned mode = (isp >> 27) & 3u;
    return (mode && fabs(determinant) < threshold) ||
           (mode == 2 && determinant < 0.0) ||
           (mode == 3 && determinant > 0.0);
}

/* Preview rounding policy: sum the products before rounding to nearest.
 * The largest numerator is 2 * 255 * 255. */
static uint32_t normalize(uint32_t products) {
    return (products + 127u) / 255u;
}

static uint32_t saturate(uint32_t value) {
    return value > 255u ? 255u : value;
}

uint32_t kr_shade(uint32_t pcw, uint32_t tsp, uint32_t base, uint32_t offset, uint32_t texel) {
    if (!(tsp & (1u << 20))) base |= 0xFF000000u;  /* Use Alpha */
    if (!(pcw & 8u)) return base;
    if (!(pcw & 4u)) offset = 0;

    uint32_t ba = base >> 24;
    uint32_t ta = (tsp & (1u << 19)) ? 255u : texel >> 24;  /* Ignore Texture Alpha */
    unsigned mode = (tsp >> 6) & 3u;
    uint32_t alpha = mode == 3 ? normalize(ba * ta) : mode == 2 ? ba : ta;
    uint32_t result = alpha << 24;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        uint32_t b = (base >> shift) & 255u;
        uint32_t t = (texel >> shift) & 255u;
        uint32_t o = (offset >> shift) & 255u;
        uint32_t rgb;
        switch (mode) {
        case 0: rgb = t; break;                                /* Decal */
        case 2: rgb = normalize(t * ta + b * (255u - ta)); break; /* Decal alpha */
        default: rgb = normalize(b * t); break;                /* Both modulate modes */
        }
        result |= saturate(rgb + o) << shift;
    }
    return result;
}

/* "Other" is the opposite input's current channel, including alpha. */
static uint32_t factor(unsigned mode, uint32_t other, uint32_t sa, uint32_t da) {
    switch (mode) {
    case 0: return 0;
    case 1: return 255;
    case 2: return other;
    case 3: return 255u - other;
    case 4: return sa;
    case 5: return 255u - sa;
    case 6: return da;
    default: return 255u - da;
    }
}

uint32_t kr_blend(uint32_t tsp, uint32_t source, uint32_t destination) {
    unsigned src_mode = tsp >> 29, dst_mode = (tsp >> 26) & 7u;
    uint32_t sa = source >> 24, da = destination >> 24;
    uint32_t result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        uint32_t s = (source >> shift) & 255u;
        uint32_t d = (destination >> shift) & 255u;
        uint32_t sum = s * factor(src_mode, d, sa, da) + d * factor(dst_mode, s, sa, da);
        result |= saturate(normalize(sum)) << shift;
    }
    return result;
}

int kr_punch(uint32_t color, uint32_t alpha_ref) {
    /* PT_ALPHA_REF, System Architecture pp. 104 and 361. */
    return (color >> 24) >= (alpha_ref & 255u);
}
