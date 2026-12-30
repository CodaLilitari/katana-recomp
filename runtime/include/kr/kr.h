/* katana-recomp runtime: CPU context, memory access and helpers used by generated code.
 *
 * Instruction semantics follow the operation descriptions in Renesas' SH-4
 * software manual. Floating-point registers are kept as raw bits; DRn is the pair
 * FR(n) (upper word) and FR(n+1) (lower word).
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_KR_H
#define KR_KR_H

#include <stdint.h>
#include <string.h>
#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SR bits other than T, S, Q and M, which the context keeps unpacked */
#define KR_SR_IMASK 0x000000F0u
#define KR_SR_FD    0x00008000u
#define KR_SR_BL    0x10000000u
#define KR_SR_RB    0x20000000u
#define KR_SR_MD    0x40000000u

/* FPSCR bits */
#define KR_FPSCR_RM 0x00000003u
#define KR_FPSCR_DN 0x00040000u
#define KR_FPSCR_PR 0x00080000u
#define KR_FPSCR_SZ 0x00100000u
#define KR_FPSCR_FR 0x00200000u
#define KR_FPSCR_MASK 0x003FFFFFu

struct kr_ctx;

typedef struct kr_ctx {
    uint32_t r[16];
    uint32_t rbank[8];   /* the bank not currently selected by SR.RB */
    uint32_t t, s, q, m;
    uint32_t sr;         /* SR without T, S, Q, M */
    uint32_t gbr, vbr, ssr, spc, sgr, dbr;
    uint32_t mach, macl, pr;
    uint32_t resume;     /* zero means no pending non-local continuation */
    uint32_t fpscr, fpul;
    uint32_t fr[16];     /* current floating-point bank */
    uint32_t xf[16];     /* the other bank (XMTRX for ftrv) */
    uint32_t sq[16];     /* store queues: SQ0 = sq[0..7], SQ1 = sq[8..15] */
} kr_ctx;

typedef void (*kr_fn)(kr_ctx *c);

/* Virtual time, in SH-4 cycles. Generated code advances it at every function entry and
 * at every loop back edge (by the loop's length); polling a device register advances it
 * too. Interrupts and device events happen when it passes kr_next_event, so a run is a
 * pure function of its inputs (no wall clock). Function entries and back edges are also
 * the safe points where interrupts are delivered: no loop can spin without reaching one. */
#define KR_CPU_HZ 200000000ull
#define KR_FRAME_CYCLES (KR_CPU_HZ / 60u)
extern uint64_t kr_cycles;
/* The 44.1 kHz sample clock that sound is mixed on: a pure function of the cycle count. */
static inline uint64_t kr_audio_tick(void) {
    return kr_cycles / KR_CPU_HZ * 44100u + kr_cycles % KR_CPU_HZ * 44100u / KR_CPU_HZ;
}
extern uint64_t kr_next_event;
void kr_event(struct kr_ctx *c);
void kr_event_at(struct kr_ctx *c, uint32_t pc);
#define KR_CYCLES_PER_CALL 24u
/* A clock that goes by frames: built with -DKR_FRAME_CLOCK, code takes no time at all, and time goes by only while it waits. */
#ifdef KR_FRAME_CLOCK
#ifndef KR_PATIENCE
#define KR_PATIENCE (KR_CPU_HZ / 2u)
#endif
extern uint64_t kr_spent;                                    /* what the code would have taken since time last went by */
void kr_impatient(struct kr_ctx *c, unsigned n, uint32_t pc);
#define KR_SPEND_AT(n, pc) do { if ((kr_spent += (n)) > KR_PATIENCE) kr_impatient(c, (n), (pc)); } while (0)
#define KR_LEAP() do { if (kr_next_event > kr_cycles) kr_cycles = kr_next_event; kr_spent = 0; } while (0)
#else
#define KR_SPEND_AT(n, pc) ((void)(kr_cycles += (n)))
#endif
#define KR_POLL_AT(n, pc) do { KR_SPEND_AT(n, pc); if (kr_cycles >= kr_next_event) { \
    kr_event_at(c, pc); if (c->resume) return; } } while (0)
/* The back edge of a loop that waits for something else than main memory, which the game's script has named */
#ifdef KR_FRAME_CLOCK
#define KR_WAIT_AT(n, pc) do { KR_LEAP(); KR_POLL_AT(0u, pc); } while (0)
#else
#define KR_WAIT_AT(n, pc) KR_POLL_AT(n, pc)
#endif
/* The back edge of a loop that does nothing but look at main memory again (recomp/sh4/waiting.py): every turn
 * until something is due finds the same, so all of them go by at once. looks says whether it is main memory. */
#ifdef KR_FRAME_CLOCK
#define KR_IDLE_AT(looks, n, pc) do { if (looks) KR_LEAP(); KR_POLL_AT(n, pc); } while (0)
#else
#define KR_IDLE_AT(looks, n, pc) do { if ((looks) && kr_next_event > kr_cycles) { \
    kr_cycles += (kr_next_event - kr_cycles - 1u) / (n) * (n); } KR_POLL_AT(n, pc); } while (0)
#endif
#define KR_POLL(n) do { KR_SPEND_AT(n, 0u); if (kr_cycles >= kr_next_event) { \
    kr_event(c); if (c->resume) return; } } while (0)

/* The function a controller script is waiting for the game to enter, or 0 (kr_maple.c). */
extern uint32_t kr_maple_wait;
void kr_maple_reached(void);

/* Function-entry trace for diagnosing hangs: build with -DKR_TRACE. */
#ifdef KR_TRACE
void kr_trace_check_timeout(void);
#define KR_TRACE_SIZE 4096u
extern uint32_t kr_trace_ring[KR_TRACE_SIZE];                /* the last functions entered, */
extern uint32_t kr_trace_stack[KR_TRACE_SIZE];               /* with which stack pointer, */
extern uint64_t kr_trace_clock[KR_TRACE_SIZE];               /* and when */
extern uint32_t kr_trace_pos;
/* Most entries need only the ring store and a zero bucket check. The
 * slow path compares full addresses, including collisions in the index. */
#define KR_WATCH_BUCKET(a) (((a) >> 1) & 8191u)
extern uint8_t kr_watch_heads[8192];
void kr_trace_hit(uint32_t address, const kr_ctx *c);
void kr_trace_devices(void);
void kr_trace_probe_textures(int enable);
void kr_trace_sq_summary(void);
/* Library-boundary profile (kr_boundary.c), on when KR_BOUNDARY names a game's code range. */
enum {
    KR_DEV_SYSINFO, KR_DEV_ROMFONT, KR_DEV_FLASH_CALL, KR_DEV_GDROM_CALL, KR_DEV_GDROM_SECTORS, KR_DEV_SYSTEM,
    KR_DEV_MAPLE, KR_DEV_GDROM_REG, KR_DEV_SOUND_REG, KR_DEV_SOUND_RAM, KR_DEV_PVR, KR_DEV_TA_POLY,
    KR_DEV_TA_YUV, KR_DEV_TA_TEX, KR_DEV_VRAM, KR_DEV_HOLLY, KR_DEV_TIMER, KR_DEV_CLOCK, KR_DEV_SQ_CONTROL,
    KR_DEV_CACHE_CONTROL, KR_DEV_SH4, KR_DEV_FLASH, KR_DEV_OTHER, KR_DEV_COUNT
};
extern int kr_boundary_on;
int kr_boundary_configure(const char *range);
void kr_boundary_enter(uint32_t address, const kr_ctx *c);
void kr_boundary_back(uint32_t function, const kr_ctx *c);
void kr_boundary_interrupt(uint32_t pc, uint32_t sp);
void kr_boundary_resume(uint32_t target, const kr_ctx *c);
void kr_boundary_add(unsigned device, uint64_t n);
void kr_boundary_flush(uint32_t pc, unsigned device);
void kr_boundary_report(void);
extern int kr_calls_on;
int kr_calls_configure(const char *list, const char *limit);
void kr_calls_enter(uint32_t address, const kr_ctx *c);
void kr_calls_back(uint32_t function, const kr_ctx *c);
void kr_calls_report(void);
#define KR_TRACE_ENTRY(a) do { kr_trace_clock[kr_trace_pos % KR_TRACE_SIZE] = kr_cycles; \
    kr_trace_stack[kr_trace_pos % KR_TRACE_SIZE] = c->r[15]; \
    kr_trace_ring[(kr_trace_pos++) % KR_TRACE_SIZE] = (a); \
    if (kr_watch_heads[KR_WATCH_BUCKET(a)]) kr_trace_hit((a), c); \
    if (kr_boundary_on) kr_boundary_enter((a), c); \
    if (kr_calls_on) kr_calls_enter((a), c); \
    if ((a) == kr_maple_wait) kr_maple_reached(); } while (0)
/* Emitted where a call returns: execution is back in the function that begins at a. */
#define KR_BACK(a) do { if (kr_boundary_on) kr_boundary_back((a), c); \
    if (kr_calls_on) kr_calls_back((a), c); } while (0)
#define KR_TOUCH_N(device, n) do { if (kr_boundary_on) kr_boundary_add((device), (n)); } while (0)
#else
#define KR_TRACE_ENTRY(a) ((void)0)
#define KR_BACK(a) ((void)0)
#define KR_TOUCH_N(device, n) ((void)0)
#endif
#define KR_TOUCH(device) KR_TOUCH_N(device, 1)
#define KR_ENTER(a) do { KR_TRACE_ENTRY(a); KR_SPEND_AT(KR_CYCLES_PER_CALL, a); \
    if (kr_cycles >= kr_next_event) { kr_event_at(c, a); if (c->resume) return; } } while (0)

typedef struct kr_fn_entry {
    uint32_t addr;
    kr_fn fn;
} kr_fn_entry;

/* Every function that can be called by its address, and every place in the middle of one where it can go on, in order of
 * addresses. Generated code has these tables in it, and a native build has its bindings there (runtime/standalone). A program
 * that translates the executable itself makes them as it starts (runtime/translate). */
#ifdef KR_TRANSLATES
extern const kr_fn_entry *kr_fn_table, *kr_continuation_table;
extern uint32_t kr_fn_count, kr_continuation_count;
#else
extern const kr_fn_entry kr_fn_table[], kr_continuation_table[];
extern const uint32_t kr_fn_count, kr_continuation_count;
#endif

/* The executable the generated code was made from, as tools/recompile.py writes it into
 * dispatch.c: its SHA-256, size and load address. A program that boots from a disc checks
 * that the disc's boot file is this one before it runs it. */
extern const uint8_t kr_boot_sha256[32];
extern const uint32_t kr_boot_bytes, kr_boot_base;
/* SHA-256 (FIPS 180-4) of `size` bytes. */
void kr_sha256(const void *data, size_t size, uint8_t digest[32]);

/* ---- memory ------------------------------------------------------------------------ */

/* Memory that is where it is before any generated code runs, and stays there while a generated
 * function does: knowing that, a compiler need not look the pointer up at every load and store. */
#ifdef KR_GENERATED_CODE
#define KR_SETTLED const
#else
#define KR_SETTLED
#endif
extern uint8_t *KR_SETTLED kr_ram;   /* 16 MB main RAM */
/* A byte per 4 KB page of main RAM, set when the page is written: every store below marks
 * it, and so does the runtime where it copies into RAM itself (kr_ram_written, and in a native
 * build before it does: see kr_aside below).
 * A rewind checkpoint copies only marked pages and clears them (kr_state.h, docs/state.md). */
extern uint8_t kr_ram_pages[4096];
void kr_ram_written(uint32_t offset, size_t bytes);
/* The same for video memory (offsets on the 32-bit path) and sound memory, which only the
 * runtime writes: its slow-path stores, the tile accelerator's texture path and YUV
 * converter, the sound driver's interface, and a front end's frame read back. */
void kr_vram_written(uint32_t offset, size_t bytes);
/* For native code: writes whole words into a texture. Its address is one on the 64-bit path, as textures' are. */
void kr_vram_put(uint32_t address, const uint32_t *words, unsigned count);
/* and moves one to another place, which may overlap the old one */
void kr_vram_move(uint32_t to, uint32_t from, uint32_t bytes);
void kr_sound_ram_written(uint32_t offset, size_t bytes);

/* What a native build does aside is undone afterwards (kr_state_aside in kr_state.h). So while it does, each page is kept as
 * it is before anything is written there. Stores of recompiled code do not look, for speed: a build with such code does
 * nothing aside. */
#ifdef KR_STANDALONE
extern int kr_aside;
void kr_keep_page(uint32_t page);                           /* of main RAM */
#define KR_WRITES_PAGE(page) do { if (kr_aside) kr_keep_page(page); kr_ram_pages[page] = 1; } while (0)
#else
#define kr_aside 0
#define KR_WRITES_PAGE(page) ((void)(kr_ram_pages[page] = 1))
#endif

uint8_t  kr_read8_slow(kr_ctx *c, uint32_t a);
uint16_t kr_read16_slow(kr_ctx *c, uint32_t a);
uint32_t kr_read32_slow(kr_ctx *c, uint32_t a);
void kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v);
void kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v);
void kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v);

/* Main RAM is area 3 (0x0C000000-0x0FFFFFFF physical, 16 MB mirrored) through P0-P3. */
static inline int kr_is_ram(uint32_t a) {
    return a < 0xE0000000u && (a & 0x1C000000u) == 0x0C000000u;
}

/* Whether a is main RAM, and where in it. Generated code asks at every load and store, and nearly
 * every address it has is a cached one from 0x8C000000 (P1): there one comparison settles it, and
 * RAM's other addresses take the slow path, which knows them all. */
#ifdef KR_GENERATED_CODE
#define KR_RAM_AT(a, offset) (((offset) = (a) - 0x8C000000u) < 0x01000000u)
#else
#define KR_RAM_AT(a, offset) ((offset) = (a) & 0x00FFFFFFu, kr_is_ram(a))
#endif

static inline uint8_t kr_read8(kr_ctx *c, uint32_t a) {
    uint32_t at;
    if (KR_RAM_AT(a, at)) return kr_ram[at];
    return kr_read8_slow(c, a);
}
static inline uint16_t kr_read16(kr_ctx *c, uint32_t a) {
    uint32_t at;
    if (KR_RAM_AT(a, at)) { uint16_t v; memcpy(&v, kr_ram + at, 2); return v; }
    return kr_read16_slow(c, a);
}
static inline uint32_t kr_read32(kr_ctx *c, uint32_t a) {
    uint32_t at;
    if (KR_RAM_AT(a, at)) { uint32_t v; memcpy(&v, kr_ram + at, 4); return v; }
    return kr_read32_slow(c, a);
}
/* Aligned stores never cross a page: the SH-4 faults on a misaligned word. */
static inline void kr_write8(kr_ctx *c, uint32_t a, uint8_t v) {
    uint32_t at;
    if (KR_RAM_AT(a, at)) { KR_WRITES_PAGE(at >> 12); kr_ram[at] = v; return; }
    kr_write8_slow(c, a, v);
}
static inline void kr_write16(kr_ctx *c, uint32_t a, uint16_t v) {
    uint32_t at;
    if (KR_RAM_AT(a, at)) { KR_WRITES_PAGE(at >> 12); memcpy(kr_ram + at, &v, 2); return; }
    kr_write16_slow(c, a, v);
}
static inline void kr_write32(kr_ctx *c, uint32_t a, uint32_t v) {
    uint32_t at;
    if (KR_RAM_AT(a, at)) { KR_WRITES_PAGE(at >> 12); memcpy(kr_ram + at, &v, 4); return; }
    kr_write32_slow(c, a, v);
}

#define KR_NEAR static inline __attribute__((always_inline))

/* The operand cache as memory, 0x7C000000 to 0x7FFFFFFF (SH7750 hardware manual 4.3.6). OCE
 * and ORA in CCR enable two 4 KiB banks, chosen by address bit 13, or by bit 25 with OIX. NULL
 * if it is not enabled, or for an access that would leave its bank. */
extern uint8_t kr_ocram[8192];
extern uint8_t *KR_SETTLED kr_p4;    /* the on-chip registers, 0xFF000000 up, as plain storage */
#define KR_IN_CACHE_RAM(a) ((a) >> 26 == 0x1Fu)
#define KR_CCR_OCE 0x01u
#define KR_CCR_ORA 0x20u
#define KR_CCR_OIX 0x80u
KR_NEAR uint8_t *kr_cache_ram(uint32_t a, uint32_t size) {
    uint32_t ccr, bank = (a >> 1) & 0x1000u, offset = a & 0xFFFu;
    memcpy(&ccr, kr_p4 + 0x1Cu, sizeof ccr);
    if ((ccr & (KR_CCR_OCE | KR_CCR_ORA | KR_CCR_OIX)) != (KR_CCR_OCE | KR_CCR_ORA)) {
        if ((ccr & (KR_CCR_OCE | KR_CCR_ORA)) != (KR_CCR_OCE | KR_CCR_ORA)) return NULL;
        bank = (a >> 13) & 0x1000u;
    }
    return offset <= 4096u - size ? kr_ocram + bank + offset : NULL;
}

/* The two store queues, 0xE0000000 to 0xE3FFFFFF: address bit 5 chooses one, bits 4 to 2 its word. */
#define KR_IN_STORE_QUEUES(a) ((a) >> 26 == 0x38u)
static inline uint32_t kr_sq_index(uint32_t a) { return (a >> 2) & 15u; }

/* Loads and stores in a function that works in those two places, as the loops that transform and
 * send a game's polygons do: Demolition makes nearly 300,000 such accesses a frame in the arena,
 * over nine tenths of them in four functions, and nearly all of whole words. The recompiler uses
 * these in functions that name an address in the cache or send a store queue. They find what the
 * slow path would. */
KR_NEAR uint32_t kr_read32_near(kr_ctx *c, uint32_t a) {
    uint32_t at;
    if (KR_RAM_AT(a, at)) { uint32_t v; memcpy(&v, kr_ram + at, 4); return v; }
    const uint8_t *p = KR_IN_CACHE_RAM(a) ? kr_cache_ram(a, 4) : NULL;
    if (p) { uint32_t v; memcpy(&v, p, 4); return v; }
    return kr_read32_slow(c, a);
}
KR_NEAR void kr_write32_near(kr_ctx *c, uint32_t a, uint32_t v) {
    uint32_t at;
    if (KR_RAM_AT(a, at)) { KR_WRITES_PAGE(at >> 12); memcpy(kr_ram + at, &v, 4); return; }
    if (KR_IN_STORE_QUEUES(a)) { c->sq[kr_sq_index(a)] = v; return; }
    uint8_t *p = KR_IN_CACHE_RAM(a) ? kr_cache_ram(a, 4) : NULL;
    if (p) memcpy(p, &v, 4);
    else kr_write32_slow(c, a, v);
}

/* ---- control flow ------------------------------------------------------------------- */

void kr_call(kr_ctx *c, uint32_t target);                 /* indirect call through the dispatch table */
extern unsigned kr_safe_point_held;                       /* not 0: no safe point (kr_state.h), whatever is running */
void kr_bad_jump(kr_ctx *c, uint32_t from, uint32_t target);
void kr_fell_off(kr_ctx *c, uint32_t at);                 /* execution ran past a function's known code */
void kr_trapa(kr_ctx *c, uint32_t imm, uint32_t pc);
void kr_sleep(kr_ctx *c, uint32_t pc);
void kr_pref_at(kr_ctx *c, uint32_t a, uint32_t pc);
void kr_pref(kr_ctx *c, uint32_t a);                      /* store-queue flush, otherwise a no-op */
void kr_set_sr(kr_ctx *c, uint32_t v);
uint32_t kr_get_sr(const kr_ctx *c);
void kr_set_fpscr(kr_ctx *c, uint32_t v);
void kr_rte(kr_ctx *c);

/* ---- a port: the game's own code in C (kr_port.h, docs/port.md) ---------------------- */

extern int kr_port_off;                                   /* nonzero: every call goes to the recompiled routine */
extern unsigned kr_port_depth;                            /* routines in C that are running, one inside the other, */
extern unsigned kr_port_shown;                            /* so many of them, from the outermost on, can be done without: the
                                                           * recompiled ones could go on in their place (CAN_SAVE in kr_port.h) */
extern uint32_t kr_port_outermost, kr_port_stack;         /* the address of the first of them and where the stack was then, */
extern unsigned kr_port_waits;                            /* and how many of them something has interrupted */
extern uint32_t kr_port_entry;                            /* one more each time one is entered, and never 0 then */
static inline uint32_t kr_port_next_entry(void) { return ++kr_port_entry ? kr_port_entry : ++kr_port_entry; }
#define KR_PORT_DEEPEST 1024u
extern uint32_t kr_port_running[KR_PORT_DEEPEST];         /* and what it was then, of each that is running */
typedef struct { uint32_t depth, entry; } kr_port_holder;
extern kr_port_holder kr_port_held[4096];                 /* which of them has been given a page of main RAM to write to, the outermost
                                                           * if there are several: until it returns, it may do so at any time */
void kr_port_event(kr_ctx *c, uint32_t entry);
void kr_port_event_at(kr_ctx *c, uint32_t pc);
void kr_port_call(kr_ctx *c, uint32_t target);
void kr_port_call_from(kr_ctx *c, uint32_t target, uint32_t back);
void kr_port_call_seen_from(kr_ctx *c, uint32_t target, uint32_t back);
void kr_port_save_here(kr_ctx *c, uint32_t pc);
extern void (*kr_port_saver)(kr_ctx *c);                  /* waits for such a place (kr_state_save_soon in kr_state.h) */

/* A routine in C leaves other values than the recompiled one in registers and stack that nobody
 * reads, and two players compare those too. So a port has a number that says which one it is, made
 * from its sources by the port tools. An online match runs the C only if both players have the
 * same; otherwise both run the recompiled routines. 0: there is no port. */
void kr_port_register(uint32_t revision);
uint32_t kr_port_revision(void);

/* ---- integer helpers ---------------------------------------------------------------- */

static inline void kr_div1(kr_ctx *c, int m, int n) {
    uint32_t old_q = c->q, tmp0, tmp1, tmp2 = c->r[m];
    c->q = (c->r[n] & 0x80000000u) != 0;
    c->r[n] = (c->r[n] << 1) | c->t;
    if (old_q == c->m) {
        tmp0 = c->r[n]; c->r[n] -= tmp2; tmp1 = c->r[n] > tmp0;
    } else {
        tmp0 = c->r[n]; c->r[n] += tmp2; tmp1 = c->r[n] < tmp0;
    }
    /* Q update per the manual's case table: XOR of Q, M, old_q and the borrow/carry */
    if (old_q == 0) {
        if (c->m == 0) c->q = c->q ? !tmp1 : tmp1;
        else           c->q = c->q ? tmp1 : !tmp1;
    } else {
        if (c->m == 0) c->q = c->q ? !tmp1 : tmp1;
        else           c->q = c->q ? tmp1 : !tmp1;
    }
    c->t = (c->q == c->m);
}

/* Interpret an unsigned 16- or 32-bit operand without narrowing a value
 * outside the signed type's range. Flip the sign bit, then remove its bias. */
static inline int64_t kr_mac_signed(uint32_t value, uint32_t sign) {
    return (int64_t)(value ^ sign) - sign;
}

/* With SR.S clear both multiply-accumulates wrap modulo 2^64.
 * The signed product fits in int64_t but adding the accumulator may not. */
static inline void kr_mac_add(kr_ctx *c, int64_t product) {
    uint64_t acc = ((uint64_t)c->mach << 32) | c->macl;
    acc += (uint64_t)product;
    c->mach = (uint32_t)(acc >> 32);
    c->macl = (uint32_t)acc;
}

static inline void kr_mac_w(kr_ctx *c, int m, int n) {
    int64_t a = kr_mac_signed(kr_read16(c, c->r[n]), 0x8000u); c->r[n] += 2;
    int64_t b = kr_mac_signed(kr_read16(c, c->r[m]), 0x8000u); c->r[m] += 2;
    int64_t prod = a * b;
    if (c->s) {
        int64_t acc = kr_mac_signed(c->macl, 0x80000000u) + prod;
        if (acc > 0x7FFFFFFF) { acc = 0x7FFFFFFF; c->mach |= 1; }
        else if (acc < -0x80000000LL) { acc = -0x80000000LL; c->mach |= 1; }
        c->macl = (uint32_t)acc;
    } else {
        kr_mac_add(c, prod);
    }
}

static inline void kr_mac_l(kr_ctx *c, int m, int n) {
    int64_t a = kr_mac_signed(kr_read32(c, c->r[n]), 0x80000000u); c->r[n] += 4;
    int64_t b = kr_mac_signed(kr_read32(c, c->r[m]), 0x80000000u); c->r[m] += 4;
    if (!c->s) {
        kr_mac_add(c, a * b);
        return;
    }
    /* SH-4 Software Manual 9.54: only the low 48 bits participate.
     * Keep MACH[31:16] and avoid shifting a negative signed value. */
    int64_t high = kr_mac_signed(c->mach & 0xFFFFu, 0x8000u);
    int64_t acc = high * 0x100000000LL + c->macl + a * b;
    const int64_t hi = 0x00007FFFFFFFFFFFLL, lo = -0x0000800000000000LL;
    if (acc > hi) acc = hi; else if (acc < lo) acc = lo;
    c->mach = (c->mach & 0xFFFF0000u) | ((uint32_t)((uint64_t)acc >> 32) & 0xFFFFu);
    c->macl = (uint32_t)acc;
}

static inline uint32_t kr_shad(uint32_t rn, uint32_t rm) {
    int32_t s = (int32_t)rm;
    if (s >= 0) return rn << (s & 31);
    if ((s & 31) == 0) return ((int32_t)rn < 0) ? 0xFFFFFFFFu : 0;
    return (uint32_t)((int32_t)rn >> ((~s & 31) + 1));
}
static inline uint32_t kr_shld(uint32_t rn, uint32_t rm) {
    int32_t s = (int32_t)rm;
    if (s >= 0) return rn << (s & 31);
    if ((s & 31) == 0) return 0;
    return rn >> ((~s & 31) + 1);
}

/* ---- floating point --------------------------------------------------------------------- */

static inline float kr_f(const kr_ctx *c, int n) { float f; memcpy(&f, &c->fr[n], 4); return f; }
static inline void kr_setf(kr_ctx *c, int n, float f) { memcpy(&c->fr[n], &f, 4); }
static inline float kr_xf(const kr_ctx *c, int n) { float f; memcpy(&f, &c->xf[n], 4); return f; }
static inline double kr_d(const kr_ctx *c, int n) {
    uint64_t v = ((uint64_t)c->fr[n] << 32) | c->fr[n + 1]; double d; memcpy(&d, &v, 8); return d;
}
static inline void kr_setd(kr_ctx *c, int n, double d) {
    uint64_t v; memcpy(&v, &d, 8); c->fr[n] = (uint32_t)(v >> 32); c->fr[n + 1] = (uint32_t)v;
}
static inline float kr_bits_f(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline uint32_t kr_f_bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

/* ftrc: truncation toward zero; out-of-range and NaN saturate as the SH-4 does */
static inline uint32_t kr_ftrc_f(float f) {
    if (f != f) return 0x80000000u;
    if (f >= 2147483648.0f) return 0x7FFFFFFFu;
    if (f < -2147483648.0f) return 0x80000000u;
    return (uint32_t)(int32_t)f;
}
static inline uint32_t kr_ftrc_d(double d) {
    if (d != d) return 0x80000000u;
    if (d >= 2147483648.0) return 0x7FFFFFFFu;
    if (d < -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)d;
}

static inline void kr_frchg(kr_ctx *c) {
    uint32_t tmp[16];
    memcpy(tmp, c->fr, sizeof tmp); memcpy(c->fr, c->xf, sizeof tmp); memcpy(c->xf, tmp, sizeof tmp);
    c->fpscr ^= KR_FPSCR_FR;
}

/* 64-bit FP moves (FPSCR.SZ = 1). Register index: even = DRn (current bank), odd = XDn-1
 * (other bank). These are pair single-precision transfers: FR(n) goes with the lower
 * address and FR(n+1) with address + 4, whatever the CPU's byte order. That is why the
 * SH7750 hardware manual (section 6.6.2, programming note) says a 64-bit FMOV loads or
 * stores a double only in big-endian mode: on a little-endian SH-4 the two words of a
 * double in memory are the other way round, and compilers use two 32-bit moves instead.
 * Code that loads a matrix for FTRV with fschg and "fmov @Rm+,XDn" depends on this. */
static inline uint32_t *kr_pair(kr_ctx *c, int n) { return (n & 1) ? &c->xf[n & ~1] : &c->fr[n]; }
static inline void kr_fmov_pair(kr_ctx *c, int m, int n) {
    uint32_t *s = kr_pair(c, m), *d = kr_pair(c, n); uint32_t first = s[0], second = s[1]; d[0] = first; d[1] = second;
}
static inline void kr_load_pair(kr_ctx *c, int n, uint32_t a) {
    uint32_t *d = kr_pair(c, n); d[0] = kr_read32(c, a); d[1] = kr_read32(c, a + 4);
}
static inline void kr_store_pair(kr_ctx *c, int m, uint32_t a) {
    uint32_t *s = kr_pair(c, m); kr_write32(c, a, s[0]); kr_write32(c, a + 4, s[1]);
}
KR_NEAR void kr_load_pair_near(kr_ctx *c, int n, uint32_t a) {
    uint32_t *d = kr_pair(c, n); d[0] = kr_read32_near(c, a); d[1] = kr_read32_near(c, a + 4);
}
KR_NEAR void kr_store_pair_near(kr_ctx *c, int m, uint32_t a) {
    uint32_t *s = kr_pair(c, m); kr_write32_near(c, a, s[0]); kr_write32_near(c, a + 4, s[1]);
}

void kr_fsca(kr_ctx *c, int n);   /* sin/cos of FPUL (a 16-bit fraction of a turn) into FR(n), FR(n+1) */
float kr_turn_sine(uint32_t turn);          /* its sine; a quarter turn (0x4000) further on is the cosine */
void kr_fipr(kr_ctx *c, int m, int n);
void kr_ftrv(kr_ctx *c, int n);

#ifdef __cplusplus
}
#endif
#endif /* KR_KR_H */
