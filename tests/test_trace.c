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

static void header(kr_ctx *c, uint32_t word, uint32_t tcw0, uint32_t tcw1) {
    kr_write32(c, SQ0 + 12, tcw0);
    kr_write32(c, SQ0 + 20, tcw1);
    send_block(c, word, 0);
}

static void texture_fixture(kr_ctx *c) {
    kr_write32(c, 0xFF000038u, 0x10);
    kr_write32(c, 0xFF00003Cu, 0x10);
    /* Same low 20 bits, distinct raw bases. Scan order disables mip. */
    header(c, 0x800000C8u, 0x861FFFFFu, 0x480FFFFFu);
    /* Split header. Count both fields from its first block, once. */
    header(c, 0x800000E8u, 0x900FFFFFu, 0x1C000040u);
    second_half(c, UINT32_MAX);
    /* Sprite offset color looks like a texture but is never a second TCW. */
    header(c, 0xA0000008u, 0x20000001u, 0xFFFFFFFFu);
    /* Palette bank bits must not select linear storage or stride. */
    header(c, 0x800000F8u, 0xEFE00002u, 0x36000002u);
    /* Missing shadow on a dual header. Record only the primary slot. */
    header(c, 0x80000048u, 0x38000001u, 0xFFFFFFFFu);
    header(c, 0x80000000u, 0xFFFFFFFFu, 0xFFFFFFFFu);
    send_block(c, 0, 0);
    header(c, 0x81000008u, 0xFFFFFFFFu, 0xFFFFFFFFu);
    send_block(c, 0, 0);
    /* A reset between the halves must discard both texture fields. */
    header(c, 0x800000E8u, 0xFFFFFFFFu, 0xFFFFFFFFu);
    kr_write32(c, LIST_CONT, 0x80000000u);
    assert(!(kr_read32(c, LIST_CONT) & 0x80000000u));
    header(c, 0x800000E8u, 0xFFFFFFFFu, 0xFFFFFFFFu);
}

static void probe_fixture(kr_ctx *c) {
    kr_write32(c, 0xFF000038u, 0x10);
    kr_write32(c, 0xFF00003Cu, 0x10);
    kr_write32(c, 0x005F8108u, 3); /* 8888 palette */
    kr_write32(c, 0x005F9004u, 0xFF112233u);
    kr_write32(c, 0xA4000000u, 1); /* first palette index */
    /* Same 8x8 palette twice, changing only palette RAM in between. */
    header(c, 0x80000008u, 0x30000000u, 0);
    kr_write32(c, 0x005F9004u, 0);
    header(c, 0x80000008u, 0x30000000u, 0);
    /* Secondary slot needs its own size. A 16x16 RGB texture at
     * 0x7FFF80 has a readable first texel but runs beyond VRAM. */
    kr_write32(c, SQ0 + 16, 9u);
    header(c, 0x800000E8u, 0x20000000u, 0x000FFFF0u);
    second_half(c, 0);
    /* Programmed stride is unavailable at zero. Then set 32 texels. */
    kr_write32(c, SQ0 + 8, 0x1Au);
    header(c, 0x80000008u, 0x06000000u, 0);
    kr_write32(c, 0x005F80E4u, 1);
    header(c, 0x80000008u, 0x06000000u, 0);
    send_block(c, 0, 0);
    assert(kr_read32(c, 0xA4000000u) == 1);
    assert(kr_read32(c, 0x005F9004u) == 0);
}

static void xy_fixture(kr_ctx *c) {
    kr_write32(c, 0xFF000038u, 0x10);
    send_block(c, 0x80000000u, 0);
    /* AB, AC, BC, then three coincident projected points. */
    for (unsigned i = 0; i < 4; ++i) {
        point(c, VERTEX, 0, 0, 0);
        point(c, VERTEX, i == 1 || i == 2 ? 1 : 0, 0, 0);
        kr_write32(c, SQ0 + 12, kr_f_bits(1));
        point(c, LAST, i == 0 || i == 2 ? 1 : -0.0f, 0, 0);
        kr_write32(c, SQ0 + 12, 0);
    }
    /* Three different points on one line. */
    point(c, VERTEX, 1, 3, 0);
    point(c, VERTEX, 2, 2, 0);
    point(c, LAST, 3, 1, 0);
    /* One potential repeated pair in a discarded strip. */
    point(c, VERTEX, 1, 1, 0);
    point(c, VERTEX, 1, 1, 0);
    point(c, VERTEX, 2, 2, 0);
    send_block(c, 0, 0);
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
    assert(!(kr_read32(c, LIST_CONT) & 0x80000000u));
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

static void preview_block(kr_ctx *c, const uint32_t data[8]) {
    for (unsigned i = 0; i < 8; i++) kr_write32(c, SQ0 + i * 4, data[i]);
    kr_pref(c, SQ0);
}

static void preview_fixture(kr_ctx *c) {
    uint32_t region[] = {0x80000000, 0x2000, 0x80000000, 0x80000000, 0x80000000,
                               getenv("KR_FIXTURE_BAD_GRID") ? 0x2520u : 0x2020u};
    for (unsigned i = 0; i < 6; i++) kr_write32(c, 0xA5001000u + i * 4, region[i]);
    kr_write32(c, 0xFF000038u, 0x10);
    kr_write32(c, 0x005F802Cu, 0x1000);
    kr_write32(c, 0x005F807Cu, 1u << 21); /* six-word regions */
    kr_write32(c, 0x005F8068u, 31u << 16);
    kr_write32(c, 0x005F806Cu, 31u << 16);
    kr_write32(c, 0x005F8124u, 0x2000);
    kr_write32(c, 0x005F813Cu, getenv("KR_FIXTURE_BAD_GRID") ? 40u : 0u);
    kr_write32(c, 0x005F8140u, 0x10001); /* opaque and punch, 32 bytes each */
    kr_write32(c, LIST_INIT, 0x80000000u);
    preview_block(c, (uint32_t[8]){0x80000000, 0xe0000000, 0x20900000});
    uint32_t edge = kr_f_bits(32), q = kr_f_bits(1);
    for (unsigned i = 0; i < 4; i++)
        preview_block(c, (uint32_t[8]){i == 3 ? LAST : VERTEX, (i & 1) ? edge : 0,
                      (i & 2) ? edge : 0, q, 0, 0, 0xff0a1a0d});
    preview_block(c, (uint32_t[8]){0});
    /* The green sprite has alpha zero. Only the second request accepts it. */
    preview_block(c, (uint32_t[8]){0xa4000000, 0, 0x20900000, 0, 0x0000ff00});
    q = kr_f_bits(2);
    preview_block(c, (uint32_t[8]){LAST, 0, 0, q, edge, 0, q, edge});
    preview_block(c, (uint32_t[8]){edge, q, 0, edge});
    preview_block(c, (uint32_t[8]){0});
    if (!getenv("KR_FIXTURE_PARTIAL")) {
        /* The most recent list is not the one selected by REGION_BASE. */
        kr_write32(c, 0x005F8124u, 0x4000);
        kr_write32(c, LIST_INIT, 0x80000000u);
    }
    preview_block(c, (uint32_t[8]){0x8000002c}); /* incomplete 64-byte header */
    uint32_t before = kr_read32(c, STATUS);
    kr_write32(c, 0x005F8014u, 1);
    if (getenv("KR_FIXTURE_SWITCH")) {
        /* Finish the split header that was still in flight while the old
         * region rendered. Now draw blue and select this completed list. */
        assert(kr_read32(c, STATUS) == before);
        preview_block(c, (uint32_t[8]){0});
        preview_block(c, (uint32_t[8]){0x80000000, 0xe0000000, 0x20900000});
        for (unsigned i = 0; i < 4; ++i)
            preview_block(c, (uint32_t[8]){i == 3 ? LAST : VERTEX, (i & 1) ? edge : 0,
                          (i & 2) ? edge : 0, q, 0, 0, 0xff0000ff});
        preview_block(c, (uint32_t[8]){0});
        region[1] = 0x4000;
        region[5] = 0x80000000;
        kr_write32(c, 0xA5001004u, region[1]);
        kr_write32(c, 0xA5001014u, region[5]);
        before = kr_read32(c, STATUS);
    }
    kr_write32(c, 0x005F811Cu, 0);
    kr_write32(c, 0x005F8014u, 1);
    assert(kr_read32(c, STATUS) == before);
    for (unsigned i = 0; i < 6; i++) assert(kr_read32(c, 0xA5001000u + i * 4) == region[i]);
}

/* A game at 8C020000-8C030000 between library code, for the boundary profile. */
static void boundary_fixture(kr_ctx *c) {
    static const char name[] = "FILE.BIN";
    for (unsigned i = 0; i < sizeof name; i++) kr_write8(c, 0x8C001000u + i, (uint8_t)name[i]);
    KR_ENTER(0x8C010000u);                      /* start-up code, in a library */
    c->r[15] = 0x8CFFF000u;
    c->pr = 0x8C010010u;
    KR_ENTER(0x8C020000u);                      /* the game's entry: a callback */

    c->r[15] = 0x8CFFEFF0u;                     /* the game calls a stub with a name */
    c->pr = 0x8C020010u;
    c->r[4] = 0x8C001000u;
    KR_ENTER(0x8C012000u);
    KR_ENTER(0x8C012800u);                      /* which jumps on: same stack, same PR */
    kr_boundary_add(KR_DEV_GDROM_CALL, 1);
    kr_boundary_add(KR_DEV_GDROM_SECTORS, 5);
    c->r[15] = 0x8CFFEFE0u;                     /* the target calls further into the library */
    c->pr = 0x8C012810u;
    KR_ENTER(0x8C013000u);
    (void)kr_read32(c, 0xFFD80008u);            /* timer counter */
    c->r[15] = 0x8CFFEFF0u;
    KR_BACK(0x8C012800u);
    KR_BACK(0x8C020000u);                       /* and returns to the game */

    (void)kr_read32(c, 0xA05F8000u);            /* the game reads a graphics register itself */
    kr_boundary_flush(0x8C020020u, KR_DEV_TA_POLY);

    kr_boundary_interrupt(0x8C020030u, c->r[15]);
    c->pr = 0x8C011000u;
    KR_ENTER(0x8C021000u);                      /* a handler calls into the game */
    kr_boundary_add(KR_DEV_MAPLE, 1);
    kr_boundary_resume(0x8C011800u, c);         /* the library finishes after its RTE */
    c->pr = 0x8C011810u;
    KR_ENTER(0x8C012000u);
    KR_BACK(0x8C011800u);
    kr_boundary_resume(0x8C020030u, c);         /* the interrupted code goes on */

    c->pr = 0x8C020040u;
    KR_ENTER(0x8C014000u);                      /* interrupted at its first instruction, */
    kr_boundary_interrupt(0x8C014000u, c->r[15]);
    kr_boundary_resume(0x8C014000u, c);
    KR_ENTER(0x8C014000u);                      /* so entered twice: one call */
    KR_BACK(0x8C020000u);

    c->r[15] = 0x8CFFF000u;
    KR_BACK(0x8C010000u);                       /* the game returns to the start-up code */
}

static void start(kr_ctx *c) {
    if (getenv("KR_FIXTURE_BOUNDARY")) boundary_fixture(c);
    if (getenv("KR_FIXTURE_PREVIEW")) preview_fixture(c);
    if (getenv("KR_FIXTURE_SQ")) sq_fixture(c);
    if (getenv("KR_FIXTURE_TA")) ta_fixture(c);
    if (getenv("KR_FIXTURE_TEXTURE")) texture_fixture(c);
    if (getenv("KR_FIXTURE_PROBE")) probe_fixture(c);
    if (getenv("KR_FIXTURE_XY")) xy_fixture(c);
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
