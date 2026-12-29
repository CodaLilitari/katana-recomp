/* Checks a port against the recompiled game, call by call.
 *
 * A build with this file wraps every routine of the game's own. When one that is in C is called,
 * the recompiled one runs first, as it always does. Then ours runs from the same start, in a second
 * copy of main memory, and the two are compared: every word of every page that either wrote, the
 * operand cache's memory, the store queues, what was sent to the tile accelerator, every access to
 * the hardware in order, the registers a caller may still use, and the cycles taken. Ours never
 * reaches the hardware or the boot ROM: it is given what the original was given. Interrupts that
 * came during the original come at the same moments again, as what their handlers wrote. The game
 * goes on from the original's work, so checking does not change a run.
 *
 * Not compared: what is thrown away. That is the stack below its pointer, and what is left in
 * the registers a routine need not keep, unless some caller reads it as a result (flow.py).
 *
 *     PORT_CHECK        check, or play: ours instead of the original, or original. Of routines that go on for many
 *                       frames (Game.waits) check only plays the original: it has to come back to be compared.
 *                       Nor is a call compared in which another of the game's tasks runs because the routine waits.
 *     PORT_CHECK_ONLY   addresses with commas: only these are checked
 *     PORT_CHECK_EVERY  N: after a routine's first 20,000 calls, compare one in N
 *     PORT_CHECK_SHOW   addresses with commas: prints what these are called with, and from where
 *
 * play and original are for two runs that are then compared frame by frame. Both clear the stack that a
 * routine has used once it returns: what lies there differs, and shows up again where a later routine
 * leaves a part of its own variables unset. A routine that the game calls without all of its arguments is
 * ours in both, as it is ours that says what it takes instead (UNSET in kr_port.h). Call by call it gets
 * what the original had.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "check.h"
#include "kr/kr_console.h"
#include "kr/kr_port.h"
#include "kr/kr_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM_BYTES   (16u << 20)
#define PAGE        4096u
#define PAGES       (RAM_BYTES / PAGE)
#define STACK_BYTES 0x8000u           /* this much below the stack pointer is stack */

enum { OFF, PLAY, CHECK };
static enum { GAME, IN_ORIGINAL, IN_EVENT, IN_OURS } where;
static check_routine *now;            /* the one being compared */
static uint8_t *twin;
static unsigned long every = 1, compared, unmarked;
static unsigned reported;
static uint32_t low, stack;           /* the routine's stack ends at `stack`; from `low` on is what it may use */

__attribute__((weak)) int check_may_differ(uint32_t routine, uint32_t address) {
    (void)routine;
    (void)address;
    return 0;
}

__attribute__((weak)) int check_answers(kr_ctx *c, uint32_t routine) {
    (void)c;
    (void)routine;
    return 0;
}
__attribute__((weak)) void check_before(kr_ctx *c, uint32_t routine) {
    (void)c;
    (void)routine;
}
__attribute__((weak)) void check_after(kr_ctx *c, uint32_t routine) {
    (void)c;
    (void)routine;
}

static int is_leftover(uint32_t address) {
    for (uint32_t i = 0; check_leftovers[i][1]; i++)
        if (address >= check_leftovers[i][0] && address < check_leftovers[i][1]) return 1;
    return 0;
}

static void differs(const char *what, uint32_t which, uint32_t theirs, uint32_t mine) {
    if (++now->wrong <= 6 && reported++ < 200)
        fprintf(stderr, "port check: %08x %s, call %lu: %s %08x is %08x, ours %08x\n",
                now->address, now->name, now->calls, what, which, theirs, mine);
}

/* NaNs may differ in the bits that say which. */
static int is_nan(uint32_t v) { return (v & 0x7F800000u) == 0x7F800000u && (v & 0x7FFFFFu); }
static int same(uint32_t a, uint32_t b) { return a == b || (is_nan(a) && is_nan(b)); }

/* ---- the hardware ----------------------------------------------------------------------------------- */

/* What the original did to it, in order: a read or a write of up to four bytes, or a block of 32 sent
 * to the tile accelerator. */
static struct access {
    uint64_t at;
    uint32_t address, value[8], took;
    uint8_t size, write;
} *accesses;
static uint32_t access_count, access_room, access_next;
/* Where our clock was first found to be off, which is worth knowing once that shows */
static struct { int found; uint32_t access, address; int64_t late; } clock_off;

static void remember(uint32_t address, unsigned size, int write, const uint32_t *value, uint32_t took) {
    if (access_count == access_room) {
        access_room = access_room ? 2 * access_room : 1024;
        accesses = realloc(accesses, access_room * sizeof *accesses);
        if (!accesses) exit(1);
    }
    struct access *a = &accesses[access_count++];
    *a = (struct access){.at = kr_cycles - took, .address = address, .took = took, .size = (uint8_t)size, .write = (uint8_t)write};
    memcpy(a->value, value, size > 4 ? size : 4);
}

/* Ours does the same now: gives what the original read, and takes as long. */
static uint32_t repeat(uint32_t address, unsigned size, int write, const uint32_t *value) {
    static const char *const what[2] = {"read of hardware at", "write to hardware at"};
    const struct access *a = access_next < access_count ? &accesses[access_next] : NULL;
    access_next++;
    if (a && a->at != kr_cycles && !clock_off.found++) {
        clock_off.access = access_next - 1;
        clock_off.address = address;
        clock_off.late = (int64_t)(kr_cycles - a->at);
    }
    if (!a || a->address != address || a->size != size || a->write != write) {
        differs(write ? "order of the hardware's writes, at" : "order of the hardware's reads, at", access_next - 1,
                a ? a->address : 0, address);
        return 0;
    }
    if (write)
        for (unsigned w = 0; 4 * w < size; w++)
            if (!same(a->value[w], value[w])) differs(size > 4 ? "block sent, in all" : what[1],
                                                      size > 4 ? (access_next - 1) << 4 | w : address, a->value[w], value[w]);
    kr_cycles += a->took;
    return a->value[0];
}

uint8_t __real_kr_read8_slow(kr_ctx *c, uint32_t a);
uint16_t __real_kr_read16_slow(kr_ctx *c, uint32_t a);
uint32_t __real_kr_read32_slow(kr_ctx *c, uint32_t a);
void __real_kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v);
void __real_kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v);
void __real_kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v);
void __real_kr_ta_write(kr_ctx *c, uint32_t address, const uint32_t data[8]);
void __real_kr_event_at(kr_ctx *c, uint32_t pc);

/* Where the store queues go is in two registers that only the CPU itself looks at, so ours has them too. */
#define QUEUE_TARGETS      0xFF000038u
#define QUEUE_TARGET_BYTES 8u
static uint8_t *queue_targets(void) { return kr_p4 + (QUEUE_TARGETS & 0x00FFFFFFu); }

/* Reading the boot ROM does nothing to anything. A program does it when it has no pointer and looks at what is there all the
 * same, and the C does that in its own way. */
#define BOOT_ROM_BYTES 0x200000u

/* The linker sends every access here that is not plainly main memory (check.py). */
static uint32_t reach(kr_ctx *c, uint32_t a, unsigned size, int write, uint32_t v) {
    int hardware = !kr_is_ram(a) && !KR_IN_CACHE_RAM(a) && !KR_IN_STORE_QUEUES(a) &&
                   (write || (a & 0x1FFFFFFFu) >= BOOT_ROM_BYTES);
    if (hardware && where == IN_OURS) {
        if (write && size == 4 && a - QUEUE_TARGETS < QUEUE_TARGET_BYTES)
            memcpy(queue_targets() + (a - QUEUE_TARGETS), &v, 4);
        return repeat(a, size, write, &v);
    }
    uint64_t start = kr_cycles;
    if (!write) v = size == 1 ? __real_kr_read8_slow(c, a) : size == 2 ? __real_kr_read16_slow(c, a) : __real_kr_read32_slow(c, a);
    else if (size == 1) __real_kr_write8_slow(c, a, (uint8_t)v);
    else if (size == 2) __real_kr_write16_slow(c, a, (uint16_t)v);
    else __real_kr_write32_slow(c, a, v);
    if (hardware && where == IN_ORIGINAL) remember(a, size, write, &v, (uint32_t)(kr_cycles - start));
    return v;
}

uint8_t __wrap_kr_read8_slow(kr_ctx *c, uint32_t a);
uint16_t __wrap_kr_read16_slow(kr_ctx *c, uint32_t a);
uint32_t __wrap_kr_read32_slow(kr_ctx *c, uint32_t a);
void __wrap_kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v);
void __wrap_kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v);
void __wrap_kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v);
void __wrap_kr_ta_write(kr_ctx *c, uint32_t address, const uint32_t data[8]);
void __wrap_kr_event_at(kr_ctx *c, uint32_t pc);
void __wrap_kr_event(kr_ctx *c);

uint8_t __wrap_kr_read8_slow(kr_ctx *c, uint32_t a) { return (uint8_t)reach(c, a, 1, 0, 0); }
uint16_t __wrap_kr_read16_slow(kr_ctx *c, uint32_t a) { return (uint16_t)reach(c, a, 2, 0, 0); }
uint32_t __wrap_kr_read32_slow(kr_ctx *c, uint32_t a) { return reach(c, a, 4, 0, 0); }
void __wrap_kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v) { reach(c, a, 1, 1, v); }
void __wrap_kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v) { reach(c, a, 2, 1, v); }
void __wrap_kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v) { reach(c, a, 4, 1, v); }

void __wrap_kr_ta_write(kr_ctx *c, uint32_t address, const uint32_t data[8]) {
    if (where == IN_OURS) {
        repeat(address, 32, 1, data);
        return;
    }
    if (where == IN_ORIGINAL) remember(address, 32, 1, data, 0);
    __real_kr_ta_write(c, address, data);
}

/* ---- memory --------------------------------------------------------------------------------------- */

static uint32_t word_at(const void *memory, uint32_t offset) {
    uint32_t v;
    memcpy(&v, (const uint8_t *)memory + offset, 4);
    return v;
}

/* Brings the second copy up to date with what was written since the last check. */
static void catch_up(void) {
    for (unsigned p = 0; p < PAGES; p++)
        if (kr_ram_pages[p]) memcpy(twin + p * PAGE, kr_ram + p * PAGE, PAGE);
    memset(kr_ram_pages, 0, PAGES);
}

/* A write that did not mark its page would be lost by a rewind: now and then, compare everything. */
static void look_for_unmarked(void) {
    catch_up();
    for (uint32_t o = 0, shown = 0; o < RAM_BYTES; o += 4) {
        if (word_at(kr_ram, o) == word_at(twin, o)) continue;
        unmarked++;
        if (shown++ < 4) fprintf(stderr, "port check: %08x was written without marking its page\n", 0x8C000000u + o);
    }
    memcpy(twin, kr_ram, RAM_BYTES);
}

static void compare_words(const char *what, const void *theirs, const void *mine, uint32_t bytes) {
    if (!memcmp(theirs, mine, bytes)) return;
    for (uint32_t o = 0; o < bytes; o += 4)
        if (!same(word_at(theirs, o), word_at(mine, o))) differs(what, o, word_at(theirs, o), word_at(mine, o));
}

/* ---- the way through the program ---------------------------------------------------------------------- */

/* Which routines were entered since the last event, and when, to show where ours goes another way than the original or
 * takes another time. The runtime keeps the last 256. */
#define TRAIL 160u
struct trail { uint32_t count, entered[TRAIL]; uint64_t when[TRAIL]; };
static uint32_t trail_from;

static void take_trail(struct trail *t) {
    uint32_t count = kr_trace_pos - trail_from;
    t->count = count < TRAIL ? count : TRAIL;
    for (uint32_t i = 0; i < t->count; i++) {
        t->entered[i] = kr_trace_ring[(trail_from + i) % KR_TRACE_SIZE];
        t->when[i] = kr_trace_clock[(trail_from + i) % KR_TRACE_SIZE];
    }
    if (count > KR_TRACE_SIZE) t->count = 0;
    trail_from = kr_trace_pos;
}

static void show_way(const char *whose, const struct trail *t, uint32_t from, uint32_t count) {
    fprintf(stderr, "port check:     %s", whose);
    for (uint32_t i = from; i < from + count && i < t->count; i++) fprintf(stderr, " %08x", t->entered[i]);
    fprintf(stderr, "\n");
}

static int parted;                    /* shown for this call */
static void show_parting(const struct trail *theirs) {
    parted = 1;
    struct trail mine;
    take_trail(&mine);
    uint32_t same_way = 0;
    while (same_way < theirs->count && same_way < mine.count && theirs->entered[same_way] == mine.entered[same_way]) same_way++;
    if (clock_off.found)
        fprintf(stderr, "port check:     Our clock is %+lld at access %u to the hardware, %08x\n", (long long)clock_off.late,
                clock_off.access, clock_off.address);
    uint32_t off = 0;
    while (off < same_way && theirs->when[off] == mine.when[off]) off++;
    if (off < same_way) {
        fprintf(stderr, "port check:     Our clock is %+lld when %08x is entered, the first time since %08x\n",
                (long long)(mine.when[off] - theirs->when[off]), mine.entered[off], off ? mine.entered[off - 1u] : 0u);
        show_way("Both entered        ", &mine, off > 24u ? off - 24u : 0, 24u);
    }
    if (same_way == theirs->count && same_way == mine.count) return;
    uint32_t from = same_way > 3 ? same_way - 3 : 0;
    show_way("The original entered", theirs, from, 8);
    show_way("Ours entered        ", &mine, from, 8);
}

/* ---- the stack pointer ------------------------------------------------------------------------------ */

/* Something copied to the stack or from there takes longer or shorter by where it lies in a block of memory. So the
 * library's copy and its like (Game.stack_matters) are to find the stack pointer where the original has it. That is up to all
 * routines in C that led there (FRAME in kr_port.h). */
#define LEVELS 12u
static struct entry { uint32_t address, stack, levels, routine[LEVELS], its_stack[LEVELS]; } *entries;
static uint32_t entry_count, entry_room, entry_next, began;             /* where the trail of this run begins */

static int is_known(uint32_t at) { return at > began && kr_trace_pos - at < KR_TRACE_SIZE; }          /* one more than its place */
/* Who led there: all that are still at work, and with which stack pointer each of them was entered. That is seen in the trail,
 * which goes back 4,096 entries: one that is still at work had more of the stack left than those after it. */
static void find_levels(const kr_ctx *c, uint32_t address, struct entry *e) {
    *e = (struct entry){.address = address, .stack = c->r[15]};
    uint32_t pointer = c->r[15];
    for (uint32_t at = kr_trace_pos; e->levels < LEVELS && is_known(at); at--) {
        uint32_t its = kr_trace_stack[(at - 1u) % KR_TRACE_SIZE];
        if (its <= pointer) continue;
        e->routine[e->levels] = kr_trace_ring[(at - 1u) % KR_TRACE_SIZE];
        e->its_stack[e->levels++] = pointer = its;
    }
}
/* What an interrupt or another task enters meanwhile has not been called by who is at work. */
static void leave_out(uint32_t entered) {
    if (kr_trace_pos - entered > KR_TRACE_SIZE) entered = kr_trace_pos - KR_TRACE_SIZE;
    for (; entered != kr_trace_pos; entered++) kr_trace_stack[entered % KR_TRACE_SIZE] = 0;
}
/* The same routines on our own way there. All of them are still at work, so each had more of the stack left than whoever was entered
 * after it, or as much if it `may_take_nothing`: that is what one looks like whose FRAME is missing. */
static int find_again(const struct entry *theirs, struct entry *e, int may_take_nothing) {
    uint32_t pointer = e->stack, at = kr_trace_pos;
    for (e->levels = 0; e->levels < theirs->levels; at--) {
        if (!is_known(at)) return 0;
        uint32_t its = kr_trace_stack[(at - 1u) % KR_TRACE_SIZE];
        if (its < pointer || (its == pointer && !may_take_nothing)) continue;
        pointer = its;
        if (kr_trace_ring[(at - 1u) % KR_TRACE_SIZE] != theirs->routine[e->levels]) continue;
        e->routine[e->levels] = theirs->routine[e->levels];
        e->its_stack[e->levels++] = its;
    }
    return 1;
}
static void show_levels(const char *whose, const struct entry *e) {
    fprintf(stderr, "port check:     %-12s", whose);
    for (uint32_t i = e->levels; i--;) fprintf(stderr, " %08x (%u)", e->routine[i], e->its_stack[i] - (i ? e->its_stack[i - 1u] : e->stack));
    fprintf(stderr, " %08x\n", e->address);
}
static uint32_t find_theirs(uint32_t address, struct entry *mine, int may_take_nothing) {
    uint32_t n = entry_next;
    while (n < entry_count && (entries[n].address != address || !find_again(&entries[n], mine, may_take_nothing))) n++;
    return n;
}
/* The C may do without some of the libraries' calls. So two belong together if the same routines lead there. */
static void compare_entry(uint32_t address, uint32_t pointer) {
    struct entry mine = {.address = address, .stack = pointer};
    uint32_t n = find_theirs(address, &mine, 0);
    if (n == entry_count) n = find_theirs(address, &mine, 1);
    if (n == entry_count) return;
    entry_next = n + 1u;
    if (entries[n].stack == pointer || now->other_stack++) return;
    fprintf(stderr, "port check: %08x %s leads to %08x with another stack pointer\n", now->address, now->name, address);
    show_levels("The original", &entries[n]);
    show_levels("Ours", &mine);
}
void check_stack(kr_ctx *c, uint32_t address, kr_fn original) {
    if (where == IN_ORIGINAL) {
        if (entry_count == entry_room) {
            entry_room = entry_room ? 2 * entry_room : 64;
            entries = realloc(entries, entry_room * sizeof *entries);
            if (!entries) exit(1);
        }
        find_levels(c, address, &entries[entry_count++]);
    } else if (where == IN_OURS) {
        compare_entry(address, c->r[15]);
    }
    original(c);
}

/* ---- interrupts ------------------------------------------------------------------------------------- */

/* What came during the original: when it was noticed, when the routine went on, and the words of
 * main memory that the handler changed, or another of the game's tasks that it woke. */
static struct event { uint64_t from, to; uint32_t first, count; struct trail before; } *events;
static struct change { uint32_t offset, value; } *changes;
static uint32_t event_count, event_room, event_next, change_count, change_room;
static uint8_t they_wrote[PAGES];     /* pages the original wrote before the event */
static uint8_t *before_event;         /* and what was in them then */

static void note_changes(void) {
    for (unsigned p = 0; p < PAGES; p++) {
        if (!kr_ram_pages[p]) continue;
        const uint8_t *before = (they_wrote[p] ? before_event : twin) + p * PAGE;
        for (uint32_t o = 0; o < PAGE; o += 4) {
            uint32_t at = p * PAGE + o, v = word_at(kr_ram, at);
            if (v == word_at(before, o) || (at >= low && at < stack)) continue;
            if (change_count == change_room) {
                change_room = change_room ? 2 * change_room : 1024;
                changes = realloc(changes, change_room * sizeof *changes);
                if (!changes) exit(1);
            }
            changes[change_count++] = (struct change){at, v};
        }
    }
}

/* Around something that is not the original's own work */
static void look_away(void) {
    for (unsigned p = 0; p < PAGES; p++) {
        they_wrote[p] |= kr_ram_pages[p];
        if (they_wrote[p]) memcpy(before_event + p * PAGE, kr_ram + p * PAGE, PAGE);
    }
    memset(kr_ram_pages, 0, PAGES);
    where = IN_EVENT;
}
static void look_again(void) {
    where = IN_ORIGINAL;
    note_changes();
}

static void original_event(kr_ctx *c, uint32_t pc) {
    if (event_count == event_room) {
        event_room = event_room ? 2 * event_room : 64;
        events = realloc(events, event_room * sizeof *events);
        if (!events) exit(1);
    }
    struct event *e = &events[event_count++];
    e->from = kr_cycles;
    e->first = change_count;
    take_trail(&e->before);
    look_away();
    uint32_t entered = kr_trace_pos;
    kr_port_event_at(c, pc);                       /* it comes back, so the original need not unwind */
    leave_out(entered);
    look_again();
    e->count = change_count - e->first;
    e->to = kr_cycles;
    trail_from = kr_trace_pos;
}

static void take_changes(uint32_t first, uint32_t count) {
    for (uint32_t i = first; i < first + count; i++) {
        memcpy(kr_ram + changes[i].offset, &changes[i].value, 4);
        kr_ram_pages[changes[i].offset / PAGE] = 1;
    }
}

static void our_event(void) {
    const struct event *e = event_next < event_count ? &events[event_next] : NULL;
    if (!e || kr_cycles != e->from) {
        differs("moment of an interrupt or timer event", event_next, e ? (uint32_t)e->from : 0, (uint32_t)kr_cycles);
        if (e && !parted) show_parting(&e->before);
    }
    trail_from = kr_trace_pos;
    if (e) {
        take_changes(e->first, e->count);
        kr_cycles += e->to - e->from;
        event_next++;
    }
    kr_next_event = event_next < event_count ? events[event_next].from : UINT64_MAX;
}

void __wrap_kr_event_at(kr_ctx *c, uint32_t pc) {
    if (where == IN_OURS) our_event();
    else if (where == IN_ORIGINAL) original_event(c, pc);
    else __real_kr_event_at(c, pc);
}

void __wrap_kr_event(kr_ctx *c) { __wrap_kr_event_at(c, 0); }

/* The console's boot ROM keeps things to itself, such as what the drive is doing. So it is asked only once, and ours is
 * given the answers: its registers, and what it wrote to main memory. An argument can be the address of something on the
 * stack. That is not in the same place for both, so it is kept by itself. */
#define STACK_WORDS 8u                    /* so many words of it */
static struct answer {
    uint32_t target, asked[4], given[4], first, count, put[4][STACK_WORDS];
    uint8_t puts[4][STACK_WORDS];
    uint64_t took;
    int known;
} *answers;
static uint32_t answer_count, answer_room, answer_next;

static uint32_t on_stack(uint32_t address) {            /* how many of them there are */
    uint32_t at = address & (RAM_BYTES - 1u);
    if (!kr_is_ram(address) || at < low || at >= stack) return 0;
    uint32_t words = (stack - at) / 4u;
    return words < STACK_WORDS ? words : STACK_WORDS;
}

unsigned kr_hle_reads(const kr_ctx *c, uint32_t target), kr_hle_fills(const kr_ctx *c, uint32_t target);
int __real_kr_hle_call(kr_ctx *c, uint32_t target);
int __wrap_kr_hle_call(kr_ctx *c, uint32_t target) {
    if (where == IN_OURS) {
        const struct answer *a = answer_next < answer_count ? &answers[answer_next] : NULL;
        answer_next++;
        int as_asked = a && a->target == target;
        unsigned reads = kr_hle_reads(c, target);
        for (unsigned i = 0; as_asked && i < 4; i++)
            as_asked = !(reads >> i & 1u) || a->asked[i] == c->r[4 + i] || (on_stack(a->asked[i]) && on_stack(c->r[4 + i]));
        if (!as_asked) {
            differs("calls of the boot ROM, at", answer_next - 1, a ? a->target : 0, target);
            for (unsigned i = 0; a && a->target == target && i < 4; i++)
                if (reads >> i & 1u && a->asked[i] != c->r[4 + i]) differs("    there register r", 4 + i, a->asked[i], c->r[4 + i]);
            return 1;
        }
        for (unsigned i = 0; i < 4; i++)
            for (unsigned w = 0; w < on_stack(c->r[4 + i]); w++)
                if (a->puts[i][w]) memcpy(kr_ram + (c->r[4 + i] & (RAM_BYTES - 1u)) + 4 * w, &a->put[i][w], 4);
        memcpy(c->r, a->given, 4 * sizeof c->r[0]);
        take_changes(a->first, a->count);
        kr_cycles += a->took;
        return a->known;
    }
    if (where != IN_ORIGINAL) return __real_kr_hle_call(c, target);
    if (answer_count == answer_room) {
        answer_room = answer_room ? 2 * answer_room : 64;
        answers = realloc(answers, answer_room * sizeof *answers);
        if (!answers) exit(1);
    }
    struct answer *a = &answers[answer_count++];
    *a = (struct answer){.target = target, .first = change_count};
    memcpy(a->asked, &c->r[4], sizeof a->asked);
    for (unsigned i = 0; i < 4; i++)
        memcpy(a->put[i], kr_ram + (a->asked[i] & (RAM_BYTES - 1u)), 4 * on_stack(a->asked[i]));
    unsigned fills = kr_hle_fills(c, target) / 4u;
    uint64_t start = kr_cycles;
    look_away();
    a->known = __real_kr_hle_call(c, target);
    look_again();
    for (unsigned i = 0; i < 4; i++)
        for (unsigned w = 0; w < on_stack(a->asked[i]); w++) {
            uint32_t v = word_at(kr_ram, (a->asked[i] & (RAM_BYTES - 1u)) + 4 * w);
            a->puts[i][w] = v != a->put[i][w] || (i == 1 && w < fills);         /* also what was there before */
            a->put[i][w] = v;
        }
    a->count = change_count - a->first;
    a->took = kr_cycles - start;
    memcpy(a->given, c->r, sizeof a->given);
    return a->known;
}

/* ---- what the game leaves to chance --------------------------------------------------------------------- */

/* The float registers with which the original entered such routines, and what lay below its stack pointer then, in order */
#define GIVEN_ROOM 256u
static struct given { uint32_t fr[16]; uint8_t below[GIVEN_ROOM]; } *given;
static uint32_t given_count, given_room, given_next;

static void remember_given(const kr_ctx *c) {
    if (given_count == given_room) {
        given_room = given_room ? 2 * given_room : 64;
        given = realloc(given, given_room * sizeof *given);
        if (!given) exit(1);
    }
    struct given *g = &given[given_count++];
    uint32_t end = c->r[15] & (RAM_BYTES - 1u);
    memcpy(g->fr, c->fr, sizeof g->fr);
    if (!end) end = RAM_BYTES;
    if (end >= GIVEN_ROOM) memcpy(g->below, kr_ram + end - GIVEN_ROOM, GIVEN_ROOM);
}
static float give(int n, float otherwise) {
    if (where != IN_OURS || given_next >= given_count) return otherwise;
    float f;
    memcpy(&f, &given[given_next++].fr[n], sizeof f);
    return f;
}
static void give_room(uint32_t at, uint32_t bytes) {
    if (where != IN_OURS || given_next >= given_count || bytes > GIVEN_ROOM) kr_port_clear(at, bytes);
    else memcpy(kr_port_edit(at, bytes), given[given_next++].below + GIVEN_ROOM - bytes, bytes);
}

/* ---- one call -------------------------------------------------------------------------------------- */

static uint32_t second;               /* its second argument */
static uint32_t spare;                /* the word of its result that means nothing, or 1 */

static void compare_registers(const kr_ctx *c, const kr_ctx *mine) {
    for (unsigned r = 8; r < 16; r++)
        if (c->r[r] != mine->r[r]) differs("register r", r, c->r[r], mine->r[r]);
    for (unsigned r = 12; r < 16; r++)
        if (!same(c->fr[r], mine->fr[r])) differs("register fr", r, c->fr[r], mine->fr[r]);
    unsigned results = now->reads;
    if (now->unread == ~0u || (second < 32 && now->unread >> second & 1)) results &= ~(unsigned)READS_R0;
    for (unsigned r = 0; r < 2; r++) {
        if (results >> r & 1 && c->r[r] != mine->r[r]) differs("result r", r, c->r[r], mine->r[r]);
        if (now->reads >> (2 + r) & 1 && !same(c->fr[r], mine->fr[r])) differs("result fr", r, c->fr[r], mine->fr[r]);
    }
    if (c->fpscr != mine->fpscr) differs("fpscr", 0, c->fpscr, mine->fpscr);
    if (c->sr != mine->sr) differs("sr", 0, c->sr, mine->sr);
    if (c->gbr != mine->gbr) differs("gbr", 0, c->gbr, mine->gbr);
    if (now->reads & READS_MACL && c->macl != mine->macl) differs("macl", 0, c->macl, mine->macl);
    if (now->reads & READS_MACH && c->mach != mine->mach) differs("mach", 0, c->mach, mine->mach);
    compare_words("the store queues' byte", c->sq, mine->sq, sizeof c->sq);
    if (now->reads & READS_MATRIX) compare_words("the matrix's byte", c->xf, mine->xf, sizeof c->xf);
}

/* The next check copies the pages that were written, whatever has become of their marks. */
static void mark_again(void) {
    for (unsigned p = 0; p < PAGES; p++) kr_ram_pages[p] |= they_wrote[p];
}

static void compare(kr_ctx *c, check_routine *f) {
    static uint8_t cache_before[sizeof kr_ocram], cache_theirs[sizeof kr_ocram], cache_ours[sizeof kr_ocram];
    uint8_t targets_before[QUEUE_TARGET_BYTES], targets_theirs[QUEUE_TARGET_BYTES];
    catch_up();
    kr_ctx mine = *c;
    uint64_t start = kr_cycles;
    stack = c->r[15] & (RAM_BYTES - 1u);
    if (!stack) stack = RAM_BYTES;
    low = stack > STACK_BYTES ? stack - STACK_BYTES : 0;
    memcpy(cache_before, kr_ocram, sizeof kr_ocram);
    memcpy(targets_before, queue_targets(), sizeof targets_before);
    memset(they_wrote, 0, PAGES);
    access_count = access_next = event_count = event_next = change_count = answer_count = answer_next = 0;
    given_count = given_next = entry_count = entry_next = 0;
    clock_off.found = 0;
    parted = 0;
    now = f;
    second = c->r[5];
    spare = f->spare_of && c->r[f->spare_of] ? (c->r[f->spare_of] + f->spare) & (RAM_BYTES - 1u) : 1;

    where = IN_ORIGINAL;
    trail_from = began = kr_trace_pos;
    if (f->unset) remember_given(c);
    f->original(c);
    where = GAME;
    if (c->resume || c->pr != mine.pr) {           /* It waits, and the CPU goes to another of the game's tasks. The */
        f->left++;                                 /* original has unwound, and goes on once that one lets it. */
        mark_again();
        return;
    }
    static struct trail to_the_end;
    take_trail(&to_the_end);
    for (unsigned p = 0; p < PAGES; p++) they_wrote[p] |= kr_ram_pages[p];
    uint64_t end = kr_cycles, event = kr_next_event;
    uint8_t *real = kr_ram;
    memset(kr_ram_pages, 0, PAGES);
    memcpy(cache_theirs, kr_ocram, sizeof kr_ocram);
    memcpy(kr_ocram, cache_before, sizeof kr_ocram);
    memcpy(targets_theirs, queue_targets(), sizeof targets_theirs);
    memcpy(queue_targets(), targets_before, sizeof targets_before);

    where = IN_OURS;
    trail_from = began = kr_trace_pos;
    kr_ram = twin;
    kr_cycles = start;
    kr_next_event = event_count ? events[0].from : UINT64_MAX;
    f->ours(&mine);
    where = GAME;
    uint64_t took = kr_cycles - start;
    kr_ram = real;
    kr_cycles = end;
    kr_next_event = event;
    memcpy(cache_ours, kr_ocram, sizeof kr_ocram);
    memcpy(kr_ocram, cache_theirs, sizeof kr_ocram);
    memcpy(queue_targets(), targets_theirs, sizeof targets_theirs);

    f->compared++;
    if (event_count) f->interrupted++;
    if (end - start > f->longest) f->longest = end - start;
    if (end - start != took && f->other_time++ < 2) {
        fprintf(stderr, "port check: %08x %s, call %lu: takes %llu cycles, ours %llu\n", f->address, f->name, f->calls,
                (unsigned long long)(end - start), (unsigned long long)took);
        if (!parted) show_parting(&to_the_end);
    }
    for (unsigned p = 0; p < PAGES; p++) {
        if (!(kr_ram_pages[p] | they_wrote[p])) continue;
        kr_ram_pages[p] = 1;                       /* whatever differed is copied before the next check */
        if (!memcmp(kr_ram + p * PAGE, twin + p * PAGE, PAGE)) continue;
        for (uint32_t o = p * PAGE; o < (p + 1u) * PAGE; o += 4) {
            uint32_t a = word_at(kr_ram, o), b = word_at(twin, o);
            uint32_t address = 0x8C000000u + o;
            if (!same(a, b) && !(o >= low && o < stack) && o != spare && !is_leftover(address) && !check_may_differ(f->address, address))
                differs("word", address, a, b);
        }
    }
    compare_words("the operand cache's byte", cache_theirs, cache_ours, sizeof kr_ocram);
    compare_registers(c, &mine);
    if (access_next < access_count) differs("number of accesses to the hardware", 0, access_count, access_next);
    if (event_next < event_count) differs("number of interrupts and timer events", 0, event_count, event_next);
    if (answer_next < answer_count) differs("number of calls of the boot ROM", 0, answer_count, answer_next);
    if (++compared % 200000 == 0) look_for_unmarked();
}

/* ---- the game's calls -------------------------------------------------------------------------------- */

#define USED_BYTES  4096u             /* a routine and those it calls hardly ever need more */
static int tidy;

/* Only on the stack that the game itself runs on: those of interrupts and tasks may be smaller. */
static void clear_used_stack(uint32_t pointer) {
    static uint32_t top;
    if (!kr_is_ram(pointer - 1u)) return;
    uint32_t end = ((pointer - 1u) & (RAM_BYTES - 1u)) + 1u;
    if (!top) top = end;
    if (end <= top && top - end < STACK_BYTES && end >= USED_BYTES) memset(kr_ram + end - USED_BYTES, 0, USED_BYTES);
}

/* ---- calls that the game would not make by itself ----------------------------------------------------------------- */

/* PORT_CHECK_CALL="5000 8c0790e0(8c078a20(37),1f4); 5100 ...": at the beginning of the 5,000th frame the game's routine at
 * that address is called, as if the game did it: here with what another one returns and a number. So a run gets to what
 * its player never does. Numbers are hexadecimal, but for the frame's; [x] is the word at x, which can be a routine's
 * address too (0 is not called), x + y a sum, x = y writes a word, x ? y does y only if x is not 0, and an argument with
 * an f in front is a float. What each comes to is said. */
static const char *calls;
static uint32_t frames, called_until;               /* frames that have begun, and those whose calls have been made */
static uint8_t *has_calls;                          /* whether a frame has any, for all up to the last that does */
static uint32_t last_with_calls;
static int is_calling;

static void find_calls(void) {
    for (int turn = 0; turn < 2; turn++) {
        for (const char *at = calls; at && *at;) {
            uint32_t when = (uint32_t)strtoul(at, NULL, 10);
            if (when > last_with_calls) last_with_calls = when;
            if (has_calls) has_calls[when] = 1;
            at = strchr(at, ';');
            if (at) at += strspn(at, "; ");
        }
        if (!turn && !(has_calls = calloc(last_with_calls + 1u, 1))) abort();
    }
}

/* PORT_CHECK_CALL=@FILE: there can be more of them than a variable of the environment has room for. */
static const char *contents_of(const char *path) {
    FILE *file = fopen(path, "rb");
    char *text = NULL;
    size_t size = 0;
    if (!file) {
        fprintf(stderr, "port check: cannot read %s\n", path);
        exit(2);
    }
    for (size_t room = 1 << 16, got;; room *= 2) {
        text = realloc(text, room);
        if (!text) abort();
        size += got = fread(text + size, 1, room - size - 1, file);
        if (size + 1 < room) break;
    }
    text[size] = 0;
    for (char *at = text; *at; at++) {
        if (*at == '\n') *at = ' ';                 /* a call on each line */
    }
    fclose(file);
    return text;
}

static uint32_t value(kr_ctx *c, const char **at);
static void skip(const char **at) { while (**at == ' ') ++*at; }
static uint32_t one_value(kr_ctx *c, const char **at) {
    char *end;
    uint32_t number;
    skip(at);
    if (**at == '[') {
        ++*at;
        uint32_t address = value(c, at);
        if (**at == ']') ++*at;
        number = kr_read32(c, address);
    } else {
        number = (uint32_t)strtoul(*at, &end, 16);
        *at = end;
    }
    if (**at != '(') return number;
    uint32_t arguments[4] = {0};
    float floats[4] = {0};
    unsigned count = 0, float_count = 0;
    do {
        ++*at;
        skip(at);
        if (**at == ')') break;
        if (**at == 'f' && float_count < 4) {
            floats[float_count++] = strtof(*at + 1, &end);
            *at = end;
        } else if (count < 4) {
            arguments[count++] = value(c, at);
        }
        skip(at);
    } while (**at == ',');
    if (**at == ')') ++*at;
    if (!number) return 0;
    memcpy(&c->r[4], arguments, sizeof arguments);
    for (int i = 0; i < 4; i++) kr_setf(c, 4 + i, floats[i]);
    kr_port_call(c, number);
    return c->r[0];
}
static uint32_t value(kr_ctx *c, const char **at) {
    uint32_t sum = one_value(c, at);
    for (skip(at); **at == '+'; skip(at)) {
        ++*at;
        sum += one_value(c, at);
    }
    return sum;
}
static uint32_t outcome(kr_ctx *c, const char **at) {
    uint32_t is = value(c, at);
    if (**at == '?') {
        ++*at;
        return is ? outcome(c, at) : 0;
    }
    if (**at == '=') {
        uint32_t to = is;
        ++*at;
        is = value(c, at);
        kr_write32(c, to, is);
    }
    return is;
}
static void make_calls(kr_ctx *c, uint32_t frame) {
    for (const char *at = calls; at && *at;) {
        char *end;
        unsigned long when = strtoul(at, &end, 10);
        const char *next = strchr(at, ';');
        if (when == frame) {
            kr_ctx before = *c;
            at = end;
            c->r[15] -= 64;                         /* The game may have something below its stack pointer. */
            uint32_t is = outcome(c, &at);
            fprintf(stderr, "port check: frame %u: %.*s: %08x\n", frame, next ? (int)(next - end) : (int)strlen(end), end, is);
            uint32_t sr = kr_get_sr(c);
            *c = before;
            if (kr_get_sr(c) != sr) kr_set_sr(c, kr_get_sr(&before));
        }
        at = next ? next + 1 : NULL;
        while (at && *at == ' ') at++;
    }
}

/* A frame begins where its routine is entered. While C runs instead of the original that can also be from another routine in C,
 * which does not come through here. So the headless runner watches it (KR_WATCH), and the linker sends that here first. */
static void new_frame(kr_ctx *c) {
    frames++;
    if (!has_calls || where != GAME) return;
    is_calling = 1;                                 /* and for those that began while something was compared */
    while (called_until < frames)
        if (++called_until <= last_with_calls && has_calls[called_until]) make_calls(c, called_until);
    is_calling = 0;
}
/* While something is compared nothing can be called in between, as the C would not know of it. So nothing is compared that may
 * last until a frame with calls begins, but for what these call themselves. */
static int is_waited_for(void) { return has_calls && !is_calling && frames < last_with_calls && has_calls[frames + 1u]; }
void __real_kr_trace_hit(uint32_t address, const kr_ctx *c);
void __wrap_kr_trace_hit(uint32_t address, kr_ctx *c);
void __wrap_kr_trace_hit(uint32_t address, kr_ctx *c) {
    if (tidy && address == check_frame) new_frame(c);
    __real_kr_trace_hit(address, c);
}
static void watch_frames(void) {
    const char *others = getenv("KR_WATCH");
    char frame[16], all[512];
    snprintf(frame, sizeof frame, "%08x", check_frame);
    if (!check_frame || (others && strstr(others, frame))) return;
    snprintf(all, sizeof all, "%s%s%s", others ? others : "", others && *others ? "," : "", frame);
    setenv("KR_WATCH", all, 1);
}

static const char *show;
static void show_call(const kr_ctx *c, const check_routine *f) {
    fprintf(stderr, "port check show: %08x in frame %u from %08x r4-7 %08x %08x %08x %08x fr4-7 %g %g %g %g at %u\n", f->address, frames, c->pr,
            c->r[4], c->r[5], c->r[6], c->r[7], kr_f(c, 4), kr_f(c, 5), kr_f(c, 6), kr_f(c, 7), (unsigned)(kr_cycles / KR_FRAME_CYCLES));
}

/* What a routine is for is often said by its second argument, a small number. The first 1,000 calls for each of those are
 * compared, and then one of so many. What such a call calls itself can be compared in all the others. */
static int is_well_known(check_routine *f, uint32_t kind) {
    uint16_t *compared_so_far = &f->of_kind[kind < 32 ? kind : 32];
    if (*compared_so_far >= 1000) return f->calls % every != 0;
    ++*compared_so_far;
    return 0;
}

void check_enter(kr_ctx *c, check_routine *f) {
    static int started;
    if (!started) {
        started = 1;
        memset(kr_ram_pages, 1, PAGES);
    }
    f->calls++;
    if (!tidy && (where == GAME || where == IN_ORIGINAL) && f->address == check_frame) new_frame(c);
    if (show) {
        char address[16];
        snprintf(address, sizeof address, "%08x", f->address);
        if (strstr(show, address)) show_call(c, f);
    }
    if (check_answers(c, f->address)) return;
    if (tidy) check_before(c, f->address);
    if (f->unset && where == IN_ORIGINAL) remember_given(c);
    if (tidy && f->unset && f->ours) f->ours(c);
    else if (where == IN_ORIGINAL || where == IN_EVENT || !f->ours || f->mode == OFF) f->original(c);
    else if (where == IN_OURS || f->mode == PLAY) f->ours(c);
    else if (is_waited_for() || is_well_known(f, c->r[5])) f->original(c);
    else compare(c, f);
    if (tidy) {
        clear_used_stack(c->r[15]);
        check_after(c, f->address);
    }
}

static void report(void);
__attribute__((constructor)) static void set_up(void) {
    const char *how = getenv("PORT_CHECK"), *only = getenv("PORT_CHECK_ONLY"), *one_in = getenv("PORT_CHECK_EVERY");
    show = getenv("PORT_CHECK_SHOW");
    calls = getenv("PORT_CHECK_CALL");
    if (calls && *calls == '@') calls = contents_of(calls + 1);
    if (calls && *calls) find_calls();
    if (!how) return;
    tidy = strcmp(how, "check") != 0;
    if (tidy) watch_frames();
    if (one_in && strtoul(one_in, NULL, 0)) every = strtoul(one_in, NULL, 0);
    kr_port_given = give;
    kr_port_given_room = give_room;
    twin = calloc(1, RAM_BYTES);
    before_event = calloc(1, RAM_BYTES);
    if (!twin || !before_event || atexit(report)) exit(1);
    kr_state_block("port-check-frames", &frames, sizeof frames, KR_STATE_REWIND_ONLY);     /* for calls by frame */
    kr_state_block("port-check-calls", &called_until, sizeof called_until, KR_STATE_REWIND_ONLY);
    for (uint32_t i = 0; i < check_count; i++) {
        char address[16];
        snprintf(address, sizeof address, "%08x", check_table[i].address);
        if (check_table[i].ours && (!only || !*only || strstr(only, address)))
            check_table[i].mode = !tidy ? check_table[i].waits ? OFF : CHECK : !strcmp(how, "play") ? PLAY : OFF;
        /* C only hears of events if all of it plays that is for whole runs. Otherwise they are the original library's. */
        if (check_table[i].ours && check_table[i].waits && check_table[i].mode != PLAY) kr_events_off = 1;
    }
}

/* One line for each routine in C, for check.py to add up, and one with every routine the game entered. */
static void report(void) {
    static int done;
    if (!twin || done) return;
    done = 1;
    for (uint32_t i = 0; i < check_count; i++) {
        const check_routine *f = &check_table[i];
        if (f->ours) fprintf(stderr, "port check total: %08x %s %lu %lu %lu %lu %lu %lu %lu %llu\n", f->address, f->name, f->calls,
                             f->compared, f->interrupted, f->wrong, f->other_time, f->other_stack, f->left, (unsigned long long)f->longest);
    }
    fprintf(stderr, "port check unmarked: %lu\nport check entered:", unmarked);
    for (uint32_t i = 0; i < check_count; i++)
        if (check_table[i].calls) fprintf(stderr, " %08x", check_table[i].address);
    fprintf(stderr, "\n");
}

#ifdef CHECK_COUNTS_LINES
void __gcov_dump(void);               /* how often each line of the port was played */
#define WRITE_COUNTS() __gcov_dump()
#else
#define WRITE_COUNTS() (void)0
#endif

/* The headless runner leaves with _Exit, which skips atexit: the linker sends it here first. */
void __real__Exit(int status) __attribute__((noreturn));
void __wrap__Exit(int status) __attribute__((noreturn));
void __wrap__Exit(int status) {
    report();
    fflush(stderr);
    WRITE_COUNTS();
    __real__Exit(status);
}
