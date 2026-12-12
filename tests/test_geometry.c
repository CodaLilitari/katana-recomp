/* Synthetic HOLLY2 FIFO and background parameters. No runtime or disc needed.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_geometry.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define VERTEX 0xE0000000u
#define LAST   0xF0000000u
#define BAD    0x7F800001u

static uint32_t bits(float value) {
    uint32_t word;
    memcpy(&word, &value, sizeof word);
    return word;
}

static kr_parameter polygon(uint32_t flags) {
    return (kr_parameter){{0x80000000u | flags, 0x44332211u, 0x1234, 0x5678}, 8, 0};
}

static kr_parameter point(float x, float y, uint32_t color) {
    return (kr_parameter){{VERTEX, bits(x), bits(y), bits(1), 0, 0, color}, 8, 0};
}

static void rgb(uint32_t *w, float a, float r, float g, float b) {
    w[0] = bits(a);
    w[1] = bits(r);
    w[2] = bits(g);
    w[3] = bits(b);
}

static kr_triangle output[12];

static int collect(void *opaque, const kr_triangle *tri) {
    unsigned *count = opaque;
    assert(*count < sizeof output / sizeof output[0]);
    output[(*count)++] = *tri;
    return 1;
}

static kr_geometry_stats decode(const kr_parameter *p, size_t n) {
    unsigned count = 0;
    kr_geometry_stats st;
    memset(&st, 0xFF, sizeof st);
    assert(kr_decode_segment(&(kr_segment){p, n}, collect, &count, &st) == 1);
    assert(st.triangles == count);
    return st;
}

#define DECODE(p) decode((p), sizeof(p) / sizeof((p)[0]))

static void test_strips(void) {
    kr_parameter clip = {{0x20000000, 0, 0, 0, 65, 18, 70, 26}, 8, 0};
    kr_parameter a = point(0, 0, 1), b = point(1, 0, 2), c = point(0, 1, 3), d = point(1, 1, 4);
    d.data[0] = LAST;
    kr_parameter p[] = {clip, polygon(0x8a0000), a, b, c, d, a, point(1, 1, 3), d,
                        polygon(0x30002), a, b, d};
    p[1].list = 2;       /* latched list wins over PCW */
    p[9].list = 4;       /* Group_En clear, new clip but retain strip length */
    p[10].data[4] = 0xDEADBEEF; /* HOLLY2 untextured color at word 6 */
    kr_geometry_stats st = DECODE(p);
    assert(st.triangles == 4 && !st.invalid && !st.dropped);
    assert(output[0].list == 2 && output[0].xmin == 1 && output[0].ymin == 2);
    assert(output[0].xmax == 6 && output[0].ymax == 10);
    assert(output[0].v[2].base == 3 && output[1].v[2].base == 4);
    assert(output[1].v[0].y == 1 && output[1].v[1].x == 1 && output[1].v[1].y == 0);
    assert(output[2].v[1].x == output[2].v[2].x && output[2].v[1].y == output[2].v[2].y);
    assert(output[3].list == 4 && ((output[3].pcw >> 16) & 15) == 11);
    assert(output[3].v[0].base == 1 && output[3].v[1].base == 2 && output[3].v[2].base == 4);
    assert(((output[3].isp >> 22) & 15) == 2);

    kr_parameter end = {{0}, 8, 0}, h = polygon(0);
    kr_parameter interrupted[] = {h, a, b, c, clip, d, a, b, c, h, a, d, a, b, c, end, d, h, a};
    st = DECODE(interrupted);
    assert(st.triangles == 0 && st.dropped == 6 && st.invalid == 1);
}

static void test_colors_uv(void) {
    kr_parameter p[] = {polygon(0x10), point(0, 0, 0), point(1, 0, 0), point(0, 1, 0)};
    p[3].data[0] = LAST;
    p[1].data[4] = p[2].data[4] = BAD; /* flat color unused until vertex 3 */
    rgb(p[3].data + 4, 1, -1, 0.5f, 2);
    assert(DECODE(p).triangles == 1);
    assert(output[0].v[2].base == 0xFF0080FFu);
    assert(!output[0].xmin && !output[0].ymin && output[0].xmax == 63 && output[0].ymax == 15);
    kr_parameter flat[] = {p[0], p[1], p[2], point(0, 0, BAD), p[3]};
    kr_geometry_stats st = DECODE(flat);
    assert(st.invalid == 1 && st.triangles == 1 && output[0].v[2].base == 0xFF0080FFu);

    p[0] = polygon(0x1F); /* textured floating color with short UV */
    for (unsigned i = 1; i <= 3; ++i) {
        p[i].count = 16;
        p[i].data[4] = 0x3F003E80;
        p[i].data[5] = BAD;
        rgb(p[i].data + 8, 0.8f, 1, 0, 0);
        rgb(p[i].data + 12, 0.2f, 0, 1, 0);
    }
    assert(DECODE(p).triangles == 1);
    assert(output[0].v[0].u == 0.5 && output[0].v[0].v == 0.25);
    assert(output[0].v[0].base == 0xCCFF0000u && output[0].v[0].offset == 0x3300FF00u);
    assert(output[0].tsp == 0x1234 && output[0].tcw == 0x5678);
    p[2].data[12] = BAD;
    assert(DECODE(p).invalid == 1);
    p[0] = polygon(0x1B); /* unused offset */
    assert(DECODE(p).triangles == 1 && output[0].v[1].offset == 0);
    p[0] = polygon(0x1A); /* word 5 now holds full V */
    assert(DECODE(p).invalid == 3);
    for (unsigned i = 1; i <= 3; ++i) p[i].data[5] = bits(-1);
    assert(DECODE(p).triangles == 1 && output[0].v[0].v == -1);

    p[0] = polygon(0x0E);
    for (unsigned i = 1; i <= 3; ++i) {
        p[i].count = 8;
        p[i].data[6] = 0xFF765432;
        p[i].data[7] = 0x00203040;
    }
    assert(DECODE(p).triangles == 1 && output[0].v[0].base == 0xFF765432);
    p[0] = polygon(0x0F);
    assert(DECODE(p).triangles == 1 && output[0].v[0].v == 0.25);
    assert(output[0].v[0].offset == 0x00203040);

    /* One bad position suppresses the three overlapping triangles only. */
    kr_parameter v = point(0, 0, 0), f = v;
    f.data[0] = LAST;
    kr_parameter damaged[] = {polygon(2), v, v, v, v, v, f};
    damaged[3].data[3] = 0x7F800000;
    st = DECODE(damaged);
    assert(st.invalid == 1 && st.triangles == 1);
}

static void test_intensity(void) {
    kr_parameter v = point(1, 2, bits(0.5f)), f = v;
    v.data[4] = f.data[4] = BAD;
    f.data[0] = LAST;
    kr_parameter p[] = {polygon(0x26), v, v, f, polygon(0), polygon(0x32), v, v, f};
    rgb(p[0].data + 4, 0.8f, 1, 0, 0);
    kr_geometry_stats st = DECODE(p);
    assert(st.triangles == 2 && !st.invalid);
    assert(output[0].v[0].base == 0xCC800000u && output[1].v[0].base == 0xCC800000u);
    assert(!(output[0].pcw & 4)); /* offset ignored on untextured polygons */
    assert(decode(p + 5, 1).invalid == 1); /* no mode 1 latch in a new segment */

    kr_parameter wide[] = {polygon(0x2E), v, v, f};
    wide[0].count = 16;
    rgb(wide[0].data + 8, 0.8f, 1, 0, 0);
    rgb(wide[0].data + 12, 0.2f, 0, 1, 0);
    for (unsigned i = 1; i <= 3; i++) {
        wide[i].data[4] = bits(-0.25f);
        wide[i].data[5] = bits(2);
        wide[i].data[7] = bits(0.25f);
    }
    assert(DECODE(wide).triangles == 1);
    assert(output[0].v[0].u == -0.25 && output[0].v[0].v == 2);
    assert(output[0].v[1].base == 0xCC800000u && output[0].v[1].offset == 0x33004000u);
    kr_parameter reuse[] = {wide[0], polygon(0x3F), wide[1], wide[2], wide[3]};
    reuse[2].data[4] = 0x3F003E80;
    assert(DECODE(reuse).triangles == 1 && output[0].v[0].v == 0.25);
    assert(output[0].v[2].offset == 0x33004000u);
    kr_parameter broken[] = {wide[0], polygon(0x2E), polygon(0x3F)};
    assert(DECODE(broken).invalid == 2); /* malformed replacement destroys old latch */
    wide[0].data[12] = BAD;
    assert(decode(wide, 1).invalid == 1);
}

static void test_dual(void) {
    kr_parameter p[] = {polygon(0xC2), point(0, 0, 0), point(1, 0, 0), point(0, 1, 0)};
    p[3].data[0] = LAST;
    for (unsigned i = 1; i <= 3; i++) {
        p[i].data[4] = 0xFFAABBCC;
        p[i].data[5] = 0xFFEEDDCC;
    }
    assert(DECODE(p).triangles == 1 && output[0].v[0].base == 0xFFAABBCC);
    p[0] = polygon(0xCF);
    for (unsigned i = 1; i <= 3; ++i) {
        p[i].count = 16;
        p[i].data[4] = 0x3F003E80;
        p[i].data[6] = 0xFF123456;
        p[i].data[7] = 0xAA654321;
        p[i].data[8] = BAD;
    }
    kr_geometry_stats st = DECODE(p);
    assert(st.dual == 1 && st.triangles == 1);
    assert(output[0].v[2].base == 0xFF123456 && output[0].v[2].offset == 0xAA654321);
    p[0] = polygon(0xCE);
    for (unsigned i = 1; i <= 3; ++i) p[i].data[5] = bits(-2);
    assert(DECODE(p).triangles == 1 && output[0].v[2].v == -2);
    p[0] = polygon(0xEF);
    p[0].count = 16;
    rgb(p[0].data + 8, 1, 0, 0, 1);
    p[0].data[12] = BAD; /* area 1 face is unused */
    for (unsigned i = 1; i <= 3; ++i) {
        p[i].data[6] = bits(0.2f);
        p[i].data[7] = bits(0.8f);
    }
    assert(DECODE(p).triangles == 1);
    assert(output[0].v[2].base == 0xFF000033 && output[0].v[2].offset == 0xFF0000CC);
    p[0].data[0] = 0x800000EE;
    assert(DECODE(p).triangles == 1 && output[0].v[0].v == -2);
    p[0].data[0] = 0x800000E2;
    for (unsigned i = 1; i <= 3; ++i) {
        p[i].count = 8;
        p[i].data[4] = bits(0.4f);
        p[i].data[5] = p[i].data[6] = BAD;
    }
    assert(DECODE(p).triangles == 1 && output[0].v[0].base == 0xFF000066);
    kr_parameter bad[] = {polygon(0x48), polygon(0xD8)};
    assert(DECODE(bad).invalid == 2);
}

static int abort_second(void *opaque, const kr_triangle *tri) {
    return collect(opaque, tri) && *(unsigned *)opaque < 2;
}

static void test_sprite(void) {
    kr_parameter p[] = {{{0xA000000C, 0, 0xAB, 0xCD, 0xFF010203, 0xFE040506}, 8, 2},
                        {{LAST, 0, 0, bits(1), bits(2), 0, bits(2), bits(2),
                          bits(2), bits(3), 0, bits(2), BAD, 0, 0x3F800000, 0x3F803F80}, 16, 0}};
    kr_geometry_stats st = DECODE(p);
    assert(st.sprites == 1 && st.triangles == 2 && !st.invalid);
    assert(output[0].v[1].x == 2 && output[0].v[1].y == 0);
    assert(output[1].v[1].x == 2 && output[1].v[1].y == 2);
    kr_vertex d = output[1].v[2];
    assert(d.x == 0 && d.y == 2 && d.q == 2 && d.u == 0.5 && d.v == 1.5);
    assert(d.base == 0xFF010203 && d.offset == 0xFE040506);
    unsigned calls = 0;
    assert(!kr_decode_segment(&(kr_segment){p, 2}, abort_second, &calls, &st));
    assert(calls == 2 && st.triangles == 1 && !st.sprites);

    p[1].data[6] = p[1].data[9] = bits(0x1p60f);
    p[1].data[13] = 0x3f803f80u;
    p[1].data[14] = p[1].data[15] = 0;
    assert(DECODE(p).sprites == 1);
    d = output[1].v[2];
    assert(d.q == 1 && d.u == 1 && d.v == 1);
    p[1].data[9] = bits(3);
    p[1].data[6] = bits(4); /* reconstructed reciprocal depth is zero */
    st = DECODE(p);
    assert(st.invalid == 1 && !st.triangles);
    p[1].data[6] = bits(2);
    p[1].data[13] = BAD;
    assert(DECODE(p).invalid == 1);
    p[0].data[0] = 0xA0000000; /* untextured */
    assert(DECODE(p).sprites == 1 && !output[1].v[2].offset);
    p[1].data[8] = 0; /* singular ABC */
    assert(DECODE(p).invalid == 1);
}

static void test_invalid(void) {
    kr_geometry_stats st;
    kr_segment empty = {0}, broken = {NULL, 1};
    assert(!kr_decode_segment(NULL, collect, NULL, &st));
    assert(!kr_decode_segment(&empty, NULL, NULL, &st));
    assert(!kr_decode_segment(&empty, collect, NULL, NULL));
    assert(!kr_decode_segment(&broken, collect, NULL, &st));
    assert(kr_decode_segment(&empty, collect, NULL, &st) && !st.invalid);
    kr_parameter malformed[] = {{{0}, 0, 0}, {{0}, 17, 0}, polygon(0x2C), {{VERTEX}, 8, 0},
                                {{0x80000000}, 8, 5}, {{0xC0000000}, 8, 0}};
    st = DECODE(malformed);
    assert(st.invalid == 6 && !st.triangles);
    broken = (kr_segment){malformed, SIZE_MAX};
    assert(!kr_decode_segment(&broken, collect, NULL, &st) && !st.invalid);
    kr_parameter widths[] = {polygon(0x18), {{LAST}, 8, 0}, polygon(0), {{LAST}, 16, 0}};
    assert(DECODE(widths).invalid == 2);
    kr_parameter mod[] = {{{0x80000040}, 8, 1}, {{LAST}, 16, 0},
                          {{0x80000000}, 8, 3}, {{LAST}, 16, 0}};
    st = DECODE(mod);
    assert(st.modifiers == 2 && !st.triangles && !st.dual && !st.invalid);
}

static void put(uint8_t *dest, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) dest[i] = (uint8_t)(value >> (8*i));
}

static void background(void) {
    uint8_t raw[512] = {0};
    uint8_t *memory = raw + 1; /* intentionally unaligned */
    kr_triangle result;
    /* Vary the compact vertex layout, with two vertices before the tag
     * offset. The ISP word sits at byte address 28, regardless of skip. */
    for (unsigned flags = 0; flags < 16; ++flags) {
        if (!(flags & 8) && (flags & 5)) continue;
        unsigned coords = !(flags & 8) ? 0 : (flags & 1) ? 1 : 2;
        unsigned skip = 1 + coords + ((flags >> 2) & 1u);
        unsigned stride = 4 * (skip + 3), size = 28 + 12 + stride * 5;
        uint32_t tag = (skip << 24) | (7u << 3) | 2u;
        put(memory + 28, flags << 22);
        put(memory + 32, 99);
        put(memory + 36, 111);
        for (unsigned i = 0; i < 3; ++i) {
            uint8_t *p = memory + 40 + (i+2) * stride;
            put(p, bits(i == 1 ? 640 : 0));
            put(p+4, bits(i == 2 ? 480 : 0));
            put(p+8, bits(0.125f));
            if (coords == 1) put(p+12, 0x3F003F80);
            if (coords == 2) {
                put(p+12, bits(0.5f));
                put(p+16, bits(1));
            }
            put(p + 12 + 4*coords, i+1);
            if (flags & 4) put(p + 16 + 4*coords, i+4);
        }
        assert(kr_decode_background(memory, size, 0xFFF, tag, &result));
        assert(result.pcw == flags && result.tsp == 99 && result.tcw == 111);
        assert(result.v[0].q == 0.125 && result.v[1].x == 640 && result.v[2].y == 480);
        assert(result.v[2].base == 3 && result.v[1].offset == (flags & 4 ? 5 : 0));
        assert(result.v[0].u == (coords ? 0.5 : 0) && result.v[0].v == (coords ? 1 : 0));
        assert(!kr_decode_background(memory, size-1, 0, tag, &result));
        assert(!kr_decode_background(memory, size, 1u << 20, tag, &result));
        assert(!kr_decode_background(memory, size, 0, tag ^ (1u << 24), &result));
        assert(!kr_decode_background(memory, size, 0, tag | (1u << 27), &result));
        put(memory + 40 + 2*stride, BAD);
        assert(!kr_decode_background(memory, size, 0, tag, &result));
    }
}

int main(void) {
    background();
    test_strips();
    test_colors_uv();
    test_intensity();
    test_dual();
    test_sprite();
    test_invalid();
    puts("TA geometry tests passed");
    return 0;
}
