/* Synthetic PowerVR2 material tests. Dreamcast/Dev.Box System Architecture,
 * pp. 104, 203-204, 207-210 and 361.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_material.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

#define TEXTURE 8u
#define OFFSET 4u
#define USE_ALPHA (1u << 20)
#define IGNORE_TEX_ALPHA (1u << 19)

static void test_depth(void) {
    /* Columns are farther, equal and nearer in reciprocal depth. */
    static const int pass[8][3] = {
        {0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0},
        {0, 0, 1}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}
    };
    for (unsigned mode = 0; mode < 8; ++mode) {
        uint32_t isp = mode << 29;
        for (unsigned i = 0; i < 3; ++i) {
            double q = (i + 1) * 0.25;
            assert(kr_depth_test(isp, q, 0.5) == pass[mode][i]);
            /* Disabling writes and setting all unrelated fields preserves the test. */
            assert(kr_depth_test(isp | 0x1FFFFFFFu, q, 0.5) == pass[mode][i]);
        }
    }
}

static void test_cull(void) {
    /* A 2 by 2 right triangle has determinant +4 clockwise in Y-down space.
     * Small means strictly below the programmed threshold. */
    for (unsigned mode = 0; mode < 4; ++mode) {
        uint32_t isp = (mode << 27) | 0xE7FFFFFFu;
        assert(kr_culled(isp, 0.0, 0.0));
        assert(kr_culled(isp, -0.0, 0.0));
        assert(kr_culled(isp, NAN, 0.0));
        assert(kr_culled(isp, INFINITY, 0.0));
        assert(kr_culled(isp, -INFINITY, 0.0));
        assert(kr_culled(isp, 4.0, 4.0) == (mode == 3));
        assert(kr_culled(isp, -4.0, 4.0) == (mode == 2));
        assert(kr_culled(isp, 4.0, 4.25) == (mode != 0));
        assert(kr_culled(isp, -4.0, 4.25) == (mode != 0));
    }
}

static void test_shade(void) {
    const uint32_t base = 0x40204080u, texel = 0x80C08010u, offset = 0xFA0810C0u;
    static const uint32_t plain[] = {0x80C08010u, 0x80182008u, 0x40706048u, 0x20182008u};
    static const uint32_t added[] = {0x80C890D0u, 0x802030C8u, 0x407870FFu, 0x202030C8u};
    for (unsigned mode = 0; mode < 4; ++mode) {
        uint32_t tsp = USE_ALPHA | (mode << 6);
        assert(kr_shade(TEXTURE, tsp, base, offset, texel) == plain[mode]);
        assert(kr_shade(TEXTURE | OFFSET, tsp, base, offset, texel) == added[mode]);
        assert(kr_shade(OFFSET, tsp, base, offset, texel) == base);
        assert(kr_shade(0, mode << 6, base, offset, texel) == 0xFF204080u);
    }

    /* The two alpha controls affect different inputs before shading. */
    assert(kr_shade(TEXTURE, 0, base, 0, texel) == texel);
    assert(kr_shade(TEXTURE, 1u << 6, base, 0, texel) == 0x80182008u);
    assert(kr_shade(TEXTURE, 2u << 6, base, 0, texel) == 0xFF706048u);
    assert(kr_shade(TEXTURE, 3u << 6, base, 0, texel) == 0x80182008u);
    uint32_t flags = USE_ALPHA | IGNORE_TEX_ALPHA;
    assert(kr_shade(TEXTURE, flags, base, 0, texel) == 0xFFC08010u);
    assert(kr_shade(TEXTURE, flags | (1u << 6), base, 0, texel) == 0xFF182008u);
    assert(kr_shade(TEXTURE, flags | (2u << 6), base, 0, texel) == 0x40C08010u);
    assert(kr_shade(TEXTURE, flags | (3u << 6), base, 0, texel) == 0x40182008u);
    assert(kr_shade(TEXTURE, IGNORE_TEX_ALPHA | (3u << 6), base, 0, texel) == 0xFF182008u);
    assert(kr_shade(TEXTURE | OFFSET, USE_ALPHA, base, 0xFFFFFFFFu, texel) == 0x80FFFFFFu);
}

static void test_alpha_range(void) {
    /* Every product of two bytes in modulate-alpha mode. Compare against
     * floating-point weights independently of the integer normalization. */
    uint32_t tsp = USE_ALPHA | (3u << 6);
    for (uint32_t a = 0; a < 256; ++a) {
        for (uint32_t b = 0; b < 256; ++b) {
            double weight = b / 255.0;
            uint32_t expected = (uint32_t)(a * weight + 0.5);
            assert(kr_shade(TEXTURE, tsp, a * 0x01010101u, 0, b * 0x01010101u)
                   == expected * 0x01010101u);
            /* Decal alpha interpolates RGB while retaining the base alpha. */
            uint32_t base = 0x5A000000u | ((255u - a) << 16) | (a << 8);
            uint32_t texel = (b << 24) | (a << 16) | ((255u - a) << 8);
            uint32_t r = (uint32_t)(a * weight + (255u - a) * (1 - weight) + 0.5);
            assert(kr_shade(TEXTURE, USE_ALPHA | (2u << 6), base, 0, texel)
                   == (0x5A000000u | (r << 16) | ((255u - r) << 8)));
            /* Includes explicit zero and the register's reset value of 255. */
            assert(kr_punch((a << 24) | 0xFFFFFFu, 0xFFFFFF00u | b) == (a >= b));
        }
    }
}

static void test_blend(void) {
    const uint32_t colors[] = {0, 0xFFFFFFFFu, 0x40204080u, 0x80C08010u, 0x017FFE00u};
    const size_t n = sizeof colors / sizeof colors[0];
    /* Rounding the two contributions independently would give RGB 0x121212. */
    assert(kr_blend((4u << 29) | (5u << 26), 0x07010101u, 0x07131313u) == 0x07131313u);
    assert(kr_blend((1u << 29) | (1u << 26), 0xFD30FF00u, 0x40400200u) == 0xFF70FF00u);
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < n; ++j) {
            uint32_t src = colors[i], dst = colors[j];
            double sa = (src >> 24) / 255.0, da = (dst >> 24) / 255.0;
            for (unsigned mode = 0; mode < 64; ++mode) {
                /* Buffer selection and shading have already happened. */
                uint32_t actual = kr_blend((mode << 26) | 0x03FFFFFFu, src, dst);
                for (unsigned shift = 0; shift < 32; shift += 8) {
                    double s = ((src >> shift) & 255u) / 255.0;
                    double d = ((dst >> shift) & 255u) / 255.0;
                    const double sf[] = {0, 1, d, 1 - d, sa, 1 - sa, da, 1 - da};
                    const double df[] = {0, 1, s, 1 - s, sa, 1 - sa, da, 1 - da};
                    double x = s * sf[mode / 8] + d * df[mode % 8];
                    unsigned expected = x >= 1.0 ? 255u : (unsigned)(x * 255.0 + 0.5);
                    assert(((actual >> shift) & 255u) == expected);
                }
            }
        }
    }
}

int main(void) {
    test_depth();
    test_cull();
    test_shade();
    test_alpha_range();
    test_blend();
    puts("Material tests passed");
    return 0;
}
