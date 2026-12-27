/* CPU-only tests of the optional movie renderer's acceptance and VRAM paths.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "../runtime/play/kr_cinema.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void geometry(void) {
    const uint32_t tsp = 0x2091a4f6, tcw = 0x1e080000;
    for (unsigned layout = 0; layout < 3; layout++) {
        unsigned h = layout == 0 ? 480 : layout == 1 ? 240 : 208;
        float low = h == 240 ? .25f : 0, high = h == 240 ? 239.25f : (float)h;
        float top = h == 208 ? 84 : 0, bottom = 480 - top;
        kr_cinema_corner p[] = {
            {0, top, 1, .25f, low}, {638, top, 1, 319.25f, low}, {0, bottom, 1, .25f, high},
            {0, bottom, 1, .25f, high}, {638, top, 1, 319.25f, low}, {638, bottom, 1, 319.25f, high}
        };
        CHECK(kr_cinema_rows(tsp, tcw, 320, 512, p) == h);
        CHECK(!kr_cinema_rows(tsp & ~(1u << 16), tcw, 320, 512, p));
        CHECK(!kr_cinema_rows(tsp, tcw ^ (1u << 26), 320, 512, p));
        CHECK(!kr_cinema_rows(tsp, tcw | (1u << 31), 320, 512, p));
        CHECK(!kr_cinema_rows(tsp, tcw, 352, 512, p));
        CHECK(!kr_cinema_rows(tsp, tcw, 320, h - 1, p));
        p[4].q = .9f;
        CHECK(!kr_cinema_rows(tsp, tcw, 320, 512, p));
        p[4].q = 1;
        p[1].u = NAN;
        CHECK(!kr_cinema_rows(tsp, tcw, 320, 512, p));
        p[1] = p[4];
        p[4] = p[0];  /* two triangles with a common side, not a common diagonal */
        CHECK(!kr_cinema_rows(tsp, tcw, 320, 512, p));
        p[2] = p[5];
        CHECK(kr_cinema_rows(tsp, tcw, 320, 512, p) == h);
        p[2].v = p[3].v = p[5].v = high - 1;
        CHECK(!kr_cinema_rows(tsp, tcw, 320, 512, p));
    }
}

static void bytes(void) {
    enum { BANK = 1 << 22, W = 32, H = 16 };
    static uint8_t vram[2 * BANK];
    uint8_t copy[2*W*H + 1], expect[2*W*H];
    unsigned base = BANK - W*H, tcw = 0x1e000000u | (base >> 2);
    for (unsigned y = 0; y < H; y++)
        for (unsigned x = 0; x < W*2; x++) {
            uint8_t v = (uint8_t)(x + 7*((x & 1) ? y : y/2));
            expect[y*2*W + x] = v;
            vram[base + y*W + ((x & 4) ? BANK : 0) + (x / 8)*4 + x%4] = v;
        }
    copy[sizeof expect] = 123;
    CHECK(kr_cinema_copy(copy, vram, sizeof vram, tcw, W, H));
    CHECK(!memcmp(copy, expect, sizeof expect) && copy[sizeof expect] == 123);
    CHECK(!kr_cinema_copy(copy, vram, sizeof vram - 1, tcw, W, H));
    CHECK(!kr_cinema_copy(copy, vram, sizeof vram, tcw + 1, W, H));
    CHECK(!kr_cinema_copy(copy, vram, sizeof vram, tcw, W - 1, H));
    CHECK(!kr_cinema_copy(copy, vram, sizeof vram, tcw, W, H - 1));
    vram[sizeof vram - 2]++; /* different chroma on the second row of the last pair */
    CHECK(!kr_cinema_copy(copy, vram, sizeof vram, tcw, W, H));
}

int main(void) {
    geometry();
    bytes();
    puts("Cinema tests passed");
    return 0;
}
