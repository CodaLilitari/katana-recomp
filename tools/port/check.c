/* Checks a port against the recompiled game, call by call.
 *
 * A build with this file wraps every routine of the game's own. When one that is in C is called,
 * the recompiled one runs first, as it always does. Then ours runs from the same start, in a second
 * copy of main memory, and the two are compared: every word of every page that either wrote, the
 * operand cache's memory, the store queues, what was sent to the tile accelerator, every access to
 * the hardware in order, the registers a caller may still use, and the cycles taken. Ours never
 * reaches the hardware: it is given what the original was given. Interrupts that came during the
 * original come at the same moments again, as what their handlers wrote. The game goes on from
 * the original's work, so checking does not change a run.
 *
 * Not compared: what is thrown away. That is the stack below its pointer, and what is left in
 * the registers a routine need not keep, unless some caller reads it as a result (flow.py).
 *
 *     PORT_CHECK        check, or play: ours instead of the original, or original
 *     PORT_CHECK_ONLY   addresses with commas: only these are checked
 *     PORT_CHECK_EVERY  N: after a routine's first 20,000 calls, compare one in N
 *
 * play and original are for two runs that are then compared frame by frame. Both clear the stack that a
 * routine has used once it returns: what lies there differs, and shows up again where a later routine
 * leaves a part of its own variables unset.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "check.h"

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
    uint32_t address, value[8], took;
    uint8_t size, write;
} *accesses;
static uint32_t access_count, access_room, access_next;

static void remember(uint32_t address, unsigned size, int write, const uint32_t *value, uint32_t took) {
    if (access_count == access_room) {
        access_room = access_room ? 2 * access_room : 1024;
        accesses = realloc(accesses, access_room * sizeof *accesses);
        if (!accesses) exit(1);
    }
    struct access *a = &accesses[access_count++];
    *a = (struct access){.address = address, .took = took, .size = (uint8_t)size, .write = (uint8_t)write};
    memcpy(a->value, value, size > 4 ? size : 4);
}

/* Ours does the same now: gives what the original read, and takes as long. */
static uint32_t repeat(uint32_t address, unsigned size, int write, const uint32_t *value) {
    static const char *const what[2] = {"read of hardware at", "write to hardware at"};
    const struct access *a = access_next < access_count ? &accesses[access_next] : NULL;
    access_next++;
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

/* The linker sends every access here that is not plainly main memory (check.py). */
static uint32_t reach(kr_ctx *c, uint32_t a, unsigned size, int write, uint32_t v) {
    int hardware = !kr_is_ram(a) && !KR_IN_CACHE_RAM(a) && !KR_IN_STORE_QUEUES(a);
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

/* ---- interrupts ------------------------------------------------------------------------------------- */

/* What came during the original: when it was noticed, when the routine went on, and the words of
 * main memory that the handler changed, or another of the game's tasks that it woke. */
static struct event { uint64_t from, to; uint32_t first, count; } *events;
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

static void original_event(kr_ctx *c, uint32_t pc) {
    if (event_count == event_room) {
        event_room = event_room ? 2 * event_room : 64;
        events = realloc(events, event_room * sizeof *events);
        if (!events) exit(1);
    }
    struct event *e = &events[event_count++];
    *e = (struct event){.from = kr_cycles, .first = change_count};
    for (unsigned p = 0; p < PAGES; p++) {
        they_wrote[p] |= kr_ram_pages[p];
        if (they_wrote[p]) memcpy(before_event + p * PAGE, kr_ram + p * PAGE, PAGE);
    }
    memset(kr_ram_pages, 0, PAGES);
    where = IN_EVENT;
    kr_port_event_at(c, pc);                       /* it comes back, so the original need not unwind */
    where = IN_ORIGINAL;
    note_changes();
    e->count = change_count - e->first;
    e->to = kr_cycles;
}

static void our_event(void) {
    const struct event *e = event_next < event_count ? &events[event_next] : NULL;
    if (!e || kr_cycles != e->from)
        differs("moment of an interrupt or timer event", event_next, e ? (uint32_t)e->from : 0, (uint32_t)kr_cycles);
    if (e) {
        for (uint32_t i = 0; i < e->count; i++) {
            const struct change *w = &changes[e->first + i];
            memcpy(kr_ram + w->offset, &w->value, 4);
            kr_ram_pages[w->offset / PAGE] = 1;
        }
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

/* ---- one call -------------------------------------------------------------------------------------- */

static void compare_registers(const kr_ctx *c, const kr_ctx *mine) {
    for (unsigned r = 8; r < 16; r++)
        if (c->r[r] != mine->r[r]) differs("register r", r, c->r[r], mine->r[r]);
    for (unsigned r = 12; r < 16; r++)
        if (!same(c->fr[r], mine->fr[r])) differs("register fr", r, c->fr[r], mine->fr[r]);
    for (unsigned r = 0; r < 2; r++) {
        if (now->reads >> r & 1 && c->r[r] != mine->r[r]) differs("result r", r, c->r[r], mine->r[r]);
        if (now->reads >> (2 + r) & 1 && !same(c->fr[r], mine->fr[r])) differs("result fr", r, c->fr[r], mine->fr[r]);
    }
    if (c->fpscr != mine->fpscr) differs("fpscr", 0, c->fpscr, mine->fpscr);
    if (c->sr != mine->sr) differs("sr", 0, c->sr, mine->sr);
    if (c->gbr != mine->gbr) differs("gbr", 0, c->gbr, mine->gbr);
    if (c->macl != mine->macl) differs("macl", 0, c->macl, mine->macl);
    if (c->mach != mine->mach) differs("mach", 0, c->mach, mine->mach);
    compare_words("the store queues' byte", c->sq, mine->sq, sizeof c->sq);
    if (now->reads & READS_MATRIX) compare_words("the matrix's byte", c->xf, mine->xf, sizeof c->xf);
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
    access_count = access_next = event_count = event_next = change_count = 0;
    now = f;

    where = IN_ORIGINAL;
    f->original(c);
    where = GAME;
    for (unsigned p = 0; p < PAGES; p++) they_wrote[p] |= kr_ram_pages[p];
    uint64_t end = kr_cycles, event = kr_next_event;
    uint8_t *real = kr_ram;
    memset(kr_ram_pages, 0, PAGES);
    memcpy(cache_theirs, kr_ocram, sizeof kr_ocram);
    memcpy(kr_ocram, cache_before, sizeof kr_ocram);
    memcpy(targets_theirs, queue_targets(), sizeof targets_theirs);
    memcpy(queue_targets(), targets_before, sizeof targets_before);

    where = IN_OURS;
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
    if (end - start != took && f->other_time++ < 2)
        fprintf(stderr, "port check: %08x %s, call %lu: takes %llu cycles, ours %llu\n", f->address, f->name, f->calls,
                (unsigned long long)(end - start), (unsigned long long)took);
    for (unsigned p = 0; p < PAGES; p++) {
        if (!(kr_ram_pages[p] | they_wrote[p])) continue;
        kr_ram_pages[p] = 1;                       /* whatever differed is copied before the next check */
        if (!memcmp(kr_ram + p * PAGE, twin + p * PAGE, PAGE)) continue;
        for (uint32_t o = p * PAGE; o < (p + 1u) * PAGE; o += 4) {
            uint32_t a = word_at(kr_ram, o), b = word_at(twin, o);
            if (!same(a, b) && !(o >= low && o < stack) && !check_may_differ(f->address, 0x8C000000u + o))
                differs("word", 0x8C000000u + o, a, b);
        }
    }
    compare_words("the operand cache's byte", cache_theirs, cache_ours, sizeof kr_ocram);
    compare_registers(c, &mine);
    if (access_next < access_count) differs("number of accesses to the hardware", 0, access_count, access_next);
    if (event_next < event_count) differs("number of interrupts and timer events", 0, event_count, event_next);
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

void check_enter(kr_ctx *c, check_routine *f) {
    static int started;
    if (!started) {
        started = 1;
        memset(kr_ram_pages, 1, PAGES);
    }
    f->calls++;
    if (where == IN_ORIGINAL || where == IN_EVENT || !f->ours || f->mode == OFF) f->original(c);
    else if (where == IN_OURS || f->mode == PLAY) f->ours(c);
    else if (f->compared >= 20000 && f->calls % every) f->original(c);
    else compare(c, f);
    if (tidy) clear_used_stack(c->r[15]);
}

static void report(void);
__attribute__((constructor)) static void set_up(void) {
    const char *how = getenv("PORT_CHECK"), *only = getenv("PORT_CHECK_ONLY"), *one_in = getenv("PORT_CHECK_EVERY");
    if (!how) return;
    tidy = strcmp(how, "check") != 0;
    if (one_in && strtoul(one_in, NULL, 0)) every = strtoul(one_in, NULL, 0);
    twin = calloc(1, RAM_BYTES);
    before_event = calloc(1, RAM_BYTES);
    if (!twin || !before_event || atexit(report)) exit(1);
    for (uint32_t i = 0; i < check_count; i++) {
        char address[16];
        snprintf(address, sizeof address, "%08x", check_table[i].address);
        if (!check_table[i].ours || (only && *only && !strstr(only, address))) continue;
        check_table[i].mode = !tidy ? CHECK : !strcmp(how, "play") ? PLAY : OFF;
    }
}

/* One line for each routine in C, for check.py to add up, and one with every routine the game entered. */
static void report(void) {
    static int done;
    if (!twin || done) return;
    done = 1;
    for (uint32_t i = 0; i < check_count; i++) {
        const check_routine *f = &check_table[i];
        if (f->ours) fprintf(stderr, "port check total: %08x %s %lu %lu %lu %lu %lu %llu\n", f->address, f->name, f->calls,
                             f->compared, f->interrupted, f->wrong, f->other_time, (unsigned long long)f->longest);
    }
    fprintf(stderr, "port check unmarked: %lu\nport check entered:", unmarked);
    for (uint32_t i = 0; i < check_count; i++)
        if (check_table[i].calls) fprintf(stderr, " %08x", check_table[i].address);
    fprintf(stderr, "\n");
}

/* The headless runner leaves with _Exit, which skips atexit: the linker sends it here first. */
void __real__Exit(int status) __attribute__((noreturn));
void __wrap__Exit(int status) __attribute__((noreturn));
void __wrap__Exit(int status) {
    report();
    fflush(stderr);
    __real__Exit(status);
}
