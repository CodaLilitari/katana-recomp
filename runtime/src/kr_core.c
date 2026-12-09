/* katana-recomp runtime core: memory outside main RAM, the store queues, dispatch,
 * status and FPU control registers.
 *
 * This is the first, minimal version: enough for generated code to link and run
 * headless. Hardware blocks are plain storage here; the library replacements and the
 * tile-accelerator translator take over the parts a game actually uses.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>

uint8_t *kr_ram;
static uint8_t *kr_vram;        /* 8 MB */
static uint8_t *kr_aica_ram;    /* 2 MB */
static uint8_t *kr_p4;           /* on-chip registers 0xFF000000-0xFFFFFFFF as plain storage (16 MB, sparse) */
static uint32_t kr_holly[0x1000];   /* 0x005F6800-0x005F9FFF */

extern const kr_fn_entry kr_fn_table[];
extern const uint32_t kr_fn_count;

/* Called for every 32-byte store-queue flush that lands in the tile accelerator FIFO. */
__attribute__((weak)) void kr_ta_write(kr_ctx *c, uint32_t phys, const uint32_t data[8]) {
    (void)c; (void)phys; (void)data;
}

void kr_runtime_init(void) {
    kr_ram = calloc(1, 16u << 20);
    kr_vram = calloc(1, 8u << 20);
    kr_aica_ram = calloc(1, 2u << 20);
    kr_p4 = calloc(1, 16u << 20);
    if (!kr_ram || !kr_vram || !kr_aica_ram || !kr_p4) {
        fprintf(stderr, "katana-recomp: out of memory\n");
        exit(1);
    }
}

static void warn_once(const char *what, uint32_t a) {
    static uint32_t seen[256];
    static unsigned n;
    for (unsigned i = 0; i < n; i++)
        if (seen[i] == (a & ~0xFFu)) return;
    if (n < 256) seen[n++] = a & ~0xFFu;
    fprintf(stderr, "katana-recomp: unhandled %s at %08x\n", what, a);
}

static uint8_t kr_scratch[8];   /* sink for cache-array writes */

/* Map an address outside main RAM to backing storage, or NULL. */
static uint8_t *backing(uint32_t a, uint32_t size) {
    if (a >= 0xFF000000u) return kr_p4 + (a & 0x00FFFFFFu);
    if (a >= 0xF0000000u && a < 0xF8000000u) { memset(kr_scratch, 0, sizeof kr_scratch); return kr_scratch; }
    if (a >= 0xE0000000u) return NULL;
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x04000000u && p < 0x08000000u) return kr_vram + (p & 0x007FFFFFu);   /* both paths, simplified */
    if (p >= 0x00800000u && p < 0x00A00000u) return kr_aica_ram + (p & 0x001FFFFFu);
    if (p >= 0x005F6800u && p + size <= 0x005FA000u) return (uint8_t *)kr_holly + (p - 0x005F6800u);
    return NULL;
}

static uint32_t sq_index(uint32_t a) { return ((a >> 5) & 1u) * 8u + ((a >> 2) & 7u); }

uint8_t kr_read8_slow(kr_ctx *c, uint32_t a) {
    (void)c;
    uint8_t *p = backing(a, 1);
    if (p) return *p;
    warn_once("read8", a);
    return 0;
}

uint16_t kr_read16_slow(kr_ctx *c, uint32_t a) {
    (void)c;
    uint8_t *p = backing(a, 2);
    if (p) { uint16_t v; memcpy(&v, p, 2); return v; }
    warn_once("read16", a);
    return 0;
}

/* ---- PowerVR2 registers that start-up code polls ------------------------------------------
 * Minimal behaviour so library start-up can proceed headless; the tile-accelerator
 * translator and the frame loop will own these properly. */
static uint32_t spg_line;

static int pvr_read(uint32_t p, uint32_t *out) {
    switch (p) {
    case 0x005F810Cu: {                     /* SPG_STATUS: scanline, blank and vsync bits */
        spg_line = (spg_line + 7u) % 525u;
        uint32_t v = spg_line;
        if (spg_line >= 480u) v |= (1u << 13) | (1u << 11);
        *out = v;
        return 1;
    }
    case 0x005F8144u: {                     /* TA_LIST_INIT: list initialisation completes at once */
        uint32_t v; memcpy(&v, (uint8_t *)kr_holly + (p - 0x005F6800u), 4);
        *out = v & 0x7FFFFFFFu;
        return 1;
    }
    }
    return 0;
}

uint32_t kr_read32_slow(kr_ctx *c, uint32_t a) {
    if (a >= 0xE0000000u && a < 0xE4000000u) return c->sq[sq_index(a)];
    if (a < 0xE0000000u) {
        uint32_t v;
        if (pvr_read(a & 0x1FFFFFFFu, &v)) return v;
    }
    uint8_t *p = backing(a, 4);
    if (p) { uint32_t v; memcpy(&v, p, 4); return v; }
    warn_once("read32", a);
    return 0;
}

void kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v) {
    (void)c;
    uint8_t *p = backing(a, 1);
    if (p) { *p = v; return; }
    warn_once("write8", a);
}

void kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v) {
    (void)c;
    uint8_t *p = backing(a, 2);
    if (p) { memcpy(p, &v, 2); return; }
    warn_once("write16", a);
}

void kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v) {
    if (a >= 0xE0000000u && a < 0xE4000000u) { c->sq[sq_index(a)] = v; return; }
    uint8_t *p = backing(a, 4);
    if (p) { memcpy(p, &v, 4); return; }
    warn_once("write32", a);
}

/* pref on a store-queue address sends that queue's 32 bytes to the external address
 * formed from QACR0/QACR1 (bits 4:2 give address bits 28:26). */
void kr_pref(kr_ctx *c, uint32_t a) {
    if (a < 0xE0000000u || a >= 0xE4000000u) return;
    uint32_t q = (a >> 5) & 1u;
    uint32_t qacr; memcpy(&qacr, kr_p4 + 0x38u + 4u * q, 4);
    uint32_t ext = ((qacr & 0x1Cu) << 24) | (a & 0x03FFFFE0u);
    const uint32_t *src = &c->sq[q * 8u];
    if (ext >= 0x10000000u && ext < 0x14000000u) { kr_ta_write(c, ext, src); return; }
    for (int i = 0; i < 8; i++) kr_write32(c, ext + 4u * (uint32_t)i, src[i]);
}

/* ---- dispatch -------------------------------------------------------------------------- */

void kr_call(kr_ctx *c, uint32_t target) {
    /* code in RAM is called through any mirror (P2 uncached aliases are common in start-up
     * and cache-control code); the dispatch table is keyed by the P1 (0x8C......) address */
    if (kr_is_ram(target)) target = 0x8C000000u | (target & 0x00FFFFFFu);
    uint32_t lo = 0, hi = kr_fn_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (kr_fn_table[mid].addr < target) lo = mid + 1; else hi = mid;
    }
    if (lo < kr_fn_count && kr_fn_table[lo].addr == target) { kr_fn_table[lo].fn(c); return; }
    fprintf(stderr, "katana-recomp: call to unknown function %08x (pr %08x)\n", target, c->pr);
    abort();
}

void kr_bad_jump(kr_ctx *c, uint32_t from, uint32_t target) {
    fprintf(stderr, "katana-recomp: unresolved jump at %08x to %08x\n", from, target);
    (void)c;
    abort();
}

void kr_fell_off(kr_ctx *c, uint32_t at) {
    fprintf(stderr, "katana-recomp: execution ran past known code at %08x\n", at);
    (void)c;
    abort();
}

void kr_trapa(kr_ctx *c, uint32_t imm, uint32_t pc) {
    fprintf(stderr, "katana-recomp: trapa #%u at %08x\n", imm, pc);
    (void)c;
}

__attribute__((weak)) void kr_sleep(kr_ctx *c, uint32_t pc) { (void)c; (void)pc; }

/* ---- status register and FPU control ---------------------------------------------------- */

uint32_t kr_get_sr(const kr_ctx *c) {
    return c->sr | (c->t & 1u) | ((c->s & 1u) << 1) | ((c->q & 1u) << 8) | ((c->m & 1u) << 9);
}

void kr_set_sr(kr_ctx *c, uint32_t v) {
    uint32_t old_rb = c->sr & KR_SR_RB;
    c->t = v & 1u; c->s = (v >> 1) & 1u; c->q = (v >> 8) & 1u; c->m = (v >> 9) & 1u;
    c->sr = v & 0x700083F0u & ~0x00000303u;
    if ((c->sr & KR_SR_RB) != old_rb) {          /* switch register banks */
        uint32_t tmp[8];
        memcpy(tmp, c->r, sizeof tmp); memcpy(c->r, c->rbank, sizeof tmp); memcpy(c->rbank, tmp, sizeof tmp);
    }
}

void kr_set_fpscr(kr_ctx *c, uint32_t v) {
    v &= KR_FPSCR_MASK;
    if ((v ^ c->fpscr) & KR_FPSCR_FR) {
        uint32_t tmp[16];
        memcpy(tmp, c->fr, sizeof tmp); memcpy(c->fr, c->xf, sizeof tmp); memcpy(c->xf, tmp, sizeof tmp);
    }
    c->fpscr = v;
    fesetround((v & KR_FPSCR_RM) == 1 ? FE_TOWARDZERO : FE_TONEAREST);
}

void kr_rte(kr_ctx *c) {
    kr_set_sr(c, c->ssr);
}

/* ---- vector instructions ------------------------------------------------------------------ */

void kr_fsca(kr_ctx *c, int n) {
    double angle = (double)(c->fpul & 0xFFFFu) * (6.283185307179586 / 65536.0);
    kr_setf(c, n, (float)sin(angle));
    kr_setf(c, n + 1, (float)cos(angle));
}

void kr_fipr(kr_ctx *c, int m, int n) {
    float r = kr_f(c, m) * kr_f(c, n) + kr_f(c, m + 1) * kr_f(c, n + 1) +
              kr_f(c, m + 2) * kr_f(c, n + 2) + kr_f(c, m + 3) * kr_f(c, n + 3);
    kr_setf(c, n + 3, r);
}

void kr_ftrv(kr_ctx *c, int n) {
    float v0 = kr_f(c, n), v1 = kr_f(c, n + 1), v2 = kr_f(c, n + 2), v3 = kr_f(c, n + 3);
    for (int i = 0; i < 4; i++)
        kr_setf(c, n + i, kr_xf(c, i) * v0 + kr_xf(c, 4 + i) * v1 + kr_xf(c, 8 + i) * v2 + kr_xf(c, 12 + i) * v3);
}
