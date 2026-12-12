/* Exercise kr_call with synthetic generated functions, without a game or disc.
 * Link with runtime/src/kr_{core,dev,bios,disc,aica,maple}.c and -lm.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#include <assert.h>
#include <stdio.h>

#define CALLER  0x8C100000u
#define HANDLER 0x8C100020u
#define LOOP    0x8C100040u
#define INSIDE  (LOOP + 2u)
#define FINISH  0x8C100060u
#define P2      0x20000000u
#define POLL    0x8C100080u
#define ISTNRM  0x005F6900u
#define IML2NRM 0x005F6910u
void kr_holly_raise(uint32_t bit);
void kr_runtime_init(void);

static void caller(kr_ctx *c) {
    kr_call(c, HANDLER);
    /* The nested kr_call must unwind here before the trampoline resumes. */
    assert(c->resume == c->spc);
    assert(c->r[0] == 0);
    c->r[1] = 1;
}

static void handler(kr_ctx *c) {
    if (c->vbr) {
        assert(c->spc == INSIDE && c->sgr == c->r[15]);
        kr_write32(c, ISTNRM, 1u << 3);
    }
    kr_rte(c);
}

static void poll(kr_ctx *c) {
    kr_write32(c, IML2NRM, 1u << 3);
    kr_holly_raise(3);
    /* An MMIO read has no resume label. Deliver at the next loop poll. */
    assert(kr_read32(c, ISTNRM) == (1u << 3));
    assert(!c->resume && !c->spc);
    c->r[1] = 1;
    KR_POLL_AT(2, INSIDE);
    assert(0 && "pending interrupt must unwind the loop");
}

static void loop(kr_ctx *c) {
    /* The generated switch precedes KR_ENTER, even for a loop back to entry. */
    uint32_t pc = c->resume;
    c->resume = 0;
    switch (pc) {
    case LOOP:   goto first;
    case INSIDE: goto second;
    default:     assert(pc == 0);
    }
    KR_ENTER(LOOP);
first:
    c->r[0]++;
second:
    c->r[0]++;
}

static void finish(kr_ctx *c) {
    /* A resumed rts with no native caller continues at guest PR. */
    assert(c->resume == 0);
    assert(c->r[1] == 1);
    c->r[2]++;
    c->pr = 0;
}

const kr_fn_entry kr_fn_table[] = {
    {CALLER, caller}, {HANDLER, handler}, {LOOP, loop}, {FINISH, finish}, {POLL, poll}
};
const uint32_t kr_fn_count = sizeof kr_fn_table / sizeof kr_fn_table[0];
const kr_fn_entry kr_continuation_table[] = {{LOOP, loop}, {INSIDE, loop}};
const uint32_t kr_continuation_count = sizeof kr_continuation_table / sizeof kr_continuation_table[0];

static void check_resume(uint32_t pc, uint32_t steps) {
    kr_ctx c = {0};
    c.spc = pc;
    c.pr = FINISH;
    kr_cycles = 0;
    kr_call(&c, CALLER);
    assert(kr_cycles == 0);
    assert(c.r[0] == steps && c.r[2] == 1);
    assert(c.resume == 0 && c.pr == 0);
}

int main(void) {
    kr_next_event = UINT64_MAX;
    check_resume(INSIDE | P2, 1);
    check_resume(LOOP, 2);
    check_resume(LOOP | P2, 2);

    /* An ordinary call to the same address still enters and returns normally. */
    kr_ctx c = {0};
    c.pr = FINISH;
    kr_call(&c, LOOP | P2);
    assert(kr_cycles == KR_CYCLES_PER_CALL);
    assert(c.r[0] == 2 && c.r[2] == 0);
    assert(c.resume == 0 && c.pr == FINISH);
    kr_runtime_init();
    kr_ctx irq = {0};
    irq.pr = FINISH;
    irq.r[15] = 0x8CFF0000u;
    irq.vbr = HANDLER - 0x600u;
    kr_call(&irq, POLL);
    assert(irq.r[0] == 1 && irq.r[2] == 1 && !irq.resume);
    assert(kr_read32(&irq, ISTNRM) == 0);
    puts("Continuation dispatch tests passed");
    return 0;
}
