/* Synthetic texture reads. Known offsets from Dreamcast System Architecture,
 * pp. 142-150, 211-213 and 360-361, expressed in the CPU's 32-bit VRAM aperture.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr/kr_texture.h"

#include <assert.h>
#include <stdio.h>

const kr_fn_entry kr_fn_table[] = {{0, 0}}, kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 0, kr_continuation_count = 0;

#define BANK    0x400000u
#define MIP     (1u << 31)
#define VQ      (1u << 30)
#define FMT(n)  ((uint32_t)(n) << 27)
#define LINEAR  (1u << 26)
#define STRIDE  (1u << 25)

static uint8_t vram[2 * BANK];
static uint32_t palette[1024];

static void put16(size_t addr, uint16_t value) {
    vram[addr] = (uint8_t)value;
    vram[addr + 1] = (uint8_t)(value >> 8);
}

static void sample(const kr_texture_source *s, uint32_t tsp, uint32_t tcw,
                   unsigned u, unsigned v, uint32_t expected) {
    uint32_t argb = ~expected;
    assert(kr_texture_argb(s, tsp, tcw, u, v, &argb) == 1);
    assert(argb == expected);
}

static void reject(const kr_texture_source *s, uint32_t tsp, uint32_t tcw, unsigned u, unsigned v) {
    uint32_t argb = 0x12345678u;
    assert(kr_texture_argb(s, tsp, tcw, u, v, &argb) == 0);
    assert(argb == 0x12345678u);
}

static void test_rgb(kr_texture_source s) {
    /* First 2x2 block in V-first order. Texture byte 4 is in bank 1. */
    put16(0, 0xC5BE);
    put16(2, 0x8C7A);
    put16(BANK, 0x1AB3);
    put16(BANK + 2, 0x001F);
    sample(&s, 0, FMT(0), 0, 0, 0xFF8C6BF7u);
    sample(&s, 0, FMT(1), 0, 1, 0xFF8C8ED6u);
    sample(&s, 0, FMT(2), 1, 0, 0x11AABB33u);
    sample(&s, 0, FMT(7), 1, 1, 0x000000FFu); /* reserved acts as 1555 */

    /* The same four words are a row in linear order. Only one-bit alpha repeats. */
    sample(&s, 0, LINEAR, 0, 0, 0xFF8868F0u);
    sample(&s, 0, LINEAR | FMT(1), 1, 0, 0xFF888CD0u);
    sample(&s, 0, LINEAR | FMT(2), 2, 0, 0x10A0B030u);

    /* The extra U or V bits go above the interleaved 8x8 block. */
    put16(BANK + 0x46, 0xFC00); /* 16x8, texel 71 */
    put16(BANK + 0x8A, 0x83E0); /* 8x32, texel 139 */
    sample(&s, 8, STRIDE, 9, 3, 0xFFFF0000u); /* stride ignored for twiddled */
    sample(&s, 2, 0, 3, 17, 0xFF00FF00u);

    /* 16x8 becomes 16x16. Base word 3, mip offset 0xB0, texel 66. */
    put16(BANK + 0xA4, 0xFFFF);
    sample(&s, 8, MIP | 3u, 1, 8, 0xFFFFFFFFu);
    reject(&s, 8, MIP | 3u, 1, 16);
    reject(&s, 1, MIP, 1, 8); /* 8x16 becomes 8x8 */
}

static void test_linear(kr_texture_source s) {
    /* 16x8, texel 19. Scan order disables mipmapping. */
    put16(BANK + 0x12, 0xFFFF);
    sample(&s, 8, MIP | LINEAR | FMT(1), 3, 1, 0xFFF8FCF8u);
    reject(&s, 8, MIP | LINEAR, 3, 8);

    /* Manual p. 211: 320-wide rows within a 512x256 coordinate space. */
    s.text_control = 0x0A;
    put16(BANK + 0x27E, 0xABCD); /* texel 639 */
    sample(&s, 0x35, LINEAR | STRIDE | FMT(2), 319, 1, 0xA0B0C0D0u);
    reject(&s, 0x35, LINEAR | STRIDE, 320, 1);
    s.text_control = 16;
    reject(&s, 0x35, LINEAR | STRIDE, 0, 0); /* 512 is not below 512 */
    s.text_control = 31;
    sample(&s, 0x3F, LINEAR | STRIDE, 991, 0, 0x00000000u);
    reject(&s, 0x3F, LINEAR | STRIDE, 992, 0);
    s.text_control = 0;
    reject(&s, 0x35, LINEAR | STRIDE, 0, 0);
}

static void test_vq(kr_texture_source s) {
    /* Block (1,2) uses index byte 6 after the 2 KiB codebook. */
    vram[BANK + 0x402] = 0x82;
    put16(0x208, 0xF800);
    put16(0x20A, 0x07E0);
    put16(BANK + 0x208, 0x001F);
    put16(BANK + 0x20A, 0xFFFF);
    sample(&s, 9, VQ | FMT(1), 2, 4, 0xFFFF0000u);
    sample(&s, 9, VQ | FMT(1), 2, 5, 0xFF00FF00u);
    sample(&s, 9, VQ | FMT(1), 3, 4, 0xFF0000FFu);
    sample(&s, 9, VQ | FMT(1), 3, 5, 0xFFFFFFFFu);

    /* 16x16 mip index starts at 0x800 + 0x16, same block as above. */
    vram[BANK + 0x40C] = 1;
    put16(BANK + 4, 0xE361);
    sample(&s, 8, MIP | VQ | FMT(2), 3, 4, 0xEE336611u);

    s.vram_size = BANK + 0x402;
    reject(&s, 9, VQ, 2, 4);      /* missing index byte */
    vram[0x400] = 0x82;
    s.vram_size = 0x401;
    sample(&s, 9, VQ | FMT(1), 0, 0, 0xFFFF0000u);
    reject(&s, 9, VQ, 1, 0);      /* valid index, missing bank 1 codeword */
}

static void test_palette(kr_texture_source s) {
    const uint32_t pal4 = FMT(5) | (0x35u << 21);
    const uint32_t pal8 = FMT(6) | (0x2Fu << 21);
    s.palette_entries = 1024;
    reject(&s, 0, pal4, 3, 2);
    s.palette = palette;

    /* Selector bits 26:25 are palette bits even when both are set. */
    vram[BANK + 3] = 0x5A;
    palette[0x35A] = 0x1234FC00u;
    palette[0x355] = 0x0000001Fu;
    sample(&s, 0, pal4, 3, 2, 0xFFFF0000u);
    sample(&s, 0, pal4, 3, 3, 0x000000FFu);
    vram[BANK + 2] = 0x65;
    palette[0x265] = 0xABCD07E0u;
    s.pal_ram_ctrl = 1;
    sample(&s, 0, pal8, 1, 2, 0xFF00FF00u); /* only selector bits 26:25 */

    /* 8x8 starts at offset 0x18 in nibbles for PAL4 and bytes for PAL8. */
    vram[BANK + 4] = 0xC1;
    palette[0x35C] = 0xABCDu;
    s.pal_ram_ctrl = 2;
    sample(&s, 0, MIP | pal4, 0, 1, 0xAABBCCDDu);
    vram[0x0C] = 0xFF;
    palette[0x3FF] = 0x17234567u;
    s.pal_ram_ctrl = 3;
    sample(&s, 0, MIP | FMT(6) | (3u << 25), 0, 0, 0x17234567u);
    reject(&s, 0, pal4 | VQ, 3, 2);
    reject(&s, 0, pal8 | VQ, 1, 2);
    s.palette_entries = 0x35A;
    reject(&s, 0, pal4, 3, 2);
}

static void test_yuv(kr_texture_source s) {
    /* First two horizontal pixels of an 8x8 linear texture. */
    put16(0, 0x0080);
    put16(2, 0xFF80);
    sample(&s, 0, FMT(3) | LINEAR, 0, 0, 0xFF000000u);
    sample(&s, 0, FMT(3) | LINEAR, 1, 0, 0xFFFFFFFFu);
    /* In twiddled storage the horizontal neighbor is in the other bank.
     * U = 160, V = 96, Y = 100 or 120. Offsets are -44, +11 and +55. */
    put16(0, 0x64A0);
    put16(BANK, 0x7860);
    sample(&s, 0, FMT(3), 0, 0, 0xFF386F9Bu);
    sample(&s, 0, FMT(3), 1, 0, 0xFF4C83AFu);
    /* Next row. Clamp and truncate after conversion. */
    put16(2, 0xF0FF);
    put16(BANK + 2, 0x0A00);
    sample(&s, 0, FMT(3), 0, 1, 0xFF40FFFFu);
    sample(&s, 0, FMT(3), 1, 1, 0xFF0036E4u);
    s.vram_size = BANK + 1;
    reject(&s, 0, FMT(3), 0, 0);
}

static void test_bounds(kr_texture_source s) {
    reject(NULL, 0, 0, 0, 0);
    s.text_control = 0x10A;
    reject(&s, 0x35, LINEAR | STRIDE, 0, 0);
    s.text_control = 1u << 12;
    reject(&s, 0, 0, 0, 0);
    s.text_control = 1u << 16;
    reject(&s, 0, VQ, 0, 0);
    s.text_control = 1u << 17;
    reject(&s, 0, VQ, 0, 0);
    s.text_control = 0;
    assert(!kr_texture_argb(&s, 0, 0, 0, 0, NULL));
    reject(&s, 0, FMT(3) | VQ, 0, 0);
    reject(&s, 0, 0x100000u, 0, 0);
    reject(&s, 0, 0xFFFFFu, 2, 0);
    reject(&s, 0, FMT(4), 0, 0);
    reject(&s, 0, LINEAR | VQ, 0, 0);
    reject(&s, 8, VQ, 0, 0);
    reject(&s, 0, 0, 8, 0);
    reject(&s, 0, 0, 0, 8);
    reject(&s, 0, LINEAR, UINT32_MAX, 0);

    put16(0x7FFFFE, 0xF00D);
    sample(&s, 0, FMT(2) | 0xFFFFFu, 1, 1, 0xFF0000DDu);
    --s.vram_size;
    reject(&s, 0, FMT(2) | 0xFFFFFu, 1, 1);

    put16(0, 0xC5BE);
    s.vram_size = 2;
    sample(&s, 0, 0, 0, 0, 0xFF8C6BF7u);
    reject(&s, 0, 0, 0, 1);
    s.vram = NULL;
    reject(&s, 0, 0, 0, 0);
}

/* Independently walk a rectangle in storage order. Bisect the longer
 * side first, breaking ties on U. This encodes from the most significant
 * bit down, while the reader interleaves from the least significant end. */
static unsigned paint(unsigned u, unsigned v, unsigned w, unsigned h, unsigned pos) {
    if (w == 1 && h == 1) {
        unsigned addr = (pos / 8) * 4 + ((pos / 4) % 2) * BANK + pos % 4;
        vram[addr] = (uint8_t)(u * 19 + v * 37 + (u >> 8) + 7 * (v >> 8));
        return pos + 1;
    }
    if (w >= h) {
        pos = paint(u, v, w / 2, h, pos);
        return paint(u + w / 2, v, w / 2, h, pos);
    }
    pos = paint(u, v, w, h / 2, pos);
    return paint(u, v + h / 2, w, h / 2, pos);
}

static void test_grid(kr_texture_source s) {
    /* Byte offsets from the 8-bit palette column on p. 148. */
    static const unsigned starts[] = {0x18, 0x58, 0x158, 0x558, 0x1558, 0x5558, 0x15558, 0x55558};
    s.palette = palette;
    s.palette_entries = 256;
    s.pal_ram_ctrl = 3;
    for (unsigned i = 0; i < 256; ++i) palette[i] = 0xFF000000u | (i * 0x010101u);
    for (unsigned a = 0; a < 8; ++a) {
        for (unsigned b = 0; b < 8; ++b) {
            unsigned w = 8u << a, h = 8u << b;
            unsigned pos = w == h ? starts[a] : 0;
            unsigned tcw = FMT(6) | (w == h ? MIP : 0);
            unsigned end = paint(0, 0, w, h, pos);
            assert(end == pos + w * h);
            for (unsigned v = 0; v < h; ++v)
                for (unsigned u = 0; u < w; ++u) {
                    unsigned code = (u * 19 + v * 37 + (u >> 8) + 7 * (v >> 8)) & 255u;
                    sample(&s, (a << 3) | b, tcw, u, v, palette[code]);
                }
        }
    }
}

int main(void) {
    kr_texture_source s = {.vram = vram, .vram_size = sizeof vram};
    test_rgb(s);
    test_linear(s);
    test_vq(s);
    test_palette(s);
    test_yuv(s);
    test_bounds(s);
    test_grid(s);
    puts("Texture point tests passed");
    return 0;
}
