/* katana-recomp: calls every function of a made-up executable with random registers and memory, and prints what comes of each
 * (check_translator in tools/test_runtime.py). It is built twice: with the C that tools/recompile.py makes, and with the translator.
 *
 *     translate_run EXECUTABLE ENTRIES SEED TIMES FIRST OTHER
 *
 * ENTRIES is a file with their addresses, FIRST the lowest of them, and OTHER the one that native_other stands for.
 *
 *     translate_run EXECUTABLES
 *
 * says which functions the translator finds in each of them. The file has the address of one, its size and its bytes, and so on.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr/kr_state.h"
#include "kr_host.h"
#ifdef KR_TRANSLATES
#include "kr_sh4.h"
#include "kr_translate.h"
#else
extern const kr_fn_entry originals[];                   /* the recompiled routines of those that C has replaced */
static void kr_translated(kr_ctx *c, uint32_t address) {
    const kr_fn_entry *o = originals;
    while (o->addr != address) o++;
    o->fn(c);
}
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void kr_runtime_init(void);

enum { BASE = 0x8C010000u, WORK = 0x00800000u, WORK_BYTES = 0x4000u };
static uint64_t seed;
static uint32_t any(void) {                             /* xorshift64* */
    seed ^= seed >> 12;
    seed ^= seed << 25;
    seed ^= seed >> 27;
    return (uint32_t)(seed * UINT64_C(0x2545F4914F6CDD1D) >> 32);
}
static uint32_t some_float(void) {
    static const uint32_t special[] = {0, 0x80000000u, 0x3F800000u, 0x7F800000u, 0xFF800000u, 0x4F000000u, 0xCF000000u, 0x4EFFFFFFu, 0x00000001u,
                                       0x7F7FFFFFu, 0x47000000u, 0xC1200000u};
    uint32_t v = any();
    if (v % 4u == 0) return special[any() % (sizeof special / sizeof *special)];
    return (v & 0x807FFFFFu) | (96u + any() % 64u) << 23;
}

/* A number that nobody knows the sign or the rest of: compilers put two of them in the order they like. */
static uint32_t plain(uint32_t f) { return (f & 0x7F800000u) == 0x7F800000u && f & 0x007FFFFFu ? 0x7FC00000u : f; }

static uint64_t mix(uint64_t h, uint32_t v) { return (h ^ v) * UINT64_C(0x100000001B3); }

/* What some of the functions wait for */
static void vblank(kr_ctx *c) { kr_write32(c, 0x8C000000u + WORK + 0x3FF0u, kr_read32(c, 0x8C000000u + WORK + 0x3FF0u) + 1u); }

/* Some are in C */
void native_one(kr_ctx *c);
void native_one(kr_ctx *c) {
    c->r[0] ^= c->r[3];
    c->r[2] += 0x1234u;
    c->t ^= 1u;
}
static uint32_t others;                                 /* the address of this one, which does what the game's own did, and more */
void native_other(kr_ctx *c);
void native_other(kr_ctx *c) {
    kr_write32(c, 0x8C000000u + WORK + 0x20u, c->r[1]);
    kr_translated(c, others);
    c->r[4] ^= 0x55u;
}

static kr_ctx context;
static void prepare(uint64_t number) {
    static const uint32_t limits[] = {0, 1, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0x8000u, 0xFFFF7FFFu, 0xFFFFFFE0u};
    kr_ctx *c = &context;
    seed = number;
    memset(c, 0, sizeof *c);
    for (int i = 0; i < 16; i++) {
        uint32_t v = any();
        c->r[i] = v % 8u == 0 ? limits[any() % 8u] : v % 8u == 1 ? any() % 64u : any();
    }
    for (int i = 0; i < 8; i++) c->rbank[i] = any();
    c->r[14] = 1u + any() % 5u;                         /* It counts in loops. */
    c->r[15] = 0x8D000000u - 0x100u;
    c->t = any() & 1u;
    c->q = any() & 1u;
    c->m = any() & 1u;
    c->s = any() & 1u;
    c->gbr = 0x8C000000u + WORK + 0x1000u;
    c->mach = any();
    c->macl = any();
    c->fpul = any() % 2u ? some_float() : any();
    for (int i = 0; i < 16; i++) c->fr[i] = some_float();
    for (int i = 0; i < 16; i++) c->xf[i] = some_float();
    c->sr = KR_SR_MD | KR_SR_BL | KR_SR_IMASK;
    c->vbr = 0x8C00F400u;
    kr_set_fpscr(c, 0x00040000u | (any() & (KR_FPSCR_PR | KR_FPSCR_SZ | 1u)));
    for (uint32_t i = 0; i < WORK_BYTES; i += 4) {
        uint32_t v = any() % 2u ? some_float() : any();
        memcpy(kr_ram + WORK + i, &v, 4);
    }
    memset(kr_ram + 0x00FFF000u, 0, 0x1000);            /* the stack. PR comes from there, and 0 is where it ends. */
    for (uint32_t i = 0; i < sizeof kr_ocram; i++) kr_ocram[i] = (uint8_t)any();
    kr_write32(c, 0xFF00001Cu, 0x00000021u);            /* The operand cache is memory as well. */
    kr_write32(c, 0xFF000038u, 0x0000000Cu);            /* Store queues go to main memory. */
    kr_write32(c, 0xFF00003Cu, 0x0000000Cu);
    memset(kr_ram_pages, 0, 4096);
}

static void tell(uint32_t entry, long time, uint64_t before) {
    const kr_ctx *c = &context;
    uint64_t h = 0;
    for (int i = 0; i < 16; i++) h = mix(h, c->r[i]);
    printf("%08x %ld: %llu cycles, r %016llx", entry, time, (unsigned long long)(kr_cycles - before), (unsigned long long)h);
    h = mix(mix(mix(mix(0, c->t), c->q), c->m), c->s);
    h = mix(mix(mix(mix(h, c->sr), c->gbr), c->mach), c->macl);
    h = mix(mix(mix(h, c->pr), c->fpscr), plain(c->fpul));
    printf(", system %016llx", (unsigned long long)h);
    h = 0;
    for (int i = 0; i < 16; i++) h = mix(mix(h, plain(c->fr[i])), plain(c->xf[i]));
    for (int i = 0; i < 16; i++) h = mix(h, plain(c->sq[i]));
    printf(", floats %016llx", (unsigned long long)h);
    h = 0;
    for (uint32_t i = WORK; i < 0x01000000u; i += 4) {  /* the work area, and the stack */
        uint32_t v;
        if (i == WORK + WORK_BYTES) i = 0x00FFF000u;
        memcpy(&v, kr_ram + i, 4);
        h = mix(h, plain(v));
    }
    for (uint32_t i = 0; i < sizeof kr_ocram; i += 4) {
        uint32_t v;
        memcpy(&v, kr_ocram + i, 4);
        h = mix(h, plain(v));
    }
    for (unsigned i = 0; i < 4096; i++) h = mix(h, kr_ram_pages[i]);
    printf(", memory %016llx\n", (unsigned long long)h);
}

#ifdef KR_TRANSLATES
/* The functions of an executable, as tools/test_runtime.py has them from recomp/sh4/analysis.py */
static int tell_functions(const uint8_t *data, uint32_t bytes, uint32_t base) {
    kr_sh4_program p;
    if (!kr_sh4_discover(&p, data, bytes, base)) return 0;
    printf("executable at %x\n", base);
    for (uint32_t i = 0; i < p.function_count; i++) {
        const kr_sh4_function *g = &p.functions[i];
        printf("%08x", g->entry);
        for (uint32_t k = 0; k < g->count; k++) printf(" %x", p.instructions[g->first + k]);
        for (uint32_t k = 0; k < g->count; k++) {       /* in order of the jumps */
            const kr_sh4_table *t = kr_sh4_table_of(&p, g, p.instructions[g->first + k]);
            if (!t) continue;
            printf(" %s %x", t->size == 4 ? "whole" : "table", t->jump);
            for (uint32_t j = 0; j < t->count; j++) printf(" %x", p.targets[t->first + j]);
        }
        printf("\n");
    }
    for (uint32_t i = 0; i < p.bytes; i++)
        if (p.written[i]) printf("written %x\n", base + i);
    kr_sh4_forget(&p);
    return 1;
}
static int tell_all(FILE *f) {
    uint32_t head[2];
    while (fread(head, sizeof head, 1, f) == 1) {
        uint8_t *data = malloc(head[1]);                /* as large as it is, so that a tool can see what is read beside it */
        if (!data || fread(data, 1, head[1], f) != head[1] || !tell_functions(data, head[1], head[0])) return 1;
        free(data);
    }
    return 0;
}
#endif

int main(int argc, char **argv) {
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f) return 2;
#ifdef KR_TRANSLATES
    if (argc == 2) return tell_all(f);
#endif
    if (argc != 7) return 2;
    others = (uint32_t)strtoul(argv[6], NULL, 16);
    kr_runtime_init();
    FILE *list = fopen(argv[2], "r");
    if (!list) return 2;
    uint32_t bytes = (uint32_t)fread(kr_ram + (BASE & 0xFFFFFFu), 1, 1u << 20, f), entry;
    fclose(f);
#ifdef KR_TRANSLATES
    if (!kr_translate(kr_ram + (BASE & 0xFFFFFFu), bytes, BASE, kr_replaced, kr_replaced_count)) {
        fprintf(stderr, "%s\n", kr_translate_error());
        return 1;
    }
#endif
    printf("%u functions, %u places to go on at\n", kr_fn_count, kr_continuation_count);
    uint64_t tables = 0;
    for (uint32_t i = 0; i < kr_fn_count; i++) tables = mix(tables, kr_fn_table[i].addr);
    for (uint32_t i = 0; i < kr_continuation_count; i++) tables = mix(tables, kr_continuation_table[i].addr);
    printf("tables %016llx, %u bytes\n", (unsigned long long)tables, bytes);
    static const kr_host host = {.vblank = vblank};
    kr_host_attach(&host);
    const uint64_t first = (strtoull(argv[3], NULL, 10) + 1u) * UINT64_C(0x9E3779B97F4A7C15);
    const long times = strtol(argv[4], NULL, 10);
    while (fscanf(list, "%x", &entry) == 1) {
        for (long time = 0; time < times; time++) {
            prepare(first ^ (uint64_t)entry << 20 ^ (uint64_t)time);
            uint64_t before = kr_cycles;
            kr_call(&context, entry);
            tell(entry, time, before);
        }
    }
    /* and in the middle, as after an interrupt */
    for (uint32_t i = 0; i < kr_continuation_count; i++) {
        entry = kr_continuation_table[i].addr;
        if (entry < strtoul(argv[5], NULL, 16)) continue;               /* one of those that call all others */
        for (long time = 0; time < times; time += 4) {
            prepare(first ^ (uint64_t)entry << 20 ^ (uint64_t)time);
            /* A loop that waits for a word to change would wait for ever if it stood somewhere else, or if both were 0. */
            for (int r = 1; r < 13; r++) context.r[r] = 0x8C000000u + WORK + 0x300u + (any() & 0x2FF8u);
            uint64_t before = kr_cycles;
            context.resume = entry;
            kr_go_on(&context);
            tell(entry, time, before);
        }
    }
    return 0;
}
