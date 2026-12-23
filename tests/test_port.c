/* A routine in C in the place of a generated one (kr_port.h), without a game or disc.
 * Link with runtime/src/kr_{core,dev,bios,disc,aica,mixer,maple,state}.c and -lm.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_port.h"
#include "kr/kr_state.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>

#define HANDLER   0x8C100020u
#define OTHER     0x8C100100u            /* where another of the game's tasks goes on */
#define GENERATED 0x8C100200u            /* a generated routine that calls the next one */
#define RETURNED  (GENERATED + 8u)
#define INNER     0x8C100300u
#define INSIDE    (INNER + 4u)
#define FINISH    0x8C100400u            /* where the program goes on after a call that has unwound */
#define IML2NRM   0x005F6910u
#define ISTNRM    0x005F6900u
void kr_holly_raise(uint32_t bit);
void kr_runtime_init(void);

static enum { NOTHING, AT_THE_ENTRY, IN_THE_LOOP } when;
static int wakes_other, handled, others_turns, recompiled, safe_points;
static kr_ctx asleep;

static void interrupt(kr_ctx *c) {
    kr_write32(c, IML2NRM, 1u << 3);
    kr_holly_raise(3);
}

/* The game's interrupt handler. It leaves everything as it was, or lets another task run first. */
static void handler(kr_ctx *c) {
    handled++;
    kr_write32(c, ISTNRM, 1u << 3);
    if (wakes_other) {
        asleep = *c;
        for (unsigned i = 0; i < 8; i++) c->rbank[i] = 0xDEAD0000u + i;     /* an interrupt changes banks */
        for (unsigned i = 8; i < 16; i++) c->r[i] = 0xDEAD0000u + i;
        for (unsigned i = 0; i < 16; i++) c->fr[i] = 0xDEAD0000u + i;
        c->spc = OTHER;
    }
    kr_rte(c);
}

static void other(kr_ctx *c) {
    assert(c->resume == OTHER && c->r[4] == 0xDEAD0004u);
    c->resume = 0;
    others_turns++;
    uint32_t back = asleep.spc;
    *c = asleep;
    c->spc = back;
    kr_rte(c);
}

/* ---- the routine in C: adds up r4 words from r5 on, and notes the sum behind them --------------- */

void f_8c200000(kr_ctx *c) {
    recompiled++;
    c->r[0] = 7;
}

static uint32_t add_up(kr_ctx *c, uint32_t count, uint32_t words) {
    ENTER(0x8c200000u);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (i) SPEND(10);
        sum += VIEW(uint32_t, words)[i];
        if (i == 1 && when == IN_THE_LOOP) interrupt(c);
    }
    *EDIT(uint32_t, words + 4u * count) = sum;
    return sum;
}
PORT(8c200000) { c->r[0] = add_up(c, c->r[4], c->r[5]); }

/* ---- a routine in C that calls a generated one, which is interrupted two calls down -------------- */

static void generated(kr_ctx *c) {
    uint32_t pc = c->resume;
    c->resume = 0;
    if (pc == RETURNED) goto returned;
    assert(!pc);
    KR_ENTER(GENERATED);
    c->r[15] -= 4;
    kr_write32(c, c->r[15], c->pr);
    c->pr = RETURNED;
    kr_call(c, INNER);
    if (c->resume) return;
returned:
    c->r[0] += 100;
    c->pr = kr_read32(c, c->r[15]);
    c->r[15] += 4;
}

static void inner(kr_ctx *c) {
    uint32_t pc = c->resume;
    c->resume = 0;
    if (pc == INSIDE) goto inside;
    assert(!pc);
    KR_ENTER(INNER);
    if (when == IN_THE_LOOP) interrupt(c);
    KR_POLL_AT(2, INSIDE);
inside:
    c->r[0]++;
    c->macl = c->mach = 0xDEADu;                            /* it multiplies, and nobody looks at that */
}

void f_8c200100(kr_ctx *c) { (void)c; assert(0); }
PORT(8c200100) {
    ENTER(0x8c200100u);
    FRAME(24);                                              /* given back when it returns */
    uint32_t stack = c->r[15], words = 0;
    assert(stack == 0x8CFF0000u - 24u && IN_FRAME(8) == stack + 8u);
    *EDIT(uint32_t, IN_FRAME(8)) = 0;
    c->r[0] = *VIEW(uint32_t, IN_FRAME(8));
    ON_STACK(12) {
        assert(c->r[15] == stack - 12u);
        words++;
        CALL(GENERATED);
    }
    assert(c->r[0] == 101 && words == 1 && c->r[15] == stack && !c->resume);
    CALL(0x8C200000u);                                      /* and one in C the same way */
}

static void finish(kr_ctx *c) { c->pr = 0; }

const kr_fn_entry kr_fn_table[] = {
    {HANDLER, handler}, {GENERATED, generated}, {INNER, inner}, {FINISH, finish}, {0x8C200000u, port_8c200000},
    {0x8C200100u, port_8c200100}
};
const uint32_t kr_fn_count = sizeof kr_fn_table / sizeof kr_fn_table[0];
const kr_fn_entry kr_continuation_table[] = {{OTHER, other}, {RETURNED, generated}, {INSIDE, inner}};
const uint32_t kr_continuation_count = sizeof kr_continuation_table / sizeof kr_continuation_table[0];

/* ---- the cases ------------------------------------------------------------------------------------- */

static void on_safe_point(kr_ctx *c, void *user) {
    (void)c;
    (void)user;
    safe_points++;
}

/* Calls a routine with three words to add up. Returns the cycles it took. */
static uint64_t run(uint32_t routine, uint32_t *result) {
    kr_ctx c = {0};
    c.r[4] = 3;
    c.r[5] = 0x8C300FF8u;                                   /* the sum lands on the next page */
    c.r[8] = 0x1234u;
    c.r[15] = 0x8CFF0000u;
    c.macl = 5;
    c.mach = 6;
    c.pr = FINISH;
    c.vbr = HANDLER - 0x600u;
    for (uint32_t i = 0; i < 3; i++) kr_write32(&c, c.r[5] + 4u * i, 1u << i);
    kr_next_event = kr_cycles + 1000000u;
    if (when == AT_THE_ENTRY) interrupt(&c);
    uint64_t start = kr_cycles;
    kr_call(&c, routine);
    assert(!c.resume && !kr_port_depth && c.r[8] == 0x1234u && c.r[15] == 0x8CFF0000u);
    assert(c.pr == (routine == INNER ? 0 : FINISH));        /* from C nothing unwinds */
    assert(routine == INNER || (c.macl == 5 && c.mach == 6));
    *result = c.r[0];
    return kr_cycles - start;
}

int main(void) {
    kr_runtime_init();
    uint32_t sum;

    /* Its time: entering, and two jumps back. */
    memset(kr_ram_pages, 0, sizeof kr_ram_pages);
    assert(run(0x8C200000u, &sum) == 24 + 2 * 10 && sum == 7 && !handled);
    assert(*VIEW(uint32_t, 0x8C301004u) == 7 && kr_ram_pages[0x301] && kr_ram_pages[0x300]);

    /* An interrupt on the way takes nothing. As the routine is entered it is entered again, as generated code is. */
    when = IN_THE_LOOP;
    assert(run(0x8C200000u, &sum) == 44 && sum == 7 && handled == 1);
    when = AT_THE_ENTRY;
    assert(run(0x8C200000u, &sum) == 44 + 24 && sum == 7 && handled == 2);

    /* Another task may run before it goes on. */
    wakes_other = 1;
    assert(run(0x8C200000u, &sum) == 44 + 24 && sum == 7 && others_turns == 1);
    when = IN_THE_LOOP;
    assert(run(0x8C200000u, &sum) == 44 && sum == 7 && others_turns == 2);

    /* From C into generated code that unwinds, and on to C. */
    handled = others_turns = 0;
    assert(run(0x8C200100u, &sum) == 24 + 24 + 24 + 2 + 44 && sum == 7 && handled == 2 && others_turns == 2);
    wakes_other = 0;
    when = NOTHING;
    assert(run(0x8C200100u, &sum) == 24 + 24 + 24 + 2 + 44 && handled == 2);

    /* Switched off, the recompiled one runs. */
    kr_port_off = 1;
    assert(run(0x8C200000u, &sum) == 0 && sum == 7 && recompiled == 1);
    kr_port_off = 0;

    /* No frame ends inside it: that waits for generated code, here for the next routine's first poll. */
    kr_safe_points(on_safe_point, NULL);
    when = IN_THE_LOOP;
    kr_safe_point_due = 1;
    run(0x8C200000u, &sum);
    assert(!safe_points && kr_safe_point_due);
    run(INNER, &sum);
    assert(safe_points == 1 && !kr_safe_point_due);
    kr_safe_points(NULL, NULL);

    /* What may be written is marked, on every page it touches. */
    memset(kr_ram_pages, 0, sizeof kr_ram_pages);
    typedef struct { uint8_t bytes[8194]; } large;
    (void)VIEW(large, 0x8C400FFFu);
    for (unsigned i = 0; i < 4096; i++) assert(!kr_ram_pages[i]);
    assert((uint8_t *)EDIT(large, 0x8C400FFFu) == kr_ram + 0x400FFFu);
    for (unsigned i = 0; i < 4096; i++) assert(kr_ram_pages[i] == (i >= 0x400 && i <= 0x403));

    /* A store queue goes where the SH-4 would send it, here to main memory. */
    kr_ctx queues = {0}, *c = &queues;
    kr_write32(c, 0xFF00003Cu, 0x0Cu);
    typedef struct { uint32_t words[8]; } block;
    *QUEUE(block, 0xE0002020u) = (block){{1, 2, 3, 4, 5, 6, 7, 8}};
    assert(queues.sq[8] == 1 && queues.sq[15] == 8 && !queues.sq[7]);
    SEND(0xE0002020u);
    assert(VIEW(block, 0x8C002020u)->words[7] == 8);

    assert(kr_port_revision() == 0);
    kr_port_register(5);
    assert(kr_port_revision() == 5);
    puts("Port tests passed");
    return 0;
}
