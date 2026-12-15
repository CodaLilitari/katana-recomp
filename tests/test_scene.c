/* Synthetic TA submissions and CPU-written region arrays. Link kr_scene.c.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_scene.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

#define TYPE2 (1u << 21)
#define LAST 0x80000000u
#define EMPTY 0xffffffffu

static void put(uint8_t *p, uint32_t word) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(word >> (8 * i));
}

static void tile(uint8_t *p, uint32_t header, uint32_t opaque) {
    put(p, header);
    put(p + 4, opaque);
    for (unsigned i = 2; i < 5; ++i) put(p + 4 * i, EMPTY);
}

/* Deliberately vary the marker independently of the latched list. */
static void submit(kr_recorder *r, uint32_t marker) {
    uint32_t words[8] = {0x80000000u, marker};
    kr_scene_submit(r, words, 8, 0);
}

static void fails(kr_recorder *r, const uint8_t *vram, size_t bytes, uint32_t base,
                  uint32_t cfg, const char *reason) {
    const char *error = NULL;
    CHECK(!kr_scene_select(r, vram, bytes, base, cfg, 0, 0, &error));
    CHECK(error && strcmp(error, reason) == 0);
}

static const kr_scene *one(kr_recorder *r, uint32_t ol, const char *reason) {
    uint8_t row[20];
    tile(row, LAST, ol);
    if (reason) {
        fails(r, row, sizeof row, 0, 0, reason);
        return NULL;
    }
    const char *error = "unset";
    const kr_scene *s = kr_scene_select(r, row, sizeof row, 0, 0, 0, 0, &error);
    CHECK(s && !error && s->region_count == 1);
    return s;
}

static void double_buffer(void) {
    kr_recorder *r = kr_recorder_create();
    CHECK(r);
    kr_scene_begin(r, 0, 0x200000, 0x10001, 0x102);
    uint32_t words[16] = {0x80000000u};
    words[15] = 11;
    kr_scene_submit(r, words, 16, 2);
    words[15] = 99;
    kr_scene_begin(r, 0, 0x400000, 0x10001, 0x102);
    submit(r, 22);

    /* Two type 1 records at offset 12, with an empty tile first. Tile
     * (1,1) points to the third list, past 4 * 64 + 3 * 32 bytes. */
    uint8_t raw[53] = {0};
    uint8_t *vram = raw + 1;
    tile(vram + 12, 0, EMPTY);
    tile(vram + 32, LAST | 0x104, EMPTY);
    put(vram + 44, 0x200160);
    const kr_scene *s = kr_scene_select(r, vram, 52, 12, 0, 1, 0, NULL);
    CHECK(s && s->width == 64 && s->height == 64 && s->region_count == 2);
    CHECK(s->segment_count == 1 && s->segments[0].count == 1);
    const kr_parameter *p = s->segments[0].parameters;
    CHECK(p->count == 16 && p->list == 2 && p->data[15] == 11);
    for (unsigned i = 0; i < 5; ++i) {
        CHECK(s->regions[0].segment[i] == KR_NO_SEGMENT);
        CHECK(s->regions[1].segment[i] == (i == 2 ? 0 : KR_NO_SEGMENT));
    }
    CHECK(s->regions[1].x == 1 && s->regions[1].y == 1 && s->regions[1].presort);
    put(vram + 36, 0x4000c0); /* split evidence across two valid recordings */
    fails(r, vram, 52, 12, 0, "no_match");
    put(vram + 44, 0x400160);
    s = kr_scene_select(r, vram, 52, 12, 0, 0, 0, NULL);
    CHECK(s && !s->regions[1].presort);
    CHECK(s->segments[0].parameters[0].data[1] == 22);

    /* Selecting the older buffer never redirects subsequent TA input. */
    CHECK(one(r, 0x200000, NULL)->segments[0].count == 1);
    submit(r, 33);
    CHECK(one(r, 0x400000, NULL)->segments[0].count == 2);
    CHECK(one(r, 0x200000, NULL)->segments[0].count == 1);
    kr_recorder_free(r);
}

static void multipass(void) {
    kr_recorder *r = kr_recorder_create();
    CHECK(r);
    kr_scene_begin(r, 0, 0x200000, 0x10013, 0x100102);
    submit(r, 11);
    kr_scene_begin(r, 1, 0x200f00, 0x13, 0x10000);
    uint32_t words[8] = {0x84000000u, 22};
    kr_scene_submit(r, words, 8, 4);

    /* x=19 comes first. 40 tiles at 64+32 bytes per tile in segment 0.
     * Segment 1 has its own 20-tile layout and only a punch-through list. */
    uint8_t row[48];
    tile(row, 0x1000004c, 0x2004c0);
    put(row + 12, 0x200c60);
    put(row + 20, EMPTY);
    tile(row + 24, 0xe000004cu, EMPTY);
    put(row + 44, 0x201160);
    const kr_scene *s = kr_scene_select(r, row, sizeof row, 0, TYPE2, 1, 0, NULL);
    CHECK(s && s->width == 640 && s->height == 64);
    CHECK(s->segment_count == 2 && s->region_count == 2);
    const kr_region *a = &s->regions[0], *b = &s->regions[1];
    CHECK(a->x == 19 && b->x == 19 && a->y == 0 && b->y == 0);
    CHECK(a->clear_z && !a->flush && !a->presort);
    CHECK(!b->clear_z && b->flush && b->presort);
    CHECK(a->segment[0] == 0 && a->segment[2] == 0 && a->segment[4] == KR_NO_SEGMENT);
    CHECK(b->segment[4] == 1 && b->segment[0] == KR_NO_SEGMENT);
    CHECK(s->segments[0].count == 1 && s->segments[1].count == 1);
    CHECK(s->segments[0].parameters[0].data[1] == 11);
    CHECK(s->segments[1].parameters[0].data[1] == 22);

    put(row + 28, 0x2004c0); /* a tile can refer to both segments */
    s = kr_scene_select(r, row, sizeof row, 0, TYPE2, 0, 0, NULL);
    CHECK(s && s->regions[1].segment[0] == 0 && s->regions[1].segment[4] == 1);
    put(row + 24, LAST | 0x14c); /* outside segment 1's clip, inside segment 0's */
    put(row + 28, EMPTY);
    put(row + 44, 0x2013e0);
    fails(r, row, sizeof row, 0, TYPE2, "no_match");
    kr_recorder_free(r);
}

static void region_bounds(void) {
    kr_recorder *r = kr_recorder_create();
    CHECK(r);
    kr_scene_begin(r, 0, 0, 0xf003f, 0x12321);
    submit(r, 1);
    uint8_t wide[24];
    tile(wide, LAST | 0xffc, 0x7fe0);
    put(wide + 8, 0x17fc0);
    put(wide + 12, 0x37f80);
    put(wide + 16, 0x47fc0);
    put(wide + 20, 0x4ffe0);
    const kr_scene *s = kr_scene_select(r, wide, sizeof wide, 0, TYPE2, 0, 0, NULL);
    CHECK(s && s->width == 2048 && s->height == 512);
    for (unsigned i = 0; i < 5; ++i) CHECK(s->regions[0].segment[i] == 0);
    fails(r, wide, 23, 0, TYPE2, "region_bounds");
    fails(r, wide, 24, 0xfffffc, TYPE2, "region_bounds");
    fails(r, wide, 24, 1, 0, "region_alignment");
    fails(r, NULL, 24, 0, TYPE2, "region_bounds");
    put(wide + 4, 0x7fe1);
    fails(r, wide, 24, 0, TYPE2, "list_alignment");
    tile(wide, LAST, EMPTY);
    fails(r, wide, 20, 0, 0, "no_evidence");
    tile(wide, LAST | 0x1000, 0x8000); /* y=16 */
    fails(r, wide, 20, 0, 0, "no_match");

    static uint8_t rows[8193 * 20];
    for (unsigned i = 0; i < 8193; ++i) tile(rows + i * 20, 0, 0);
    put(rows + 8192 * 20, LAST);
    fails(r, rows, 20, 0, 0, "region_bounds"); /* missing terminator */
    fails(r, rows, sizeof rows, 0, 0, "region_limit");
    put(rows + 8191 * 20, LAST);
    s = kr_scene_select(r, rows, 8192 * 20, 0, 0, 0, 0, NULL);
    CHECK(s && s->region_count == 8192 && s->regions[8191].segment[0] == 0);
    kr_recorder_free(r);
}

static void ambiguity(void) {
    kr_recorder *r = kr_recorder_create();
    CHECK(r);
    kr_scene_begin(r, 0, 0x1000, 0, 0x102);
    submit(r, 1);
    kr_scene_begin(r, 0, 0x1020, 0, 0x101);
    submit(r, 2);
    uint8_t row[20];
    tile(row, LAST, EMPTY);
    put(row + 12, 0x1040); /* either recording */
    fails(r, row, sizeof row, 0, 0, "ambiguous_scene");
    put(row + 4, 0x1000);
    const kr_scene *s = kr_scene_select(r, row, sizeof row, 0, 0, 0, 0, NULL);
    CHECK(s && s->segments[0].parameters[0].data[1] == 1);
    kr_scene_begin(r, 1, 0x1020, 0, 1);
    submit(r, 3);
    one(r, 0x1020, "ambiguous_segment");
    put(row + 8, 0x1040); /* disabled list */
    fails(r, row, sizeof row, 0, 0, "no_match");
    kr_recorder_free(r);
}

static void reuse(void) {
    kr_recorder *r = kr_recorder_create();
    CHECK(r);
    kr_scene_begin(r, 1, 0, 0, 1);
    submit(r, 1);
    one(r, 0, "no_scene");
    for (unsigned i = 0; i < 4; ++i) {
        kr_scene_begin(r, 0, 32 * i, 0, 1);
        submit(r, i);
    }
    for (unsigned i = 0; i < 4; ++i)
        CHECK(one(r, 32 * i, NULL)->segments[0].parameters[0].data[1] == i);
    kr_scene_begin(r, 0, 0, 0, 1);
    one(r, 0, "empty_scene");
    submit(r, 99);
    kr_scene_begin(r, 0, 128, 0, 1);
    submit(r, 4);
    one(r, 32, "no_match");
    CHECK(one(r, 0, NULL)->segments[0].parameters[0].data[1] == 99);
    CHECK(one(r, 128, NULL)->segments[0].parameters[0].data[1] == 4);

    uint32_t data[16] = {0};
    for (unsigned i = 0; i < 4; ++i) {
        kr_scene_begin(r, 0, 0, 0, 1);
        submit(r, 1);
        if (i == 0) kr_scene_submit(r, NULL, 8, 0);
        if (i == 1) kr_scene_submit(r, data, 4, 0);
        if (i == 2) kr_scene_submit(r, data, 17, 0);
        if (i == 3) kr_scene_submit(r, data, 8, 5);
        kr_scene_begin(r, 1, 0x2000, 0, 1);
        submit(r, 2);
        one(r, 0, "invalid_parameter");
        CHECK(one(r, 128, NULL)->segments[0].count == 1);
    }
    kr_recorder_free(r);
}

static void continuation_reuse(void) {
    kr_recorder *r = kr_recorder_create();
    CHECK(r);
    kr_scene_begin(r, 0, 0x1000, 0, 1);
    submit(r, 11);
    kr_scene_begin(r, 0, 0x2000, 0, 1);
    submit(r, 22);
    kr_scene_submit(r, NULL, 0, 0);
    kr_scene_begin(r, 1, 0x1000, 0, 1);
    submit(r, 33);
    one(r, 0x1000, "no_match"); /* never return stale marker 11 */
    one(r, 0x2000, "invalid_parameter");

    kr_scene_begin(r, 0, 0x3000, 0, 1);
    submit(r, 44);
    kr_scene_begin(r, 1, 0x4000, 0, 1);
    submit(r, 55);
    kr_scene_begin(r, 0, 0x4000, 0, 1);
    submit(r, 66);
    CHECK(one(r, 0x4000, NULL)->segments[0].parameters[0].data[1] == 66);
    one(r, 0x3000, "no_match");
    kr_scene_begin(r, 0, 0x7fffe0, 0, 1);
    submit(r, 77);
    CHECK(one(r, 0x7fffe0, NULL)->segments[0].count == 1);
    kr_scene_begin(r, 0, 0x7fffe0, 0, 2);
    submit(r, 88);
    one(r, 0x7fffe0, "list_bounds");
    kr_recorder_free(r);
}

static void limits(void) {
    kr_recorder *r = kr_recorder_create();
    CHECK(r);
    for (unsigned i = 0; i < 8; ++i) {
        kr_scene_begin(r, i != 0, 32 * i, 0, 1);
        for (unsigned j = 0; j < 8192; ++j) submit(r, 8192 * i + j);
    }
    const kr_scene *s = one(r, 224, NULL);
    CHECK(s->segment_count == 8 && s->regions[0].segment[0] == 7);
    CHECK(s->segments[7].count == 8192);
    CHECK(s->segments[7].parameters[8191].data[1] == 65535);
    submit(r, 65536);
    one(r, 0, "parameter_limit");
    for (unsigned i = 0; i < 9; ++i) {
        kr_scene_begin(r, i != 0, 32 * i, 0, 1);
        submit(r, i);
    }
    one(r, 0, "segment_limit");
    kr_scene_begin(r, 0, 0, 0, 1);
    submit(r, 8);
    CHECK(one(r, 0, NULL)->segments[0].count == 1);
    kr_recorder_free(r);
}

/* A save state keeps the recordings: a render after a load draws what was sent before it. */
static void save_state(void) {
    kr_recorder *r = kr_recorder_create();
    CHECK(r);
    kr_scene_begin(r, 0, 0, 0, 1);
    submit(r, 1);
    submit(r, 2);
    kr_scene_begin(r, 0, 0x1000, 0, 1);         /* a second recording, at another object list */
    submit(r, 3);
    size_t size = kr_scene_state_size(r);
    uint8_t *saved = malloc(size), *again = malloc(size);
    CHECK(saved && again);
    kr_scene_state_save(r, saved);

    kr_scene_begin(r, 0, 0, 0, 1);              /* what is sent after the save replaces the first */
    submit(r, 7);
    CHECK(one(r, 0, NULL)->segments[0].parameters[0].data[1] == 7);
    CHECK(kr_scene_state_load(r, saved, size, 0) && kr_scene_state_load(r, saved, size, 1));
    const kr_scene *s = one(r, 0, NULL);
    CHECK(s->segments[0].count == 2 && s->segments[0].parameters[0].data[1] == 1 &&
          s->segments[0].parameters[1].data[1] == 2);
    s = one(r, 0x1000, NULL);
    CHECK(s->segments[0].count == 1 && s->segments[0].parameters[0].data[1] == 3);
    CHECK(kr_scene_state_size(r) == size);
    kr_scene_state_save(r, again);
    CHECK(memcmp(saved, again, size) == 0);     /* saved again, the same bytes */

    /* Refused, and nothing changed: cut short, a buffer that does not exist, more parameters
     * than there are, a parameter in a sixth list. */
    CHECK(!kr_scene_state_load(r, saved, size - 1, 0));
    memcpy(again, saved, size);
    again[0] = 9;
    CHECK(!kr_scene_state_load(r, again, size, 0));
    memcpy(again, saved, size);
    again[6] = 1;
    CHECK(!kr_scene_state_load(r, again, size, 0));
    memcpy(again, saved, size);
    again[4u * 118u + 68u] = 5;
    CHECK(!kr_scene_state_load(r, again, size, 0));
    CHECK(one(r, 0, NULL)->segments[0].count == 2);
    free(saved);
    free(again);
    kr_recorder_free(r);
}

int main(void) {
    double_buffer();
    multipass();
    region_bounds();
    ambiguity();
    reuse();
    continuation_reuse();
    limits();
    save_state();
    puts("scene tests passed");
    return 0;
}
