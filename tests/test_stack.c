/* A game on a stack of its own, with routines in C that wait while frames go by (kr_stack.c,
 * docs/state.md#c-that-waits), without a game or disc.
 * Link with runtime/src/kr_{core,dev,bios,disc,aica,mixer,maple,state,stack}.c and -lm.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_lib.h"
#include "kr/kr_port.h"
#include "kr/kr_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

void kr_runtime_init(void);

#define HANDLER   0x8C100020u
#define GAME      0x8C100100u               /* generated, the outermost: calls WAITS and waits a frame itself, ROUNDS times */
#define GAME_BACK 0x8C100110u
#define GAME_LOOP 0x8C100120u
#define GAME_WAIT 0x8C100130u
#define BETWEEN   0x8C100200u               /* generated, called from C: waits, and calls INSIDE */
#define BETWEEN_WAIT 0x8C100210u
#define BETWEEN_BACK 0x8C100220u
#define OTHER     0x8C100300u               /* another of the game's tasks */
#define OTHER_ON  0x8C100310u
#define NATIVE    0x8C100400u               /* a replacement of a library's function that calls one of the game's */
#define LOOK      0x8C100480u
#define UNTIL     0x8C1004C0u               /* generated: only waits, for r4 frames, with r5 cycles a turn, all at once if r6 */
#define UNTIL_TURN 0x8C1004D0u
#define FINISH    0x8C100500u
#define TURNS     0x8C100600u               /* a main loop: calls WAITS and then BETWEEN, ROUNDS times. Generated, */
#define TURNS_TOP  0x8C100610u              /* where a turn begins, */
#define TURNS_BACK 0x8C100620u              /* and what follows each call */
#define TURNS_ON   0x8C100630u
#define C_TURNS   0x8C200500u               /* and in C */
#define C_LOOP    0x8C200600u               /* in C, for as long as the run lasts: calls WAITS, ROUNDS times */
#define C_AROUND  0x8C200700u               /* in C: calls C_LOOP */
#define WAITS     0x8C200000u               /* in C */
#define INSIDE    0x8C200100u               /* in C */
#define ASKS      0x8C200200u               /* in C: waits with interrupts off */
#define C_UNTIL   0x8C200400u               /* in C: as UNTIL */

#define FRAMES    0x8C300000u               /* counted by HANDLER */
#define AWAKE     0x8C300004u               /* OTHER is */
#define RESULTS   0x8C300010u
#define OTHERS    0x8C300100u
#define NOTES     0x8C310000u               /* a page for every two rounds, which C writes to all the time through one pointer */
#define LOOPS     0x8C320000u               /* and two that C_LOOP writes to in turn, a round each, although INSIDE asks for them too */
#define AROUND    0x8C322000u               /* and C_AROUND's */
#define ISTNRM    0x005F6900u
#define IML2NRM   0x005F6910u
#define ROUNDS    6u

static uint32_t frames_seen(void) { return *VIEW(uint32_t, FRAMES); }

/* ---- the game's interrupts, and its other task ------------------------------------------------------ */

static kr_ctx asleep;                       /* a part of the state, as a game's own memory would be */
static int in_handler;                      /* not one: no safe point may be in there */

/* In C, and longer than a scan line: something is due in the middle of it */
static void take_long(kr_ctx *c) {
    ENTER(0x8c200320u);
    for (unsigned i = 0; i < 40; i++) SPEND(KR_FRAME_CYCLES / 525u / 10u);
}

void f_8c200300(kr_ctx *c) { (void)c; CHECK(0); }
PORT(8c200300) { take_long(c); }

static void handler(kr_ctx *c) {
    kr_write32(c, ISTNRM, 1u << 3);
    uint32_t frames = kr_read32(c, FRAMES) + 1u;
    kr_write32(c, FRAMES, frames);
    if (frames % 7u == 0) {
        in_handler = 1;
        uint32_t pr = c->pr;
        port_8c200300(c);
        CHECK(!c->resume);
        c->pr = pr;
        in_handler = 0;
    }
    if (frames % 5u == 0 && !kr_read32(c, AWAKE)) {
        kr_write32(c, AWAKE, 1);
        asleep = *c;
        for (unsigned i = 0; i < 8; i++) c->rbank[i] = 0xDEAD0000u + i;     /* an interrupt changes banks */
        for (unsigned i = 8; i < 15; i++) c->r[i] = 0xDEAD0000u + i;
        for (unsigned i = 0; i < 16; i++) c->fr[i] = 0xDEAD0000u + i;
        c->spc = OTHER;
    }
    kr_rte(c);
}

/* Works until the frame after the next, whatever it has interrupted, and gives the CPU back. */
static void other(kr_ctx *c) {
    uint32_t pc = c->resume;
    c->resume = 0;
    if (pc == OTHER_ON) goto on;
    CHECK(pc == OTHER);
    c->r[8] = kr_read32(c, FRAMES) + 2u;
    c->r[9] = 0;
on:
    if (kr_read32(c, FRAMES) < c->r[8]) {
        c->r[9] = c->r[9] * 17u + 1u;
        KR_POLL_AT(300, OTHER_ON);
        goto on;
    }
    kr_write32(c, OTHERS, kr_read32(c, OTHERS) * 33u + c->r[9]);
    kr_write32(c, AWAKE, 0);
    uint32_t back = asleep.spc;
    *c = asleep;
    c->spc = back;
    kr_rte(c);
}

/* ---- in C: what they work out is on the host's stack and nowhere else until they return -------------- */

struct kept { uint32_t mixed[40]; double sum; float share; uint32_t *notes; };

static uint32_t come_to(const struct kept *k, uint32_t result) {
    for (unsigned i = 0; i < 40; i++) result = result * 33u + k->mixed[i];
    return result ^ (uint32_t)(int64_t)k->sum;
}

static uint32_t wait_for(kr_ctx *c, struct kept *k, uint32_t frames, unsigned cycles) {
    uint32_t until = frames_seen() + frames, turns = 0;
    double sum = k->sum;
    float share = k->share;
    while (frames_seen() < until) {
        k->mixed[turns % 40u] += (uint32_t)kr_cycles ^ turns;
        sum = sum * 1.0000001 + share;
        share = 3.0f - share;
        turns++;
        SPEND(cycles);
        if (k->notes) k->notes[turns % 8u] += turns;
    }
    k->sum = sum;
    k->share = share;
    return turns;
}

static uint32_t inside(kr_ctx *c, uint32_t frames, uint32_t seed) {
    ENTER(0x8c200100u);
    if (kr_port_outermost == C_AROUND) ++*EDIT(uint32_t, c->r[12] + 0x800u);
    struct kept k = {.sum = seed % 1000u + 0.5, .share = 0.25f};
    uint32_t turns = wait_for(c, &k, frames, 500);
    return come_to(&k, turns);
}

static uint32_t waits(kr_ctx *c, uint32_t frames, uint32_t seed) {
    ENTER(0x8c200000u);
    struct kept k = {.sum = seed + 0.25, .share = 1.5f, .notes = EDIT(uint32_t, NOTES + (seed / 2002u << 12))};
    for (unsigned i = 0; i < 40; i++) k.mixed[i] = seed * 2654435761u + i;
    uint32_t turns = wait_for(c, &k, frames, 400);
    c->r[4] = 1u + frames % 2u;
    c->r[5] = k.mixed[turns % 40u];
    CALL(BETWEEN);
    turns += c->r[0];
    turns += inside(c, seed % 2u, turns);
    return come_to(&k, turns);
}

/* Asks the hardware whether a frame has ended, so nothing interrupts it. Mostly it is entering a routine when one does. */
static uint32_t vblank_bits(kr_ctx *c) {
    ENTER(0x8c200220u);
    return kr_read32(c, ISTNRM) & 1u << 3;
}

static uint32_t asks(kr_ctx *c, uint32_t frames) {
    ENTER(0x8c200200u);
    uint32_t turns = 0, mixed = 0;
    while (frames) {
        if (vblank_bits(c)) {
            kr_write32(c, ISTNRM, 1u << 3);
            mixed = mixed * 33u + turns;
            frames--;
        }
        turns++;
        SPEND(5);
    }
    return mixed;
}

void f_8c200000(kr_ctx *c) { (void)c; CHECK(0); }
void f_8c200100(kr_ctx *c) { (void)c; CHECK(0); }
void f_8c200200(kr_ctx *c) { (void)c; CHECK(0); }
PORT(8c200200) { c->r[0] = asks(c, c->r[4]); }
PORT(8c200000) { c->r[0] = waits(c, c->r[4], c->r[5]); }
PORT(8c200100) { c->r[0] = inside(c, c->r[4], c->r[5]); }

/* ---- generated code ------------------------------------------------------------------------------------ */

static void between(kr_ctx *c) {
    uint32_t pc = c->resume;
    c->resume = 0;
    switch (pc) {
    case 0: break;
    case BETWEEN_WAIT: goto wait;
    case BETWEEN_BACK: goto back;
    default: kr_bad_jump(c, BETWEEN, pc); return;
    }
    KR_ENTER(BETWEEN);
    c->r[15] -= 8;
    kr_write32(c, c->r[15], c->pr);
    kr_write32(c, c->r[15] + 4u, c->r[8]);
    c->r[8] = kr_read32(c, FRAMES) + c->r[4];
    c->r[1] = 0;
wait:
    if (kr_read32(c, FRAMES) < c->r[8]) {
        c->r[1] = c->r[1] * 5u + 3u;
        KR_POLL_AT(700, BETWEEN_WAIT);
        goto wait;
    }
    c->r[8] = c->r[1];
    c->pr = BETWEEN_BACK;
    kr_call(c, INSIDE);                     /* through a pointer: one more kr_call is open in there */
    if (c->resume) return;
    if (c->pr != BETWEEN_BACK) { c->resume = c->pr; return; }
back:
    c->r[0] ^= c->r[8];
    c->r[8] = kr_read32(c, c->r[15] + 4u);
    c->pr = kr_read32(c, c->r[15]);
    c->r[15] += 8;
}

static void game(kr_ctx *c) {
    uint32_t pc = c->resume;
    c->resume = 0;
    switch (pc) {
    case 0: break;
    case GAME_BACK: goto back;
    case GAME_LOOP: goto loop;
    case GAME_WAIT: goto wait;
    default: kr_bad_jump(c, GAME, pc); return;
    }
    KR_ENTER(GAME);
    c->r[14] = c->pr;
    c->r[8] = 0;
loop:
    c->r[4] = 2u + c->r[8] % 3u;
    c->r[5] = c->r[8] * 1001u;
    c->pr = GAME_BACK;
    if (c->r[8] % 2u) kr_call(c, WAITS);    /* through a pointer, or not */
    else port_8c200000(c);
    if (c->resume) return;
    if (c->pr != GAME_BACK) { c->resume = c->pr; return; }
back:
    kr_write32(c, RESULTS + 4u * c->r[8], c->r[0]);
    c->r[9] = kr_read32(c, FRAMES) + 1u;
wait:
    if (kr_read32(c, FRAMES) < c->r[9]) {
        KR_POLL_AT(900, GAME_WAIT);
        goto wait;
    }
    if (++c->r[8] < ROUNDS) {
        KR_POLL_AT(30, GAME_LOOP);
        goto loop;
    }
    c->pr = c->r[14];
}

static void until(kr_ctx *c) {
    uint32_t pc = c->resume;
    c->resume = 0;
    if (pc == UNTIL_TURN) goto turn;
    CHECK(!pc);
    KR_ENTER(UNTIL);
turn:
    if (kr_read32(c, FRAMES) >= c->r[4]) return;
    if (c->r[6]) KR_IDLE_AT(kr_is_ram(FRAMES), c->r[5], UNTIL_TURN);
    else KR_POLL_AT(c->r[5], UNTIL_TURN);
    goto turn;
}

void f_8c200400(kr_ctx *c) { (void)c; CHECK(0); }
PORT(8c200400) {
    ENTER(0x8c200400u);
    uint32_t frames = c->r[4], cycles = c->r[5], at_once = c->r[6];
    while (frames_seen() < frames) {
        if (at_once) IDLE(cycles);
        else SPEND(cycles);
    }
}

/* The main loop has its counter in r8 and where the results go in r9, and what those were on its stack. */
static void turns(kr_ctx *c) {
    uint32_t pc = c->resume;
    c->resume = 0;
    switch (pc) {
    case 0: break;
    case TURNS_TOP: goto top;
    case TURNS_BACK: goto back;
    case TURNS_ON: goto on;
    default: kr_bad_jump(c, TURNS, pc); return;
    }
    KR_ENTER(TURNS);
    c->r[15] -= 12;
    kr_write32(c, c->r[15], c->pr);
    kr_write32(c, c->r[15] + 4u, c->r[8]);
    kr_write32(c, c->r[15] + 8u, c->r[9]);
    c->r[8] = 0;
    c->r[9] = RESULTS;
top:
    c->r[4] = 1u + c->r[8] % 3u;
    c->r[5] = c->r[8] * 1001u;
    c->pr = TURNS_BACK;
    kr_call(c, WAITS);
    if (c->resume) return;
    if (c->pr != TURNS_BACK) { c->resume = c->pr; return; }
back:
    kr_write32(c, c->r[9] + 4u * c->r[8], c->r[0]);
    c->r[4] = 2;
    c->r[5] = c->r[8];
    c->pr = TURNS_ON;
    kr_call(c, BETWEEN);
    if (c->resume) return;
    if (c->pr != TURNS_ON) { c->resume = c->pr; return; }
on:
    c->r[0] ^= kr_read32(c, c->r[9] + 4u * c->r[8]);
    kr_write32(c, c->r[9] + 4u * c->r[8], c->r[0]);
    if (++c->r[8] < ROUNDS) {
        KR_POLL_AT(30, TURNS_TOP);
        goto top;
    }
    c->pr = kr_read32(c, c->r[15]);
    c->r[8] = kr_read32(c, c->r[15] + 4u);
    c->r[9] = kr_read32(c, c->r[15] + 8u);
    c->r[15] += 12;
}

/* In C it is not needed at two places in every turn, and says so. */
void f_8c200500(kr_ctx *c) { (void)c; CHECK(0); }
PORT(8c200500) {
    ENTER(0x8c200500u);
    FRAME(12);
    uint32_t before[] = {c->pr, c->r[8], c->r[9]};
    memcpy(kr_port_edit(c->r[15], 12), before, 12);
    c->r[9] = RESULTS;
    for (uint32_t i = 0; i < ROUNDS; i++) {
        if (i) SPEND(30);
        c->r[8] = i;
        CAN_SAVE(TURNS_TOP);
        c->r[4] = 1u + i % 3u;
        c->r[5] = i * 1001u;
        c->pr = TURNS_BACK;
        *EDIT(uint32_t, RESULTS + 4u * i) = c->r[0] = waits(c, 1u + i % 3u, i * 1001u);
        c->r[4] = 2;
        c->r[5] = i;
        CALL_FROM(BETWEEN, TURNS_ON);
        CHECK(c->pr == TURNS_ON);
        *EDIT(uint32_t, RESULTS + 4u * i) ^= c->r[0];
    }
    c->r[0] = *VIEW(uint32_t, RESULTS + 4u * (ROUNDS - 1u));
    c->r[8] = before[1];
    c->r[9] = before[2];
}

void f_8c200600(kr_ctx *c) { (void)c; CHECK(0); }
PORT(8c200600) {
    ENTER(0x8c200600u);
    for (uint32_t i = 0; i < ROUNDS; i++) {
        if (i) SPEND(30);
        LET_GO();
        c->r[12] = LOOPS + (i % 2u << 12);
        uint32_t *came_to = kr_port_edit(c->r[12], 4u * ROUNDS);
        c->r[4] = 1u + i % 3u;
        c->r[5] = i * 1001u;
        CALL(WAITS);
        for (uint32_t until = frames_seen() + 1u; frames_seen() < until;) SPEND(300);
        came_to[i] = c->r[0];
    }
}

void f_8c200700(kr_ctx *c) { (void)c; CHECK(0); }
PORT(8c200700) {
    ENTER(0x8c200700u);
    uint32_t *after = EDIT(uint32_t, AROUND);
    CALL(C_LOOP);
    for (uint32_t until = frames_seen() + 1u; frames_seen() < until;) SPEND(300);
    *after = c->r[0];
}

static void native(kr_ctx *c) { c->r[0] = kr_lib_call(c, INSIDE, 3, 7, 0, 0); }
static void finish(kr_ctx *c) { c->pr = 0; }

/* Where things are on the host's stacks */
static uintptr_t here(void) {
    volatile char at = 0;
    return (uintptr_t)&at + (uintptr_t)at;
}

static uintptr_t in_game, on_errand;

static void errand(void *arg) {
    on_errand = here();
    ++*(int *)arg;
}

static void look(kr_ctx *c) {
    int asked = 0;
    in_game = here();
    kr_on_host_stack(errand, &asked);
    kr_on_host_stack(errand, &asked);
    CHECK(asked == 2);
    c->r[0]++;
}

const kr_fn_entry kr_fn_table[] = {
    {HANDLER, handler}, {GAME, game}, {BETWEEN, between}, {NATIVE, native}, {LOOK, look}, {UNTIL, until},
    {FINISH, finish}, {TURNS, turns},
    {WAITS, port_8c200000}, {INSIDE, port_8c200100}, {ASKS, port_8c200200}, {C_UNTIL, port_8c200400}, {C_TURNS, port_8c200500},
    {C_LOOP, port_8c200600}, {C_AROUND, port_8c200700}
};
const uint32_t kr_fn_count = sizeof kr_fn_table / sizeof kr_fn_table[0];
const kr_fn_entry kr_continuation_table[] = {
    {GAME_BACK, game}, {GAME_LOOP, game}, {GAME_WAIT, game}, {BETWEEN_WAIT, between}, {BETWEEN_BACK, between},
    {OTHER, other}, {OTHER_ON, other}, {UNTIL_TURN, until}, {TURNS_TOP, turns}, {TURNS_BACK, turns}, {TURNS_ON, turns}
};
const uint32_t kr_continuation_count = sizeof kr_continuation_table / sizeof kr_continuation_table[0];

/* ---- a run and what it comes to ------------------------------------------------------------------------ */

#define MOST 128u
static uint8_t *start;                      /* the machine before every run */
static size_t start_size;

static void begin(kr_ctx *c) {
    CHECK(kr_state_load(c, start, start_size));
    c->resume = 0;
    c->pr = FINISH;
    c->r[15] = 0x8CFF0000u;
    c->vbr = HANDLER - 0x600u;
    kr_write32(c, IML2NRM, 1u << 3);
}

typedef struct { uint64_t cycles, game; uint32_t results[ROUNDS], others; } outcome;

static void come_out(const kr_ctx *c, outcome *o) {
    CHECK(!c->resume && !kr_port_depth && !kr_port_waits && !kr_call_depth && kr_call_here == 1);
    memset(o, 0, sizeof *o);
    o->cycles = kr_cycles;
    o->game = kr_state_hash(c, KR_STATE_GAME);
    memcpy(o->results, VIEW(uint32_t, RESULTS), sizeof o->results);
    o->others = *VIEW(uint32_t, OTHERS);
}

static void run_turns(kr_ctx *c, uint32_t address, outcome *o) {
    kr_run(c, address);
    if (c->pr == FINISH) finish(c);         /* where generated code goes that has been unwound */
    come_out(c, o);
}

static struct {
    unsigned at, seen;                      /* the safe point the run is at, and the furthest it has been */
    uint64_t game[MOST], host[MOST];
    unsigned depth[MOST], calls[MOST], waiting[MOST];
    uint32_t resume[MOST];
    unsigned again;
} was;

/* Every safe point, and the same again whenever one is gone through once more */
static void record(kr_ctx *c) {
    CHECK(++was.at < MOST && !in_handler);
    uint64_t game_now = kr_state_hash(c, KR_STATE_GAME), host_now = kr_state_hash(c, KR_STATE_HOST);
    if (was.at <= was.seen) {
        CHECK(was.game[was.at] == game_now && was.host[was.at] == host_now);
        CHECK(was.depth[was.at] == kr_port_depth && was.calls[was.at] == kr_call_depth);
        CHECK(was.waiting[was.at] == kr_port_waits && was.resume[was.at] == c->resume);
        was.again++;
        return;
    }
    was.seen = was.at;
    was.game[was.at] = game_now;
    was.host[was.at] = host_now;
    was.depth[was.at] = kr_port_depth;
    was.calls[was.at] = kr_call_depth;
    was.waiting[was.at] = kr_port_waits;
    was.resume[was.at] = c->resume;
}

static void only_look(kr_ctx *c, void *user) { (void)user; record(c); }

/* What C was given to write to counts as written from the start, for as long as the routine runs that asked for it or until
 * it lets go, and nothing else. What C_LOOP calls is over long before that is. */
static unsigned held_at, without_loop;

static void look_at_marks(void) {
    unsigned marked = 0, notes = 0, around = kr_port_depth && kr_port_outermost == C_AROUND;
    unsigned loop = around && kr_ram_pages[0x320] + kr_ram_pages[0x321] == 1;       /* but as it is entered, and after it */
    for (unsigned i = 0; i < 4096u; i++) {
        marked += kr_ram_pages[i];
        notes += kr_ram_pages[i] && i - 0x310u < ROUNDS;
    }
    CHECK(marked == notes + around + loop && kr_ram_pages[0x322] == around && notes <= (kr_port_depth > around + loop));
    CHECK(loop || !around || kr_port_depth == 1 || ++without_loop <= 2);
    held_at += notes;
}

/* A checkpoint each time, and the first time at each safe point back some, a different number every time */
static void go_back(kr_ctx *c, void *user) {
    unsigned *furthest = user;
    record(c);
    CHECK(kr_state_checkpoint(c, was.at));
    look_at_marks();
    if (was.at < 12u || was.at <= *furthest) return;
    *furthest = was.at;
    unsigned back = 1u + was.at * 7u % 11u;
    CHECK(kr_state_rewind(c, was.at - back));
    look_at_marks();
    was.at -= back;
}

/* A snapshot outside C, and none in it. Loaded where two routines in C wait, it leaves those behind. */
static struct { uint8_t *bytes; unsigned at, refused, loaded; } snapshot;

static void snapshots(kr_ctx *c, void *user) {
    (void)user;
    record(c);
    size_t size = kr_state_size();
    if (!kr_port_depth) {
        if (snapshot.at) return;
        snapshot.at = was.at;
        CHECK((snapshot.bytes = malloc(size)) && kr_state_save(c, snapshot.bytes, size) == size);
        return;
    }
    uint8_t *none = malloc(size);
    CHECK(none && kr_state_save(c, none, size) == 0);
    free(none);
    snapshot.refused++;
    if (!snapshot.at || snapshot.loaded || kr_port_depth < 2 || was.at < snapshot.at + 5u) return;
    snapshot.loaded = was.at;
    CHECK(kr_state_load(c, snapshot.bytes, size));
    was.at = snapshot.at;
    CHECK(!kr_port_depth && !kr_port_waits && kr_state_hash(c, KR_STATE_GAME) == was.game[was.at] &&
          kr_state_hash(c, KR_STATE_HOST) == was.host[was.at]);
}

/* A snapshot that is wanted from one safe point on: it is made there, or in the C, or as that is entered. */
static struct { uint8_t *bytes; size_t size; unsigned now, from, at, in_c, on_entry, in_generated, in_other; uint32_t resume; } soon;

static void save_soon(kr_ctx *c) {
    soon.size = kr_state_size();
    CHECK(kr_port_depth == kr_port_shown && !kr_port_saver);
    CHECK((soon.bytes = malloc(soon.size)) && kr_state_save(c, soon.bytes, soon.size) == soon.size);
    soon.at = soon.now;
    soon.resume = c->resume;
    soon.in_c += soon.resume == TURNS_TOP;
    soon.on_entry += soon.resume == WAITS || soon.resume == INSIDE;
    soon.in_generated += soon.resume == BETWEEN_WAIT;
    soon.in_other += soon.resume == OTHER || soon.resume == OTHER_ON;
}
static void want_snapshot(kr_ctx *c, void *user) {
    (void)user;
    if (++soon.now < soon.from || soon.bytes) return;
    int can = kr_state_can_save();
    CHECK(kr_state_save_soon(c, save_soon) == can && (soon.bytes != NULL) == can);
}
/* Loads it at the first safe point, or where two routines in C wait. */
static void load_snapshot(kr_ctx *c, void *user) {
    unsigned *deep = user;
    if (soon.bytes && kr_port_depth >= *deep) {
        CHECK(kr_state_load(c, soon.bytes, soon.size) && c->resume == soon.resume && kr_state_can_save());
        free(soon.bytes);
        soon.bytes = NULL;
    }
}

static uintptr_t distance(uintptr_t a, uintptr_t b) { return a < b ? b - a : a - b; }

/* ---- the cases ----------------------------------------------------------------------------------------- */

int main(void) {
    static kr_ctx ctx;
    kr_ctx *c = &ctx;
    kr_runtime_init();
    kr_state_block("test-asleep", &asleep, sizeof asleep, KR_STATE_GAME);
    size_t without_stack = kr_state_size();
    int own = kr_stack_register_state();
    c->resume = GAME_WAIT;                  /* a snapshot has to be of a safe point; begin sets it right */
    start_size = kr_state_size();
    CHECK(start_size == without_stack);     /* builds with and without it can load each other's */
    start = malloc(start_size);
    CHECK(start && kr_state_save(c, start, start_size) == start_size);

    /* A loop that only waits passes all the turns until something is due at once, to the same cycle, another task and all. */
    for (uint32_t cycles = 1; cycles < 40; cycles += 1u + cycles / 3u) {
        uint64_t took[4];
        for (unsigned i = 0; i < 4; i++) {
            begin(c);
            c->r[4] = 7;
            c->r[5] = cycles;
            c->r[6] = i % 2u;
            kr_call(c, i < 2 ? UNTIL : C_UNTIL);
            CHECK(*VIEW(uint32_t, FRAMES) == 7 && *VIEW(uint32_t, OTHERS));
            took[i] = kr_cycles;
        }
        CHECK(took[1] == took[0] && took[2] == took[0] && took[3] == took[0]);
    }
    puts("Waiting takes as long at once as turn by turn");

    /* What it comes to without safe points, on this stack and on its own */
    outcome plain, o;
    begin(c);
    kr_call(c, GAME);
    come_out(c, &plain);
    CHECK(plain.others && plain.results[0] && plain.results[ROUNDS - 1u]);
    begin(c);
    kr_run(c, GAME);
    come_out(c, &o);
    CHECK(!memcmp(&o, &plain, sizeof o));

    /* On this stack there is no safe point in C, and the run is the same */
    begin(c);
    kr_safe_points(only_look, NULL);
    kr_call(c, GAME);
    kr_safe_points(NULL, NULL);
    come_out(c, &o);
    CHECK(!memcmp(&o, &plain, sizeof o));
    unsigned without = was.seen;
    CHECK(without >= ROUNDS - 1u && without < *VIEW(uint32_t, FRAMES) / 2u);
    for (unsigned i = 1; i <= without; i++) CHECK(!was.depth[i] && !was.waiting[i] && was.calls[i] == 1);
    puts("C that waits keeps safe points away on the host's stack");
    if (!own) {
        puts("No stack of the game's own on this processor");
        free(start);
        return 0;
    }

    /* On its own there is one after every frame, in every kind of place, and the run is the same */
    memset(&was, 0, sizeof was);
    begin(c);
    kr_safe_points(only_look, NULL);
    kr_run(c, GAME);
    kr_safe_points(NULL, NULL);
    come_out(c, &o);
    CHECK(!memcmp(&o, &plain, sizeof o));
    unsigned frames = *VIEW(uint32_t, FRAMES), outside = 0, one = 0, two = 0, pointer = 0, generated = 0, others = 0, on_top = 0, deep = 0;
    CHECK(was.seen >= frames - 1u && was.seen <= frames && frames > 30u);
    for (unsigned i = 1; i <= was.seen; i++) {
        int is_other = was.resume[i] == OTHER || was.resume[i] == OTHER_ON;
        outside += !was.depth[i];
        one += was.depth[i] == 1 && was.waiting[i] == 1;
        two += was.depth[i] == 2 && was.waiting[i] == 1;
        pointer += was.calls[i] > 1;
        deep += was.calls[i] == 2 && was.resume[i] == BETWEEN_WAIT;
        generated += was.depth[i] && was.resume[i] == BETWEEN_WAIT;
        others += is_other;
        on_top += is_other && was.waiting[i];
    }
    CHECK(outside >= 3 && one >= 5 && two >= 3 && pointer >= 3 && generated >= 3 && others >= 4 && on_top >= 2 && deep);
    printf("Safe points of %u frames: %u outside C, %u and %u where one and two routines in C wait, %u in generated code that C "
           "has called, %u in another task (%u over waiting C)\n", frames, outside, one, two, generated, others, on_top);

    /* Back from every one of them, and on the same way, C and all */
    unsigned last = was.seen, furthest = 0;
    CHECK(kr_state_ring(12));
    kr_state_verify_pages(1);
    unsigned long unmarked = kr_state_unmarked();
    was.at = 0;
    begin(c);
    kr_safe_points(go_back, &furthest);
    kr_run(c, GAME);
    kr_safe_points(NULL, NULL);
    come_out(c, &o);
    CHECK(!memcmp(&o, &plain, sizeof o));
    CHECK(was.at == last && was.seen == last && was.again > 3 * last && kr_state_unmarked() == unmarked && held_at > 2 * last);
    kr_state_verify_pages(0);
    CHECK(kr_state_ring(0));
    puts("A run rewound into the middle of C goes on as it went");

    was.at = 0;
    begin(c);
    kr_safe_points(snapshots, NULL);
    kr_run(c, GAME);
    kr_safe_points(NULL, NULL);
    come_out(c, &o);
    CHECK(!memcmp(&o, &plain, sizeof o) && was.at == last && was.seen == last);
    CHECK(snapshot.loaded > snapshot.at && snapshot.refused > 20);
    free(snapshot.bytes);
    puts("No snapshot while C waits, and one loaded then leaves it behind");

    /* A main loop in C comes to the same as the generated one. From any safe point on there can be a snapshot soon, and
     * where that is loaded the generated loop goes on, to the same end. */
    memset(&was, 0, sizeof was);
    begin(c);
    run_turns(c, TURNS, &plain);
    begin(c);
    kr_safe_points(only_look, NULL);
    run_turns(c, C_TURNS, &o);
    kr_safe_points(NULL, NULL);
    CHECK(!memcmp(&o, &plain, sizeof o));
    last = was.seen;
    unsigned at_once = 0, never = 0;
    for (unsigned from = 1; from <= 2u * last; from += from < last ? 1u : 5u) {
        int in_c = from <= last;                /* or the generated loop, whose first call is of C */
        soon.from = in_c ? from : from - last;
        soon.now = 0;
        begin(c);
        kr_safe_points(want_snapshot, NULL);
        run_turns(c, in_c ? C_TURNS : TURNS, &o);
        kr_safe_points(NULL, NULL);
        kr_port_saver = NULL;
        CHECK(!memcmp(&o, &plain, sizeof o) && soon.now == last);
        never += !soon.bytes;
        if (!soon.bytes) continue;
        at_once += soon.at == soon.from;
        for (unsigned deep = 1; deep < 3; deep++) {
            uint8_t *copy = malloc(soon.size);
            CHECK(copy);
            memcpy(copy, soon.bytes, soon.size);
            begin(c);
            kr_safe_points(load_snapshot, &deep);
            run_turns(c, C_TURNS, &o);
            kr_safe_points(NULL, NULL);
            CHECK(!soon.bytes);
            soon.bytes = copy;
            CHECK(!memcmp(&o, &plain, sizeof o));
        }
        free(soon.bytes);
        soon.bytes = NULL;
    }
    printf("Snapshots in a main loop in C: %u between its turns, %u in generated code, %u in another task, %u at the entry of C\n",
           soon.in_c, soon.in_generated, soon.in_other, soon.on_entry);
    CHECK(soon.in_c >= 5 && soon.on_entry >= 2 && soon.in_generated >= 10 && soon.in_other >= 2 && at_once >= 10 && never < last / 3u);

    /* The same with rewinds, for a main loop that is always there */
    begin(c);
    run_turns(c, C_AROUND, &plain);
    memset(&was, 0, sizeof was);
    CHECK(kr_state_ring(12));
    kr_state_verify_pages(1);
    unmarked = kr_state_unmarked();
    furthest = held_at = 0;
    begin(c);
    kr_safe_points(go_back, &furthest);
    run_turns(c, C_AROUND, &o);
    kr_safe_points(NULL, NULL);
    CHECK(!memcmp(&o, &plain, sizeof o) && kr_state_unmarked() == unmarked);
    CHECK(was.at == was.seen && was.again > 3 * was.at && held_at > 2 * was.at);
    kr_state_verify_pages(0);
    CHECK(kr_state_ring(0));
    puts("A page is held only until the routine that asked for it returns or lets go");

    /* Nothing goes back into native code that waits for the game. */
    memset(&was, 0, sizeof was);
    begin(c);
    kr_safe_points(only_look, NULL);
    kr_run(c, NATIVE);
    kr_safe_points(NULL, NULL);
    CHECK(*VIEW(uint32_t, FRAMES) == 3 && !was.seen && !kr_safe_point_held);
    puts("No safe point while native code waits for C");

    /* Where no interrupt comes there is one too, and it takes no time. */
    begin(c);
    kr_write32(c, IML2NRM, 0);
    c->r[4] = 16;
    kr_run(c, ASKS);
    come_out(c, &plain);
    uint32_t came_to = c->r[0];
    for (int rewinds = 0; rewinds < 2; rewinds++) {
        if (rewinds) CHECK(kr_state_ring(12));
        was.at = furthest = 0;
        begin(c);
        kr_write32(c, IML2NRM, 0);
        c->r[4] = 16;
        kr_safe_points(rewinds ? go_back : only_look, &furthest);
        kr_run(c, ASKS);
        kr_safe_points(NULL, NULL);
        come_out(c, &o);
        CHECK(!memcmp(&o, &plain, sizeof o) && c->r[0] == came_to && (was.seen == 15 || was.seen == 16) && was.depth[9] == 1);
        CHECK((was.again > 0) == rewinds);
    }
    CHECK(kr_state_ring(0));
    puts("Safe points in C that nothing interrupts");

    /* What a front end does is done on the stack that it knows. */
    int asked = 0;
    uintptr_t main_at = here();
    kr_on_host_stack(errand, &asked);
    CHECK(asked == 1 && distance(on_errand, main_at) < 0x10000u);
    on_errand = 0;
    begin(c);
    c->r[0] = 0;
    kr_run(c, LOOK);
    CHECK(c->r[0] == 1 && distance(on_errand, main_at) < 0x10000u && distance(in_game, main_at) > 0x40000u);

    puts("Stack tests passed");
    free(start);
    return 0;
}
