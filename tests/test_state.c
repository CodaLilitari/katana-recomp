/* Save states and safe points, with synthetic generated functions and no game or disc
 * (kr_state.h, docs/state.md). Link with runtime/src/kr_{core,dev,bios,disc,aica,mixer,
 * maple,state}.c and -lm.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr/kr_state.h"

#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

void kr_runtime_init(void);

#define SPIN       0x8C100000u   /* a loop: r0 counts turns up to r1 */
#define SPIN_BODY  0x8C100004u   /* its back edge's target */
#define FINISH     0x8C100020u   /* where SPIN returns: ends the run */
#define OUTER      0x8C100100u   /* calls INNER through kr_call, as a native library would, then loops */
#define OUTER_BODY 0x8C100104u
#define INNER      0x8C100200u
#define INNER_BODY 0x8C100204u
#define LEAF       0x8C100300u   /* a function with no continuation at its entry */
#define CALLS      0x8C100400u   /* a loop calling LEAF: events land at LEAF's entry too */
#define CALLS_BODY 0x8C100404u
#define CALLS_BACK 0x8C10040Au   /* the return address after the call */
#define HANDLER    0x8C100600u   /* VBR + 0x600 with VBR 0x8C100000 */
#define WRITER     0x8C100700u   /* a loop that writes memory everywhere: r0 counts turns up to r1 */
#define WRITER_BODY 0x8C100704u
#define ISTNRM     0x005F6900u
#define IML2NRM    0x005F6910u

#define LOOP_COST 100u

/* ---- synthetic generated code ------------------------------------------------------------------ */

static void spin(kr_ctx *c) {
    uint32_t resume = c->resume;
    c->resume = 0;
    if (resume) {
        switch (resume) {
        case SPIN_BODY: goto body;
        default: kr_bad_jump(c, SPIN, resume); return;
        }
    }
    KR_ENTER(SPIN);
body:
    if (c->r[0] < c->r[1]) {
        c->r[0]++;
        c->r[2] = c->r[2] * 33u + c->r[0];      /* something that depends on every turn */
        KR_POLL_AT(LOOP_COST, SPIN_BODY);
        goto body;
    }
}

static void finish(kr_ctx *c) {
    c->r[3]++;
    c->pr = 0;                              /* the trampoline stops at a zero PR */
}

static unsigned inner_safe_points;          /* safe points seen while INNER ran: must stay 0 */
static int in_inner;

static void inner(kr_ctx *c) {
    uint32_t resume = c->resume;
    c->resume = 0;
    if (resume) {
        switch (resume) {
        case INNER_BODY: goto body;
        default: kr_bad_jump(c, INNER, resume); return;
        }
    }
    KR_ENTER(INNER);
body:
    if (c->r[4] < c->r[5]) {
        c->r[4]++;
        KR_POLL_AT(LOOP_COST, INNER_BODY);
        goto body;
    }
}

static void outer(kr_ctx *c) {
    uint32_t resume = c->resume;
    c->resume = 0;
    if (resume) {
        switch (resume) {
        case OUTER_BODY: goto body;
        default: kr_bad_jump(c, OUTER, resume); return;
        }
    }
    KR_ENTER(OUTER);
    in_inner = 1;
    kr_call(c, INNER);                      /* a second kr_call is open in there */
    in_inner = 0;
    CHECK(!c->resume);
body:
    if (c->r[6] < c->r[7]) {
        c->r[6]++;
        KR_POLL_AT(LOOP_COST, OUTER_BODY);
        goto body;
    }
}

static void leaf(kr_ctx *c) {
    KR_ENTER(LEAF);
    c->r[8]++;
}

static void calls(kr_ctx *c) {
    uint32_t resume = c->resume;
    c->resume = 0;
    if (resume) {
        switch (resume) {
        case CALLS_BODY: goto body;
        case CALLS_BACK: goto back;
        default: kr_bad_jump(c, CALLS, resume); return;
        }
    }
    KR_ENTER(CALLS);
body:
    if (c->r[9] < c->r[10]) {
        c->r[9]++;
        c->r[11] = c->pr;                   /* as the guest would keep it: nothing in C locals */
        c->pr = CALLS_BACK;
        leaf(c);
        if (c->resume) return;
        if (c->pr != CALLS_BACK) { c->resume = c->pr; return; }
back:
        c->pr = c->r[11];
        KR_POLL_AT(LOOP_COST, CALLS_BODY);
        goto body;
    }
}

static uint32_t game_block[4];
static uint32_t list[16];                   /* a part with code: as long as list_length */

static void writer(kr_ctx *c) {
    uint32_t resume = c->resume;
    c->resume = 0;
    if (resume) {
        switch (resume) {
        case WRITER_BODY: goto body;
        default: kr_bad_jump(c, WRITER, resume); return;
        }
    }
    KR_ENTER(WRITER);
body:
    if (c->r[0] < c->r[1]) {
        c->r[0]++;
        c->r[2] = c->r[2] * 33u + c->r[0];
        kr_write32(c, 0x8C200000u + (c->r[2] & 0x003FFFFCu), c->r[2]);              /* 4 MB of main RAM */
        kr_write8(c, 0x8C600000u + (c->r[0] & 0xFFFFu), (uint8_t)c->r[0]);
        if ((c->r[0] & 63u) == 0) kr_write32(c, 0xA5000000u + (c->r[2] & 0x007FFFFCu), c->r[0]);  /* video memory */
        if ((c->r[0] & 127u) == 0) kr_write32(c, 0xA0900000u + (c->r[2] & 0x000FFFFCu), c->r[0]); /* sound memory */
        game_block[1] = c->r[0];                                                    /* parts without pages */
        list[0] = c->r[2];
        KR_POLL_AT(LOOP_COST, WRITER_BODY);
        goto body;
    }
}

static unsigned handled;

static void handler(kr_ctx *c) {
    handled++;
    kr_write32(c, ISTNRM, 1u << 3);         /* acknowledge vertical blank in */
    kr_rte(c);
}

const kr_fn_entry kr_fn_table[] = {
    {SPIN, spin}, {FINISH, finish}, {OUTER, outer}, {INNER, inner}, {LEAF, leaf}, {CALLS, calls},
    {HANDLER, handler}, {WRITER, writer},
};
const uint32_t kr_fn_count = sizeof kr_fn_table / sizeof kr_fn_table[0];
const kr_fn_entry kr_continuation_table[] = {
    {SPIN_BODY, spin}, {OUTER_BODY, outer}, {INNER_BODY, inner}, {CALLS_BODY, calls}, {CALLS_BACK, calls},
    {WRITER_BODY, writer},
};
const uint32_t kr_continuation_count = sizeof kr_continuation_table / sizeof kr_continuation_table[0];

/* ---- parts of the test's own ------------------------------------------------------------------- */

static uint32_t host_block[2];
static unsigned list_length;
static int refuse;

static size_t list_size(void *user) { (void)user; return 4u * list_length; }
static void list_save(void *user, uint8_t *out) { (void)user; memcpy(out, list, 4u * list_length); }
static int list_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    if (refuse || size % 4u || size / 4u > 16u) return 0;
    if (apply) {
        list_length = (unsigned)(size / 4u);
        memcpy(list, in, size);
    }
    return 1;
}

/* ---- runs ----------------------------------------------------------------------------------------- */

typedef struct {
    unsigned count;
    uint32_t resume[256];
    uint64_t cycles[256];
    uint32_t sr[256];
    int nested[256];
} seen_t;
static seen_t seen;

static void record(kr_ctx *c, void *user) {
    (void)user;
    if (in_inner) inner_safe_points++;
    if (seen.count < 256) {
        seen.resume[seen.count] = c->resume;
        seen.cycles[seen.count] = kr_cycles;
        seen.sr[seen.count] = kr_get_sr(c);
        seen.nested[seen.count] = in_inner;
    }
    seen.count++;
}

static uint8_t *start;                      /* the machine before every run */
static size_t start_size;

static void begin(kr_ctx *c) {
    CHECK(kr_state_load(c, start, start_size));
    c->resume = 0;
    c->pr = FINISH;
    memset(&seen, 0, sizeof seen);
    inner_safe_points = 0;
    handled = 0;
}

/* Where vertical blank in falls: line 480 of 525 in every frame. */
static uint64_t vblank_in(uint64_t frame) {
    return (KR_FRAME_CYCLES / 525u) * 480u + frame * KR_FRAME_CYCLES;
}

/* ---- save and load, at the level of parts --------------------------------------------------------- */

static uint32_t name_check(const uint8_t *snapshot, size_t size) {
    /* Parts follow the context in the order of their names. */
    const uint8_t *at = snapshot + 16;
    char last[40] = "";
    uint32_t parts = 0;
    uint32_t count;
    memcpy(&count, snapshot + 12, 4);
    for (uint32_t i = 0; i < count; i++) {
        unsigned n = at[0];
        char name[40];
        memcpy(name, at + 1, n);
        name[n] = 0;
        uint64_t bytes;
        memcpy(&bytes, at + 1 + n + 1, 8);
        if (i == 0) CHECK(!strcmp(name, "cpu"));     /* the context first, then the parts */
        else CHECK(strcmp(last, name) < 0);
        if (i) strcpy(last, name);
        at += 1u + n + 1u + 8u + bytes;
        parts++;
    }
    CHECK(at == snapshot + size);
    return parts;
}

static void test_parts(kr_ctx *c) {
    list_length = 3;
    list[0] = 10; list[1] = 20; list[2] = 30;
    game_block[0] = 1; host_block[0] = 2;
    kr_ram[0x1000] = 0x5A;
    c->r[7] = 77;
    c->resume = SPIN_BODY;                  /* as at a safe point */
    size_t size = kr_state_size();
    uint8_t *s = malloc(size);
    CHECK(s && kr_state_save(c, s, size) == size);
    CHECK(kr_state_save(c, s, size - 1) == 0);
    CHECK(name_check(s, size) > 30);
    uint64_t game = kr_state_hash(c, KR_STATE_GAME), host = kr_state_hash(c, KR_STATE_HOST);

    /* A host part is not what the game observes, and the other way round. */
    host_block[1] = 9;
    CHECK(kr_state_hash(c, KR_STATE_GAME) == game && kr_state_hash(c, KR_STATE_HOST) != host);
    host_block[1] = 0;
    game_block[3] = 9;
    CHECK(kr_state_hash(c, KR_STATE_GAME) != game && kr_state_hash(c, KR_STATE_HOST) == host);
    game_block[3] = 0;
    c->r[7] = 78;
    CHECK(kr_state_hash(c, KR_STATE_GAME) != game && kr_state_hash(c, KR_STATE_HOST) == host);
    c->r[7] = 77;
    CHECK(kr_state_hash(c, KR_STATE_GAME) == game);

    /* 0/0 has a sign on x86 and none on ARM. That is no difference, in either half of a word, nor in one that a part
     * has left over at its end. Every other bit is one, and so is the sign of any other number. */
    uint32_t *const places[] = {(uint32_t *)(void *)(kr_ram + 0x3000), (uint32_t *)(void *)(kr_ram + 0x3004), &list[2]};
    static const uint32_t others[] = {0x7FC00001u, 0xFFC00001u, 0x7F800000u, 0xFF800000u, 0x7F400000u, 0xFFFFFFFFu, 0x80000000u, 0};
    for (unsigned i = 0; i < sizeof places / sizeof places[0]; i++) {
        uint32_t before = *places[i];
        *places[i] = 0xFFC00000u;
        uint64_t with_sign = kr_state_hash(c, KR_STATE_GAME);
        *places[i] = 0x7FC00000u;
        CHECK(kr_state_hash(c, KR_STATE_GAME) == with_sign && with_sign != game);
        for (unsigned k = 0; k < sizeof others / sizeof others[0]; k++) {
            *places[i] = others[k];
            uint64_t one = kr_state_hash(c, KR_STATE_GAME);
            CHECK(one != with_sign && (others[k] == before) == (one == game));
            *places[i] = others[k] ^ 0x80000000u;
            CHECK(kr_state_hash(c, KR_STATE_GAME) != one);
        }
        *places[i] = before;
    }
    CHECK(kr_state_hash(c, KR_STATE_GAME) == game);

    /* As it enters a routine the game can no longer read what the last one left in the registers it need not
     * keep, nor what is below the stack pointer. Anything else still counts, and so does the first word above. */
    kr_state_range without[2] = {{0x2000, 0x2010}, {0x1800, 0x1900}};
    uint32_t stack = c->r[15];
    c->r[15] = 0x8C020000u;
    uint64_t live = kr_state_hash_live(c, NULL, 0, 0), less = kr_state_hash_live(c, without, 2, 0);
    CHECK(live != less);
    kr_ctx kept = *c;
    c->r[7]++; c->fr[11]++; c->rbank[0]++; c->spc++; c->fpul++;
    kr_ram[0x1FFFF]++; kr_ram[0x18000]++;
    CHECK(kr_state_hash_live(c, NULL, 0, 0) == live && kr_state_hash_live(c, without, 2, 0) == less);
    *c = kept;
    uint8_t *counts[] = {(uint8_t *)&c->r[8], (uint8_t *)&c->fr[12], (uint8_t *)&c->xf[3], (uint8_t *)&c->sq[0],
                         (uint8_t *)&c->macl, &kr_ram[0x20000], &kr_ram[0x17FFF], &kr_ram[0x17FF], &kr_ram[0x1900],
                         &kr_ram[0x2010], (uint8_t *)&game_block[0]};
    for (unsigned i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        ++*counts[i];
        CHECK(kr_state_hash_live(c, NULL, 0, 0) != live && kr_state_hash_live(c, without, 2, 0) != less);
        --*counts[i];
    }
    for (uint32_t at = 0x1800; at < 0x2010; at += at == 0x18FF ? 0x701u : 1u) {        /* what is left out, end to end */
        if (at % 5u) continue;
        kr_ram[at]++;
        CHECK(kr_state_hash_live(c, NULL, 0, 0) != live && kr_state_hash_live(c, without, 2, 0) == less);
        kr_ram[at]--;
    }
    CHECK(kr_state_hash_live(c, NULL, 0, 0) == live && kr_state_hash_live(c, without, 2, 0) == less);
    kr_ram[0x1FFFF]--; kr_ram[0x18000]--;
    c->r[15] = stack;
    CHECK(kr_state_hash(c, KR_STATE_GAME) == game);

    /* Everything comes back, a part with code at the size it had. */
    list_length = 7;
    list[0] = 11;
    game_block[0] = 3; host_block[0] = 4;
    kr_ram[0x1000] = 0xA5;
    c->r[7] = 1;
    CHECK(kr_state_load(c, s, size));
    CHECK(list_length == 3 && list[0] == 10 && list[2] == 30);
    CHECK(game_block[0] == 1 && host_block[0] == 2 && kr_ram[0x1000] == 0x5A && c->r[7] == 77);
    CHECK(kr_state_hash(c, KR_STATE_GAME) == game && kr_state_hash(c, KR_STATE_HOST) == host);

    /* A snapshot that does not fit changes nothing: not some parts and not others. */
    kr_ram[0x1000] = 0xA5;
    c->r[7] = 1;
    list_length = 7;
    refuse = 1;
    CHECK(!kr_state_load(c, s, size));
    refuse = 0;
    uint8_t *bad = malloc(size + 1);
    CHECK(bad);
    memcpy(bad, s, size);
    bad[0] ^= 1;                            /* not a snapshot */
    CHECK(!kr_state_load(c, bad, size));
    bad[0] ^= 1;
    CHECK(!kr_state_load(c, bad, size - 1));   /* cut short */
    bad[size] = 0;
    CHECK(!kr_state_load(c, bad, size + 1));   /* something after the last part */
    bad[12] ^= 1;                           /* another number of parts */
    CHECK(!kr_state_load(c, bad, size));
    bad[12] ^= 1;
    bad[17] ^= 0x20;                        /* the context's name */
    CHECK(!kr_state_load(c, bad, size));
    bad[17] ^= 0x20;
    CHECK(kr_ram[0x1000] == 0xA5 && c->r[7] == 1 && list_length == 7);

    /* Not a safe point: nothing would say where generated code goes on. */
    list_length = 3;
    kr_ctx nowhere = *c;
    nowhere.resume = 0;
    CHECK(kr_state_size() == size && kr_state_save(&nowhere, bad, size) == size);
    CHECK(!kr_state_load(c, bad, size));
    CHECK(kr_state_load(c, s, size));
    CHECK(kr_ram[0x1000] == 0x5A && c->r[7] == 77 && list_length == 3);
    free(bad);
    free(s);
    kr_ram[0x1000] = 0;
    c->r[7] = 0;
    puts("State parts tests passed");
}

/* ---- safe points ------------------------------------------------------------------------------- */

static void test_invisible(kr_ctx *c) {
    /* Without safe points, then with: the same run. */
    begin(c);
    c->r[1] = 400000;                       /* about twelve frames */
    kr_call(c, SPIN);
    CHECK(c->r[0] == 400000 && c->r[3] == 0 && seen.count == 0);
    uint64_t cycles = kr_cycles;
    uint32_t r2 = c->r[2];

    begin(c);
    c->r[1] = 400000;
    kr_safe_points(record, NULL);
    kr_call(c, SPIN);
    kr_safe_points(NULL, NULL);
    CHECK(c->r[0] == 400000 && c->r[2] == r2 && kr_cycles == cycles);
    CHECK(c->r[3] == 1);                    /* resumed, SPIN ran out into FINISH through its PR */
    CHECK(seen.count >= 11 && seen.count <= 13);
    for (unsigned i = 0; i < seen.count; i++) {
        CHECK(seen.resume[i] == SPIN_BODY);
        /* At the first event after vertical blank in: events come at least once a line. */
        CHECK(seen.cycles[i] >= vblank_in(i) && seen.cycles[i] < vblank_in(i) + 2u * (KR_FRAME_CYCLES / 525u));
    }
    puts("Safe points leave a run as it was");
}

typedef struct {
    uint64_t save_at, compare_at;           /* safe points, counted from 1 */
    uint8_t *snapshot;
    size_t size;
    uint64_t game, host;
    int loaded, compared;
    unsigned count;
} rewind_t;

static void rewind_once(kr_ctx *c, void *user) {
    rewind_t *r = user;
    r->count++;
    if (r->count == r->save_at && !r->loaded) {
        r->size = kr_state_size();
        r->snapshot = malloc(r->size);
        CHECK(r->snapshot && kr_state_save(c, r->snapshot, r->size) == r->size);
    }
    if (r->count == r->compare_at) {
        uint64_t game = kr_state_hash(c, KR_STATE_GAME), host = kr_state_hash(c, KR_STATE_HOST);
        if (!r->loaded) {
            r->game = game;
            r->host = host;
            CHECK(kr_state_load(c, r->snapshot, r->size));      /* back to save_at, and go on from there */
            r->count = (unsigned)r->save_at;
            r->loaded = 1;
        } else {
            CHECK(game == r->game && host == r->host);
            r->compared = 1;
        }
    }
}

static void test_rewind(kr_ctx *c) {
    begin(c);
    c->r[1] = 400000;
    kr_call(c, SPIN);
    uint64_t cycles = kr_cycles;
    uint32_t r2 = c->r[2];

    begin(c);
    c->r[1] = 400000;
    rewind_t r = {.save_at = 3, .compare_at = 7};
    kr_safe_points(rewind_once, &r);
    kr_call(c, SPIN);
    kr_safe_points(NULL, NULL);
    CHECK(r.loaded && r.compared);
    CHECK(c->r[0] == 400000 && c->r[2] == r2 && kr_cycles == cycles && c->r[3] == 1);
    free(r.snapshot);
    puts("A run rewound to a safe point goes on as it went");
}

static void test_nested(kr_ctx *c) {
    /* No safe point while a second kr_call is open; the first after it closes. */
    begin(c);
    c->r[5] = 100000;                       /* INNER: about three frames */
    c->r[7] = 100000;                       /* OUTER's own loop: about three more */
    kr_safe_points(record, NULL);
    kr_call(c, OUTER);
    kr_safe_points(NULL, NULL);
    CHECK(c->r[4] == 100000 && c->r[6] == 100000);
    CHECK(inner_safe_points == 0 && seen.count >= 3);
    for (unsigned i = 0; i < seen.count && i < 256; i++) CHECK(seen.resume[i] == OUTER_BODY && !seen.nested[i]);
    /* The vertical blanks while INNER ran made one safe point, at OUTER's first event. */
    CHECK(seen.cycles[0] >= (uint64_t)LOOP_COST * 100000u);
    puts("No safe point inside a nested call");
}

static void test_entries(kr_ctx *c) {
    /* LEAF's entry has no continuation: never a safe point there. */
    begin(c);
    c->r[10] = 150000;
    kr_call(c, CALLS);
    uint64_t cycles = kr_cycles;
    begin(c);
    c->r[10] = 150000;
    kr_safe_points(record, NULL);
    kr_call(c, CALLS);
    kr_safe_points(NULL, NULL);
    CHECK(c->r[8] == 150000 && c->r[9] == 150000 && kr_cycles == cycles);
    CHECK(seen.count >= 5);
    for (unsigned i = 0; i < seen.count && i < 256; i++) CHECK(seen.resume[i] == CALLS_BODY);
    puts("No safe point at a function's entry");
}

static void test_interrupts(kr_ctx *c) {
    /* With vertical blank in delivered, the safe point is where the handler returns to. */
    begin(c);
    kr_write32(c, IML2NRM, 1u << 3);
    c->vbr = HANDLER - 0x600u;
    c->r[15] = 0x8CFF0000u;
    c->r[1] = 200000;
    kr_call(c, SPIN);
    unsigned without = handled;
    uint64_t cycles = kr_cycles;
    uint32_t r2 = c->r[2];
    CHECK(without >= 5);

    begin(c);
    kr_write32(c, IML2NRM, 1u << 3);
    c->vbr = HANDLER - 0x600u;
    c->r[15] = 0x8CFF0000u;
    c->r[1] = 200000;
    kr_safe_points(record, NULL);
    kr_call(c, SPIN);
    kr_safe_points(NULL, NULL);
    CHECK(handled == without && kr_cycles == cycles && c->r[2] == r2);
    CHECK(seen.count == without);
    for (unsigned i = 0; i < seen.count && i < 256; i++)
        CHECK(seen.resume[i] == SPIN_BODY && !(seen.sr[i] & KR_SR_BL) && !(seen.sr[i] & KR_SR_RB));
    kr_write32(c, IML2NRM, 0);
    puts("A safe point where an interrupt returns");
}

/* ---- rewinding ---------------------------------------------------------------------------------- */

static void test_checkpoints(kr_ctx *c) {
    CHECK(kr_state_load(c, start, start_size));
    CHECK(kr_state_ring(4));
    CHECK(!kr_state_rewind(c, 1));          /* nothing kept yet */
    list_length = 3;
    list[0] = 1;
    game_block[0] = 1;
    host_block[0] = 1;
    kr_write32(c, 0x8C201000u, 0x11111111u);
    kr_write32(c, 0xA5001000u, 0x22222222u);    /* video memory, 32-bit path */
    kr_write32(c, 0xA0901000u, 0x33333333u);    /* sound memory */
    c->r[7] = 1;
    CHECK(kr_state_checkpoint(c, 10));
    uint64_t game = kr_state_hash(c, KR_STATE_GAME), host = kr_state_hash(c, KR_STATE_HOST);
    CHECK(!kr_state_checkpoint(c, 10));     /* ids rise */
    kr_ctx nowhere = *c;
    nowhere.resume = 0;
    CHECK(!kr_state_checkpoint(&nowhere, 11));  /* only at a safe point */

    /* Two more, then changes after the newest: a rewind undoes all of them. */
    kr_write32(c, 0x8C201000u, 0x44444444u);
    kr_write32(c, 0x8C9FF000u, 0x55555555u);
    kr_write32(c, 0xA5001000u, 0x66666666u);
    game_block[0] = 2;
    list_length = 5;
    c->r[7] = 2;
    CHECK(kr_state_checkpoint(c, 20));
    kr_write32(c, 0x8C201000u, 0x77777777u);
    kr_write32(c, 0xA0901000u, 0x88888888u);
    host_block[0] = 3;
    c->r[7] = 3;
    CHECK(kr_state_checkpoint(c, 30));
    kr_write32(c, 0x8C201000u, 0x99999999u);
    kr_write32(c, 0x8C300000u, 0xAAAAAAAAu);
    list[0] = 4;
    c->r[7] = 4;
    CHECK(kr_state_kept() == 3 && kr_state_kept_id(0) == 10 && kr_state_kept_id(2) == 30);
    CHECK(!kr_state_rewind(c, 25));         /* not kept: nothing changes */
    CHECK(c->r[7] == 4 && list[0] == 4 && kr_read32(c, 0x8C201000u) == 0x99999999u);

    CHECK(kr_state_rewind(c, 20));
    CHECK(c->r[7] == 2 && game_block[0] == 2 && host_block[0] == 1 && list_length == 5 && list[0] == 1);
    CHECK(kr_read32(c, 0x8C201000u) == 0x44444444u && kr_read32(c, 0x8C9FF000u) == 0x55555555u);
    CHECK(kr_read32(c, 0x8C300000u) == 0 && kr_read32(c, 0xA5001000u) == 0x66666666u);
    CHECK(kr_read32(c, 0xA0901000u) == 0x33333333u);
    CHECK(kr_state_kept() == 2);

    CHECK(kr_state_rewind(c, 10));
    CHECK(c->r[7] == 1 && game_block[0] == 1 && list_length == 3);
    CHECK(kr_read32(c, 0x8C201000u) == 0x11111111u && kr_read32(c, 0x8C9FF000u) == 0);
    CHECK(kr_read32(c, 0xA5001000u) == 0x22222222u && kr_read32(c, 0xA0901000u) == 0x33333333u);
    CHECK(kr_state_hash(c, KR_STATE_GAME) == game && kr_state_hash(c, KR_STATE_HOST) == host);
    CHECK(kr_state_rewind(c, 10));          /* again: still kept, still the same */
    CHECK(kr_state_hash(c, KR_STATE_GAME) == game);

    /* The ring keeps the newest four. */
    for (uint64_t id = 11; id <= 16; id++) {
        kr_write32(c, 0x8C400000u + (uint32_t)id * 0x1000u, (uint32_t)id);
        c->r[7] = (uint32_t)id;
        CHECK(kr_state_checkpoint(c, id));
    }
    CHECK(kr_state_kept() == 4 && kr_state_kept_id(0) == 13 && kr_state_kept_id(3) == 16);
    CHECK(!kr_state_rewind(c, 12));
    CHECK(kr_state_rewind(c, 13));
    CHECK(c->r[7] == 13 && kr_read32(c, 0x8C40D000u) == 13 && kr_read32(c, 0x8C40E000u) == 0);
    CHECK(kr_read32(c, 0x8C40B000u) == 11);

    /* A page written without its mark is found when checking, and still kept right. */
    kr_state_verify_pages(1);
    unsigned long before = kr_state_unmarked();
    kr_ram[0x00500000u] = 0x5A;             /* past the write functions */
    CHECK(kr_state_checkpoint(c, 20));
    CHECK(kr_state_unmarked() == before + 1u);
    kr_write8(c, 0x8C500000u, 0x6B);
    CHECK(kr_state_checkpoint(c, 21));
    CHECK(kr_state_unmarked() == before + 1u);
    CHECK(kr_state_rewind(c, 20) && kr_ram[0x00500000u] == 0x5A);
    CHECK(kr_state_rewind(c, 13) && kr_ram[0x00500000u] == 0);
    kr_state_verify_pages(0);

    /* Loading a snapshot drops what was kept; so does registering a part. */
    CHECK(kr_state_checkpoint(c, 14));
    CHECK(kr_state_load(c, start, start_size) && kr_state_kept() == 0);
    CHECK(kr_state_checkpoint(c, 1) && kr_state_kept() == 1);
    kr_state_block("test-host", host_block, sizeof host_block, KR_STATE_HOST);
    CHECK(kr_state_kept() == 0 && !kr_state_checkpoint(c, 2));
    CHECK(kr_state_ring(0));
    CHECK(kr_state_load(c, start, start_size));
    puts("Rewind checkpoints keep and give back every part");
}

/* A part that keeps itself its own way in a checkpoint: here a number whose every value is
 * written down once, so that a checkpoint only holds which one it was, and counts it. */
static uint32_t values[64], holds[64], value_count, value_now, kept_calls, saved_calls;
static void value_set(uint32_t v) { values[value_count] = v; value_now = value_count++; }
static size_t value_size(void *user) { (void)user; return 4; }
static void value_save(void *user, uint8_t *out) { (void)user; saved_calls++; memcpy(out, &values[value_now], 4); }
static int value_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    uint32_t v;
    if (size != 4) return 0;
    memcpy(&v, in, 4);
    if (apply) value_set(v);
    return 1;
}
static void value_keep(void *user, uint8_t *out) { (void)user; kept_calls++; memcpy(out, &value_now, 4); holds[value_now]++; }
static void value_back(void *user, const uint8_t *in) { (void)user; memcpy(&value_now, in, 4); CHECK(holds[value_now]); }
static void value_drop(void *user, const uint8_t *in) {
    (void)user;
    uint32_t at;
    memcpy(&at, in, 4);
    CHECK(holds[at]);
    holds[at]--;
}
static uint32_t held(void) {
    uint32_t n = 0;
    for (unsigned i = 0; i < 64; i++) n += holds[i];
    return n;
}

static void test_kept_parts(kr_ctx *c) {
    CHECK(kr_state_load(c, start, start_size));
    value_set(100);
    kr_state_part("test-value", &(kr_state_code){value_size, value_save, value_load, NULL}, KR_STATE_GAME);
    kr_state_part_keep("test-value", &(kr_state_keep){4, value_keep, value_back, value_drop});
    CHECK(kr_state_ring(3));
    uint64_t prints[8];
    for (uint32_t id = 1; id <= 5; id++) {          /* the oldest two go: what they held is let go of */
        value_set(100 + id);
        c->r[7] = id;
        prints[id] = kr_state_hash(c, KR_STATE_GAME);
        saved_calls = 0;
        CHECK(kr_state_checkpoint(c, id) && !saved_calls);      /* kept, not saved */
        CHECK(held() == (id < 3 ? id : 3));
    }
    CHECK(kept_calls == 5 && holds[value_now] == 1);
    value_set(999);
    CHECK(kr_state_rewind(c, 4) && values[value_now] == 104 && held() == 2);
    CHECK(kr_state_hash(c, KR_STATE_GAME) == prints[4]);
    CHECK(kr_state_rewind(c, 4) && held() == 2);
    CHECK(kr_state_rewind(c, 3) && values[value_now] == 103 && held() == 1);
    CHECK(kr_state_hash(c, KR_STATE_GAME) == prints[3]);
    CHECK(kr_state_checkpoint(c, 6) && held() == 2);

    /* A snapshot holds the part as it saves itself, and loading one lets every checkpoint go. */
    size_t size = kr_state_size();
    uint8_t *whole = malloc(size);
    CHECK(whole && kr_state_save(c, whole, size) == size);
    value_set(5);
    CHECK(kr_state_load(c, whole, size) && values[value_now] == 103 && !held());
    CHECK(kr_state_hash(c, KR_STATE_GAME) == prints[3]);
    free(whole);
    CHECK(kr_state_checkpoint(c, 7) && held() == 1);
    kr_state_block("test-host", host_block, sizeof host_block, KR_STATE_HOST);      /* so does registering */
    CHECK(!held());
    CHECK(kr_state_ring(2) && kr_state_checkpoint(c, 8) && held() == 1);
    CHECK(kr_state_ring(0) && !held());                                             /* and stopping */

    /* Registered again without it, the part is saved into checkpoints as any other. */
    kr_state_part("test-value", &(kr_state_code){value_size, value_save, value_load, NULL}, KR_STATE_GAME);
    kept_calls = saved_calls = 0;
    CHECK(kr_state_ring(2) && kr_state_checkpoint(c, 9) && saved_calls && !kept_calls);
    value_set(6);
    CHECK(kr_state_rewind(c, 9) && values[value_now] == 103);
    CHECK(kr_state_ring(0));
    puts("A part that keeps itself is told when a checkpoint goes");
}

typedef struct {
    uint64_t count;                         /* the safe point reached: rewound with the run */
    uint64_t seen;                          /* the furthest reached */
    uint64_t game[64], host[64];
    unsigned rewinds, again;
} ring_run_t;

static void ring_safe_point(kr_ctx *c, void *user) {
    ring_run_t *r = user;
    r->count++;
    CHECK(r->count < 64);
    uint64_t game = kr_state_hash(c, KR_STATE_GAME), host = kr_state_hash(c, KR_STATE_HOST);
    int first = r->count > r->seen;
    if (!first) {
        CHECK(r->game[r->count] == game && r->host[r->count] == host);
        r->again++;
    } else {
        r->game[r->count] = game;
        r->host[r->count] = host;
        r->seen = r->count;
    }
    CHECK(kr_state_checkpoint(c, r->count));
    if (first && (r->count == 4 || r->count == 9 || r->count == 10)) {
        uint64_t back = r->count == 9 ? 6 : 3;
        CHECK(kr_state_rewind(c, r->count - back));
        r->count -= back;
        r->rewinds++;
    }
}

static void test_ring_run(kr_ctx *c) {
    begin(c);                               /* with safe points too, so that it ends the same way */
    c->r[1] = 400000;
    game_block[1] = 0;
    list_length = 3;
    kr_safe_points(record, NULL);
    kr_call(c, WRITER);
    kr_safe_points(NULL, NULL);
    uint64_t cycles = kr_cycles;
    uint32_t r2 = c->r[2], ram = kr_read32(c, 0x8C200000u + (r2 & 0x003FFFFCu));
    uint64_t game = kr_state_hash(c, KR_STATE_GAME);

    begin(c);
    c->r[1] = 400000;
    game_block[1] = 0;
    list_length = 3;
    CHECK(kr_state_ring(8));
    kr_state_verify_pages(1);
    unsigned long before = kr_state_unmarked();
    ring_run_t r = {0};
    kr_safe_points(ring_safe_point, &r);
    kr_call(c, WRITER);
    kr_safe_points(NULL, NULL);
    kr_state_verify_pages(0);
    CHECK(kr_state_ring(0));
    CHECK(r.rewinds == 3 && r.again == 12);
    CHECK(kr_state_unmarked() == before);   /* every store went through a marking path */
    CHECK(c->r[0] == 400000 && c->r[2] == r2 && kr_cycles == cycles && c->r[3] == 1);
    CHECK(kr_read32(c, 0x8C200000u + (r2 & 0x003FFFFCu)) == ram && kr_state_hash(c, KR_STATE_GAME) == game);
    puts("A run rewound through checkpoints goes on as it went");
}

static void test_fpscr_rounding(kr_ctx *c) {
    /* Verify host FPU rounding mode is restored alongside FPSCR.RM on both load and rewind. */
    CHECK(kr_state_load(c, start, start_size));
    kr_set_fpscr(c, 0x00040001u);            /* RM=1: FE_TOWARDZERO */
    CHECK(fegetround() == FE_TOWARDZERO);
    size_t sz = kr_state_size();
    uint8_t *snap = malloc(sz);
    CHECK(snap && kr_state_save(c, snap, sz) == sz);
    CHECK(kr_state_ring(4));
    CHECK(kr_state_checkpoint(c, 1));

    kr_set_fpscr(c, 0x00040000u);            /* RM=0: FE_TONEAREST */
    CHECK(fegetround() == FE_TONEAREST);
    CHECK(kr_state_checkpoint(c, 2));
    CHECK(kr_state_rewind(c, 1));
    CHECK((c->fpscr & KR_FPSCR_RM) == 1u && fegetround() == FE_TOWARDZERO);

    kr_set_fpscr(c, 0x00040000u);
    CHECK(fegetround() == FE_TONEAREST);
    CHECK(kr_state_load(c, snap, sz));
    CHECK((c->fpscr & KR_FPSCR_RM) == 1u && fegetround() == FE_TOWARDZERO);
    CHECK(kr_state_ring(0));
    free(snap);
}

int main(void) {
    kr_runtime_init();
    kr_state_block("test-game", game_block, sizeof game_block, KR_STATE_GAME);
    kr_state_block("test-host", host_block, sizeof host_block, KR_STATE_HOST);
    kr_state_part("test-list", &(kr_state_code){list_size, list_save, list_load, NULL}, KR_STATE_GAME);

    static kr_ctx ctx;
    kr_ctx *c = &ctx;
    test_parts(c);

    /* The machine every run starts from. */
    c->r[15] = 0x8CFF0000u;
    c->resume = SPIN_BODY;
    start_size = kr_state_size();
    start = malloc(start_size);
    CHECK(start && kr_state_save(c, start, start_size) == start_size);

    test_invisible(c);
    test_rewind(c);
    test_nested(c);
    test_entries(c);
    test_interrupts(c);
    test_checkpoints(c);
    test_ring_run(c);
    test_fpscr_rounding(c);
    test_kept_parts(c);                     /* last: it registers another part */
    free(start);
    puts("Save state tests passed");
    return 0;
}
