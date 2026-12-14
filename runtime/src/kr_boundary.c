/* Run-time profile of the library boundary, for trace builds.
 *
 * KR_BOUNDARY=LOW:HIGH (hexadecimal, a game's own code range) turns it on. At the stop
 * the runner then lists:
 *
 *   call      every function outside the range that code inside it called or jumped to:
 *             how often, from how many places, the arguments of the first calls (with
 *             any string they point at), where it jumped on (a stub's real target), and
 *             which devices were touched while it was the innermost such call;
 *   callback  every function inside the range entered from outside it, including from
 *             interrupt handlers;
 *   direct    every function inside the range that touched a device itself.
 *
 * This is the worklist for replacing libraries. It shows which boundary functions a run
 * really uses, what they are given, which device model each one leans on, and where the
 * game's own code reaches hardware with no library in between.
 *
 * How it knows where it is: KR_ENTER reports each function entry and KR_BACK each place
 * a call comes back to, so the function being run is always known. A change of side at
 * an entry opens a frame that remembers R15; a return to the other side at that R15, or
 * anything running above it, closes the frame. A boundary function that jumps on with
 * R15 and PR untouched is a stub, and the frame passes to its target. Device accesses
 * are charged to the innermost open call.
 *
 * Interrupts: a handler runs on the interrupted stack, and a system library may finish
 * its work after the return-from-exception, still before the interrupted code goes on.
 * So an interrupt lasts, for this profile, from its delivery until execution is back at
 * the interrupted address with the interrupted stack pointer. Everything in between is
 * counted apart and leaves the frames alone.
 * The profile observes and prints; it changes nothing the program can see.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#ifdef KR_TRACE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS 2048u               /* open addressing by function address */
#define SAMPLES 3u
#define CALLERS 8u
#define DEPTH 64u

enum { CALL, CALLBACK, DIRECT, KINDS };
static const char *const kind_names[KINDS] = { "call", "callback", "direct" };

static const char *const device_names[KR_DEV_COUNT] = {
    "sysinfo", "romfont", "flash-call", "gdrom-call", "gdrom-sectors", "system", "maple", "gdrom-reg",
    "sound-reg", "sound-ram", "pvr", "ta-poly", "ta-yuv", "ta-tex", "vram", "holly", "timer", "clock",
    "sq-control", "cache-control", "sh4", "flash", "other"
};

typedef struct {
    uint32_t address, tail, via;
    uint8_t kind, used;
    uint64_t calls, from_irq, devices[KR_DEV_COUNT];
    uint32_t callers[CALLERS];
    unsigned n_callers, n_samples;
    struct { uint32_t pr, r[4]; char text[4][28]; } samples[SAMPLES];
} entry;

static entry table[SLOTS];
static unsigned used;
static uint32_t low, high, current;
static uint64_t irq_devices[KR_DEV_COUNT], outside[KR_DEV_COUNT], dropped, overflow;
int kr_boundary_on;

static struct { entry *e; uint32_t pr, sp; } stack[DEPTH];
static unsigned depth;

#define NESTED 16u
static struct { uint32_t pc, sp; } interrupted[NESTED];
static unsigned nested;
static uint64_t interrupts, lost_interrupts;

static int inside(uint32_t a) { return a >= low && a < high; }

static entry *find(uint32_t address, unsigned kind) {
    unsigned slot = ((address >> 1) * 3u + kind) % SLOTS;
    for (unsigned i = 0; i < SLOTS; i++) {
        entry *e = &table[(slot + i) % SLOTS];
        if (e->used && e->address == address && e->kind == kind) return e;
        if (!e->used) {
            if (used == SLOTS - 1) break;
            used++;
            e->used = 1;
            e->address = address;
            e->kind = (uint8_t)kind;
            return e;
        }
    }
    dropped++;
    return NULL;
}

/* A short printable string at a RAM address, for recognising names in arguments. */
static void text_at(uint32_t a, char *out, size_t size) {
    out[0] = 0;
    if (!kr_is_ram(a)) return;
    uint32_t off = a & 0x00FFFFFFu;
    size_t n = 0;
    while (n + 1 < size && off + n < (16u << 20)) {
        unsigned char ch = kr_ram[off + n];
        if (ch < 0x20 || ch > 0x7E || ch == '"' || ch == '\\') break;
        out[n++] = (char)ch;
    }
    if (n < 4) n = 0;                               /* shorter runs are mostly chance */
    else if (n + 1 < size && off + n < (16u << 20) && kr_ram[off + n] != 0) n = 0;   /* not terminated */
    out[n] = 0;
}

static void record(entry *e, const kr_ctx *c) {
    e->calls++;
    unsigned i = 0;
    while (i < e->n_callers && e->callers[i] != c->pr) i++;
    if (i == e->n_callers && e->n_callers < CALLERS) e->callers[e->n_callers++] = c->pr;
    if (e->n_samples < SAMPLES) {
        unsigned n = e->n_samples++;
        e->samples[n].pr = c->pr;
        for (unsigned k = 0; k < 4; k++) {
            e->samples[n].r[k] = c->r[4 + k];
            text_at(c->r[4 + k], e->samples[n].text[k], sizeof e->samples[n].text[k]);
        }
    }
}

void kr_boundary_interrupt(uint32_t pc, uint32_t sp) {
    interrupts++;
    if (nested == NESTED) {                            /* handlers that never came back: start over */
        lost_interrupts += nested;
        nested = 0;
    }
    interrupted[nested].pc = pc;
    interrupted[nested].sp = sp;
    nested++;
}

/* Execution continues at target: is that the interrupted code going on? */
void kr_boundary_resume(uint32_t target, const kr_ctx *c) {
    if (nested && target == interrupted[nested - 1].pc && c->r[15] == interrupted[nested - 1].sp) nested--;
}

void kr_boundary_enter(uint32_t address, const kr_ctx *c) {
    kr_boundary_resume(address, c);                    /* a jump straight back to an interrupted entry */
    if (nested) {
        if (inside(address) && !inside(c->pr)) {       /* a handler reaches into the game */
            entry *e = find(address, CALLBACK);
            if (e) { e->from_irq++; record(e, c); }
        }
        return;
    }
    uint32_t sp = c->r[15], from = current;
    current = address;
    while (depth && sp > stack[depth - 1].sp) depth--;                     /* running above it: gone */
    if (address == from && depth && stack[depth - 1].e->address == address && sp == stack[depth - 1].sp &&
        c->pr == stack[depth - 1].pr)
        return;                          /* entered again after an interrupt at its first instruction */
    int to_game = inside(address);
    if (depth && !to_game && stack[depth - 1].e->kind == CALL && from == stack[depth - 1].e->address &&
        sp == stack[depth - 1].sp && c->pr == stack[depth - 1].pr) {
        /* The open boundary call jumped on with its stack and return address untouched. */
        entry *stub = stack[depth - 1].e, *e = find(address, CALL);
        if (!stub->tail) stub->tail = address;
        if (e) {
            if (!e->via) e->via = stub->address;
            record(e, c);
            stack[depth - 1].e = e;
        }
        return;
    }
    if (inside(from) == to_game) return;                                   /* stays on one side */
    entry *e = find(address, to_game ? CALLBACK : CALL);
    if (!e) return;
    record(e, c);
    if (depth == DEPTH) { overflow++; return; }
    stack[depth].e = e;
    stack[depth].pr = c->pr;
    stack[depth].sp = sp;
    depth++;
}

void kr_boundary_back(uint32_t function, const kr_ctx *c) {
    if (nested) return;
    uint32_t sp = c->r[15];
    int game = inside(function);
    current = function;
    /* A frame ends when its caller's side runs again at the entry stack pointer. */
    while (depth && (sp > stack[depth - 1].sp ||
                     (sp == stack[depth - 1].sp && (stack[depth - 1].e->kind == CALLBACK) != game)))
        depth--;
}

void kr_boundary_add(unsigned device, uint64_t n) {
    if (device >= KR_DEV_COUNT) return;
    if (nested) { irq_devices[device] += n; return; }
    if (depth && stack[depth - 1].e->kind == CALL) { stack[depth - 1].e->devices[device] += n; return; }
    if (inside(current)) {
        entry *e = find(current, DIRECT);
        if (e) { e->calls += n; e->devices[device] += n; }
        return;
    }
    outside[device] += n;
}

/* A store-queue flush knows its instruction, so the function is taken from that. */
void kr_boundary_flush(uint32_t pc, unsigned device) {
    if (pc && inside(pc) && !nested && !(depth && stack[depth - 1].e->kind == CALL)) {
        entry *e = find(inside(current) ? current : pc, DIRECT);
        if (e) { e->calls++; e->devices[device]++; }
        return;
    }
    kr_boundary_add(device, 1);
}

int kr_boundary_configure(const char *range) {
    if (!range) return 1;
    char *end;
    unsigned long long a = strtoull(range, &end, 16);
    if (end == range || *end != ':') return 0;
    const char *second = end + 1;
    unsigned long long b = strtoull(second, &end, 16);
    if (end == second || *end || a >= b || b > 0xFFFFFFFFull || (a & 1) || (b & 1)) return 0;
    low = (uint32_t)a;
    high = (uint32_t)b;
    kr_boundary_on = 1;
    return 1;
}

static int by_kind_address(const void *left, const void *right) {
    const entry *a = *(const entry *const *)left, *b = *(const entry *const *)right;
    if (a->kind != b->kind) return (int)a->kind - (int)b->kind;
    return (a->address > b->address) - (a->address < b->address);
}

static void print_devices(const uint64_t *counts) {
    int any = 0;
    for (unsigned d = 0; d < KR_DEV_COUNT; d++)
        if (counts[d]) {
            fprintf(stderr, "%s%s:%llu", any ? "," : "", device_names[d], (unsigned long long)counts[d]);
            any = 1;
        }
    if (!any) fputc('-', stderr);
}

void kr_boundary_report(void) {
    if (!kr_boundary_on) return;
    static const entry *order[SLOTS];
    unsigned n = 0;
    for (unsigned i = 0; i < SLOTS; i++)
        if (table[i].used) order[n++] = &table[i];
    qsort(order, n, sizeof *order, by_kind_address);
    fprintf(stderr, "katana-recomp: boundary range=%08x:%08x entries=%u dropped=%llu overflow=%llu "
            "interrupts=%llu unfinished=%llu\n", low, high, n, (unsigned long long)dropped,
            (unsigned long long)overflow, (unsigned long long)interrupts,
            (unsigned long long)(lost_interrupts + nested));
    for (unsigned i = 0; i < n; i++) {
        const entry *e = order[i];
        fprintf(stderr, "katana-recomp: boundary %s %08x calls=%llu irq=%llu callers=%u%s tail=%08x via=%08x devices=",
                kind_names[e->kind], e->address, (unsigned long long)e->calls, (unsigned long long)e->from_irq,
                e->n_callers, e->n_callers == CALLERS ? "+" : "", e->tail, e->via);
        print_devices(e->devices);
        fputc('\n', stderr);
        for (unsigned s = 0; s < e->n_samples; s++) {
            fprintf(stderr, "katana-recomp: boundary   sample %08x pr=%08x", e->address, e->samples[s].pr);
            for (unsigned k = 0; k < 4; k++) {
                fprintf(stderr, " r%u=%08x", 4 + k, e->samples[s].r[k]);
                if (e->samples[s].text[k][0]) fprintf(stderr, "\"%s\"", e->samples[s].text[k]);
            }
            fputc('\n', stderr);
        }
    }
    fprintf(stderr, "katana-recomp: boundary interrupt devices=");
    print_devices(irq_devices);
    fprintf(stderr, "\nkatana-recomp: boundary unowned devices=");
    print_devices(outside);
    fputc('\n', stderr);
}

#else
typedef int kr_boundary_unused;      /* a translation unit must declare something */
#endif
