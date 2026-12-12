/* Fixture for the headless trace checks in tools/test_runtime.py.
 * Synthetic entries collide in the watch index but have different addresses.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#include <assert.h>
#include <stdlib.h>

#define LIST_INIT 0x005F8144u
#define LIST_CONT 0x005F8160u
#define STATUS    0x005F6900u
#define VERTEX    0xE0000000u
#define LAST      0xF0000000u
#define SQ0       0xE0000000u
#define SQ1       0xE0000020u

static void send_block(kr_ctx *c, uint32_t word, uint32_t x) {
    kr_write32(c, SQ0, word);
    kr_write32(c, SQ0 + 4, x);
    kr_pref(c, SQ0);
}

static void ta_fixture(kr_ctx *c) {
    kr_write32(c, 0xFF000038u, 0x10); /* SQ0 to polygon FIFO */
    send_block(c, 0x8000002Cu, 0);    /* 64-byte intensity header */
    send_block(c, 0, 0);               /* continuation, not a list end */
    assert(!(kr_read32(c, STATUS) & (1u << 7)));
    send_block(c, VERTEX, 0x3F800000u);
    send_block(c, VERTEX, 0x40000000u);
    send_block(c, LAST, 0x7FC00000u);
    send_block(c, 0, 0);
    uint32_t lists = 1u << 7;
    assert(kr_read32(c, STATUS) == lists);

    send_block(c, 0x82000018u, 0);    /* textured floating color, two blocks per vertex */
    send_block(c, LAST, 0);
    send_block(c, 0, 0);               /* second half */
    assert(kr_read32(c, STATUS) == lists);
    send_block(c, 0, 0);
    lists |= 1u << 9;
    assert(kr_read32(c, STATUS) == lists);
    send_block(c, LAST, 0);            /* orphan after a 64-byte vertex */

    send_block(c, 0xA4000008u, 0);    /* sprite */
    send_block(c, LAST, 0);
    send_block(c, 0xFFFFFFFFu, 0);
    send_block(c, 0, 0);
    lists |= 1u << 21;
    assert(kr_read32(c, STATUS) == lists);
    send_block(c, 0x81000000u, 0);    /* opaque modifier */
    send_block(c, LAST, 0);
    send_block(c, 0, 0);
    assert(kr_read32(c, STATUS) == lists);
    send_block(c, 0, 0);
    lists |= 1u << 8;
    assert(kr_read32(c, STATUS) == lists);
    send_block(c, 0x83000000u, 0);    /* empty translucent modifier */
    assert(kr_read32(c, STATUS) == lists);
    send_block(c, 0, 0);

    /* All five list bits stick, even for the empty header. Acknowledge
     * just the translucent bit and check that the others survive. */
    lists |= 1u << 10;
    assert(kr_read32(c, STATUS) == lists);
    kr_write32(c, STATUS, 1u << 9);
    assert(kr_read32(c, STATUS) == (lists & ~(1u << 9)));
    kr_write32(c, STATUS, lists);
    send_block(c, 0x85000000u, 0);    /* reserved list */
    send_block(c, 0, 0);
    assert(!kr_read32(c, STATUS));
    send_block(c, 0xC0000000u, 0);    /* reserved parameter type */
    send_block(c, 0x8000002Cu, 0);    /* interrupted header */
    kr_write32(c, LIST_INIT, 0x80000000u);
    send_block(c, 0xA0000000u, 0);
    send_block(c, LAST, 0);            /* interrupted vertex */
    kr_write32(c, LIST_INIT, 0x80000000u);
    send_block(c, 0x8000002Cu, 0);    /* half a header at the trace stop */
}

static void second_half(kr_ctx *c, uint32_t word) {
    kr_write32(c, SQ1, word);
    kr_write32(c, SQ1 + 4, 0x7FC00000u); /* continuation data, never X */
    kr_pref(c, SQ1);
}

static void point(kr_ctx *c, uint32_t word, float x, float y, int wide) {
    kr_write32(c, SQ0 + 8, kr_f_bits(y));
    send_block(c, word, kr_f_bits(x));
    if (wide) second_half(c, word == LAST ? 0 : UINT32_MAX);
}

static void geometry_fixture(kr_ctx *c) {
    kr_write32(c, 0xFF000038u, 0x10);
    kr_write32(c, 0xFF00003Cu, 0x10);

    /* Two volumes, intensity mode 1. Header and vertices are 64 bytes.
     * EOS keeps the format. Three candidates, one collinear in XY. */
    send_block(c, 0x800000E8u, 0);
    second_half(c, 0);
    point(c, VERTEX, 0, 0, 1);
    point(c, VERTEX, 1, 0, 1);
    point(c, LAST,   0, 1, 1);
    point(c, VERTEX, 0, 0, 1);
    point(c, VERTEX, 1, 0, 1);
    point(c, VERTEX, 2, 0, 1);
    point(c, LAST,   0, 1, 1);
    assert(!kr_read32(c, STATUS));

    /* No texture: 64-byte header, 32-byte vertices. The middle Z is
     * infinite and affects all three candidates, including a flat one. */
    send_block(c, 0x800000E0u, 0);
    second_half(c, UINT32_MAX);
    point(c, VERTEX, 0, 0, 0);
    point(c, VERTEX, 1, 0, 0);
    kr_write32(c, SQ0 + 12, 0x7F800000u);
    point(c, VERTEX, 2, 0, 0);
    kr_write32(c, SQ0 + 12, 0);
    point(c, VERTEX, 0, 1, 0);
    point(c, LAST,   1, 1, 0);

    /* Mode 2 uses a 32-byte header and 64-byte textured vertices.
     * A user clip breaks the strip, so the next EOS stands alone. */
    send_block(c, 0x800000F8u, 0);
    point(c, VERTEX, 0, 0, 1);
    point(c, LAST,   1, 0, 1);
    point(c, VERTEX, 0, 0, 1);
    point(c, VERTEX, 1, 0, 1);
    send_block(c, 0x20000000u, 0);
    point(c, LAST,   0, 1, 1);
    assert(!kr_read32(c, STATUS));

    /* A new header and EOL each discard an unfinished strip. */
    for (int i = 0; i < 2; ++i) {
        send_block(c, 0x80000000u, 0);
        point(c, VERTEX, 0, 0, 0);
        point(c, VERTEX, 1, 0, 0);
        point(c, VERTEX, 2, 0, 0);
    }
    send_block(c, 0, 0);
    assert(kr_read32(c, STATUS) == (1u << 7));

    /* First reset, then stop, each halfway through an EOS vertex.
     * Only complete vertices count towards discarded and open lengths. */
    send_block(c, 0x82000018u, 0);
    point(c, VERTEX, 0, 0, 1);
    send_block(c, LAST, 0);
    kr_write32(c, LIST_CONT, 0x80000000u);
    send_block(c, 0x82000018u, 0);
    point(c, VERTEX, 0, 0, 1);
    point(c, VERTEX, 1, 0, 1);
    point(c, VERTEX, 2, 0, 1);
    send_block(c, LAST, 0x7FC00000u);
    assert(kr_read32(c, STATUS) == (1u << 7));
}

static void sq_fixture(kr_ctx *c) {
    kr_write32(c, 0xFF000038u, 0x0C);
    kr_write32(c, 0xFF00003Cu, 0x0C);
    c->sq[8] = 0x12345678u;
    kr_pref_at(c, 0x8C000000u, 0x8C011000u); /* ordinary prefetch */
    kr_pref_at(c, 0xE0000040u, 0x8C011000u);
    kr_pref_at(c, 0xE0000000u, 0x8C011000u);
    kr_pref_at(c, 0xE0000020u, 0x8C011000u);
    assert(kr_read32(c, 0x8C000020u) == 0x12345678u);
    kr_pref_at(c, 0xE0800000u, 0x8C011000u);
    kr_pref_at(c, 0xE0000040u, 0x8C011200u); /* same initial hash bucket */
    for (unsigned i = 0; i < 254; i++)
        kr_pref_at(c, 0xE0000000u, 0x8C020000u + i * 2);
    kr_pref_at(c, 0xE0000020u, 0x8C011000u);
}

static void start(kr_ctx *c) {
    if (getenv("KR_FIXTURE_SQ")) sq_fixture(c);
    if (getenv("KR_FIXTURE_TA")) ta_fixture(c);
    if (getenv("KR_FIXTURE_GEOMETRY")) geometry_fixture(c);
    KR_ENTER(0x8C010000u);
    c->r[4] = 0xFFFFFFFFu;
    c->r[5] = 5;
    c->r[6] = 0x80000001u;
    c->r[7] = 7;
    c->pr = 0x8C01000Cu;
    KR_ENTER(0x8C014000u);
    c->r[4] = 0x12345678u;
    if (getenv("KR_FIXTURE_VEC")) {
        c->r[4] = 0x8C001000u;
        kr_write32(c, c->r[4] + 4, 0x3F800000u);
        kr_write32(c, c->r[4] + 8, 0xBF000000u);
        kr_write32(c, c->r[4] + 12, 0x80000000u);
    }
    c->pr = 0x8C010020u;
    KR_ENTER(0x8C014000u);
    if (getenv("KR_FIXTURE_VEC")) {
        c->r[4] = 0x8CFFFFF4u;  /* three words at R4+4 would cross the end of RAM */
        for (unsigned i = 0; i < 1023; ++i) KR_ENTER(0x8C014000u);
    }
    for (;;) KR_POLL(1024);
}

const kr_fn_entry kr_fn_table[] = {{0x8C010000u, start}};
const uint32_t kr_fn_count = 1;
const kr_fn_entry kr_continuation_table[] = {{0, NULL}};
const uint32_t kr_continuation_count = 0;
