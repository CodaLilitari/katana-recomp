/* Exercise UV addressing, filtering and fog without disc or SDK data.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr_sample.h"

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdio.h>

const kr_fn_entry kr_fn_table[] = {{0, 0}}, kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 0, kr_continuation_count = 0;

/* The first four palette indices occupy a single 32-bit word. */
static uint8_t bytes[8u << 20];
static uint32_t palette[256];

#define LINEAR (1u << 26)
#define STRIDE (1u << 25)
#define INDEXED (6u << 27)
#define RGB (1u << 27)
#define BILINEAR (1u << 13)
#define CU (1u << 16)
#define CV (1u << 15)
#define FU (1u << 18)
#define FV (1u << 17)

static void expect(kr_sampler *s, uint32_t tsp, uint32_t tcw, double u, double v, uint32_t want) {
    uint32_t got = ~want;
    assert(kr_sample(s, tsp, tcw, u, v, &got));
    assert(got == want);
}

static void address(kr_sampler *s) {
    /* RGB565 grid. U sets blue, V sets red in separate steps of eight.
     * In the linear layout, each row is four words split between banks. */
    for (unsigned v = 0; v < 8; ++v) {
        for (unsigned u = 0; u < 8; ++u) {
            unsigned pos = v * 8 + u / 4 * 4 + (u & 1u) * 2 + ((u & 2u) ? 0x400000u : 0);
            bytes[pos] = (uint8_t)u;
            bytes[pos + 1] = (uint8_t)(v << 3);
        }
    }
    uint32_t rgb = RGB | LINEAR;
    expect(s, 0, rgb, 0.125, 0.5, 0xFF200008u);
    expect(s, 0, rgb, 1.125, -0.125, 0xFF380008u);
    expect(s, FU, rgb, 1.125, -0.125, 0xFF380030u);
    expect(s, FV, rgb, 1.125, -0.125, 0xFF000008u);
    expect(s, CU | CV, rgb, 1.125, -0.125, 0xFF000038u);
    expect(s, FU | CU | FV, rgb, -0.25, -0.25, 0xFF080000u);
    expect(s, FU | FV, rgb, -1.125, 2.125, 0xFF080038u);
    expect(s, 0, rgb, DBL_MAX, -DBL_MAX, 0xFF000000u);
    expect(s, 0, rgb, -0x1p-58, 0, 0xFF000038u);
    expect(s, CU | CV, rgb, DBL_MAX, -DBL_MAX, 0xFF000038u);
    expect(s, BILINEAR, rgb, 0.0, 0.0, 0xFF1C001Cu);
    expect(s, BILINEAR | CU | FV, rgb, 0.0, 0.0, 0xFF000000u);
    expect(s, BILINEAR, rgb, 1.0 / 8, 2.0 / 8, 0xFF0C0004u);
    expect(s, BILINEAR | FU, rgb, 1.0, 0.5, 0xFF1C0038u);
    s->half_offset = 0;
    expect(s, BILINEAR, rgb, 1.0 / 8, 2.0 / 8, 0xFF100008u);
    s->half_offset = 7;

    /* The TSP's width is 64, whereas the programmed row length is 32.
     * The left quarter of the coordinate range reaches stored texel 16. */
    s->texture.text_control = 1;
    bytes[16] = 26;
    bytes[17] = 0;
    bytes[30 + 0x400000] = 31;
    bytes[31 + 0x400000] = 0;
    expect(s, 3u << 3, rgb | STRIDE, 0.25, 0, 0xFF0000D0u);
    expect(s, CU | (3u << 3), rgb | STRIDE, 0.75, 0, 0xFF0000F8u);

    /* A 96-texel stride wraps every 3/4 of the 128-texel nominal width. */
    s->texture.text_control = 3;
    bytes[0] = 1; bytes[32] = 2; bytes[64] = 3;
    bytes[1] = bytes[33] = bytes[65] = 0;
    expect(s, 4u << 3, rgb | STRIDE, 2.25, 0, 0xFF000008u);
    expect(s, 4u << 3, rgb | STRIDE, -2.5, 0, 0xFF000018u);
    expect(s, FU | (4u << 3), rgb | STRIDE, 3.25, 0, 0xFF000010u);
}

static void indexed(kr_sampler *s) {
    /* V-first. Mix straight alpha too, including the red of a transparent texel. */
    bytes[0] = 0; bytes[1] = 1; bytes[2] = 2; bytes[3] = 3;
    palette[0] = 0x00FF0000;
    palette[1] = 0xFF00FF00;
    palette[2] = 0xFF0000FF;
    palette[3] = 0xFFFFFFFF;
    expect(s, BILINEAR, INDEXED, 0.125, 0.125, 0xBF808080);
    expect(s, BILINEAR, INDEXED, 0.125, 0.0625, 0x80800080);
    expect(s, BILINEAR, INDEXED, 0.0625, 0.0625, 0x00FF0000);
    uint32_t out = 42;
    assert(!kr_sample(s, 0, INDEXED, INFINITY, 0, &out));
    assert(!kr_sample(s, BILINEAR, INDEXED, 0, NAN, &out));
    assert(!kr_sample(s, 0, 4u << 27, 0, 0, &out));
    assert(!kr_sample(NULL, 0, 0, 0, 0, &out));
    assert(!kr_sample(s, 0, 0, 0, 0, NULL));
    s->texture.vram_size = 3;
    assert(!kr_sample(s, BILINEAR, INDEXED, 0.125, 0.125, &out));
    assert(out == 42);
}

static void fog(kr_sampler *s) {
    s->fog_ram = 0xFFFFFF;
    s->fog_vert = 0xFF0000;
    s->clamp_min = 0x00301008;
    s->clamp_max = 0xA0FCFEF0;
    s->fog_density = 0x8000;
    s->fog_table[0] = 0x1020;
    s->fog_table[16] = 0x3456;
    s->fog_table[127] = 0x78CA;
    const uint32_t off = 2u << 22, vertex = 1u << 22, replace = 3u << 22, clamp = 1u << 21;
    assert(kr_fog(s, off, 0xFC00FF01, 0, 1) == 0xFC00FF01);
    assert(kr_fog(s, off | clamp, 0xFC00FF01, 0, 1) == 0xA030FE08);
    assert(kr_fog(s, vertex, 0x5700FFFF, 128u << 24, 1) == 0x57807F7F);
    assert(kr_fog(s, 0, 0x57000000, 0, 0.25) == 0x57101010);
    assert(kr_fog(s, 0, 0x57000000, 0, 1.03125) == 0x57181818);
    assert(kr_fog(s, replace, 0x57000000, 0, 2) == 0x34FFFFFF);
    assert(kr_fog(s, replace, 0x57000000, 0, 1024) == 0xCAFFFFFF);
    s->fog_density = 0x80FF;  /* 1 x 2^-1 */
    assert(kr_fog(s, replace, 0, 0, 4) == 0x34FFFFFF);
    s->fog_density = 0xFF07;  /* 255, as in System Architecture p. 122 */
    assert(kr_fog(s, replace, 0, 0, 1.0 / 255) == 0x10FFFFFF);
}

int main(void) {
    kr_sampler s = {.half_offset = 7,
        .texture = {.vram = bytes, .vram_size = sizeof bytes, .palette = palette,
                    .palette_entries = 256, .pal_ram_ctrl = 3}};
    address(&s);
    indexed(&s);
    fog(&s);
    puts("Texture sampling and fog tests passed");
    return 0;
}
