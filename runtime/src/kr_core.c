/* katana-recomp runtime core: memory outside main RAM, the store queues, dispatch,
 * status and FPU control registers.
 *
 * Hardware blocks are plain storage here; kr_dev.c adds the behaviour library start-up
 * depends on (virtual time, interrupts, DMA), and the library replacements and the
 * tile-accelerator translator take over the parts a game actually uses.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr_host.h"
#ifndef KR_STANDALONE
#include "kr/kr_aica.h"
#else
#include "kr/kr_voice.h"
#endif
#include "kr/kr_maple.h"
#include "kr/kr_state.h"
#ifdef KR_STANDALONE
#include "kr/kr_native.h"
#endif

#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>

uint8_t *kr_ram;
uint8_t kr_ram_pages[4096];
static uint8_t vram_pages[2048], sound_pages[512];
static uint8_t *kr_vram;        /* 8 MB */
static uint8_t *kr_aica_ram;    /* 2 MB */
#ifndef KR_STANDALONE
static uint8_t *kr_rom;         /* area 0: boot ROM (2 MB, blank) and flash (128 KB) */
#endif
uint8_t kr_ocram[8192];         /* SH7750 operand cache in RAM mode */
#ifndef KR_STANDALONE
uint8_t *kr_p4;                 /* on-chip registers 0xFF000000-0xFFFFFFFF as plain storage (16 MB, sparse) */
#else
/* Cache selection and the two queue destinations are used directly by the
 * port. No sparse register space, boot ROM or flash region is needed. */
static uint8_t controls[64];
uint8_t *kr_p4 = controls;
#endif
static uint32_t kr_holly[0x1000];   /* 0x005F6800-0x005F9FFF */

extern const kr_fn_entry kr_fn_table[];
extern const uint32_t kr_fn_count;

#ifndef KR_STANDALONE
/* device behaviour, kr_dev.c */
int kr_dev_read(kr_ctx *c, uint32_t a, uint32_t size, uint32_t *v);
int kr_dev_write(kr_ctx *c, uint32_t a, uint32_t size, uint32_t v);
#endif
void kr_ta_write(kr_ctx *c, uint32_t phys, const uint32_t data[8]);
#ifndef KR_STANDALONE
int kr_hle_call(kr_ctx *c, uint32_t target);   /* kr_bios.c: boot-ROM calls */

static uint8_t rom_touched[((2u << 20) + (128u << 10)) / 4096u], p4_touched[(16u << 20) / 4096u];
uint8_t *kr_p4_ptr(uint32_t a) {
    p4_touched[(a & 0x00FFFFFFu) >> 12] = 1;
    return kr_p4 + (a & 0x00FFFFFFu);
}
#endif
uint32_t *kr_holly_ptr(uint32_t phys) { return &kr_holly[(phys - 0x005F6800u) >> 2]; }
uint8_t *kr_vram_ptr(void) { return kr_vram; }

#ifdef KR_STANDALONE
/* ---- what is done aside (kr_state_aside in kr_state.h) ----
 * Each page of the three memories that is about to be written goes here first, with its dirty byte, and comes back at the end.
 * As many as there can be at most are asked for once. Only those that are used ever take up memory. */
#define PAGE_BYTES 4096u
enum { RAM_PAGE, VRAM_PAGE, SOUND_PAGE, PAGE_KINDS };
#define PAGES_AT_MOST (sizeof kr_ram_pages + sizeof vram_pages + sizeof sound_pages)
static struct { uint16_t kind, page; uint8_t dirty; } kept[PAGES_AT_MOST];
static uint8_t is_kept[PAGE_KINDS][sizeof kr_ram_pages], *kept_bytes;
static unsigned kept_count;

static uint8_t *memory_of(unsigned kind) { return kind == RAM_PAGE ? kr_ram : kind == VRAM_PAGE ? kr_vram : kr_aica_ram; }
static uint8_t *dirty_of(unsigned kind) { return kind == RAM_PAGE ? kr_ram_pages : kind == VRAM_PAGE ? vram_pages : sound_pages; }

static void keep_page(unsigned kind, size_t page) {
    if (is_kept[kind][page]) return;
    is_kept[kind][page] = 1;
    kept[kept_count].kind = (uint16_t)kind;
    kept[kept_count].page = (uint16_t)page;
    kept[kept_count].dirty = dirty_of(kind)[page];
    memcpy(kept_bytes + kept_count++ * (size_t)PAGE_BYTES, memory_of(kind) + page * PAGE_BYTES, PAGE_BYTES);
}
void kr_keep_page(uint32_t page) { keep_page(RAM_PAGE, page); }

int kr_core_begin_aside(void) {
    kept_count = 0;
    return kept_bytes || (kept_bytes = malloc(PAGES_AT_MOST * (size_t)PAGE_BYTES)) != NULL;
}
unsigned kr_core_end_aside(void) {
    for (unsigned i = 0; i < kept_count; i++) {
        unsigned kind = kept[i].kind, page = kept[i].page;
        memcpy(memory_of(kind) + page * (size_t)PAGE_BYTES, kept_bytes + i * (size_t)PAGE_BYTES, PAGE_BYTES);
        dirty_of(kind)[page] = kept[i].dirty;
        is_kept[kind][page] = 0;
    }
    return kept_count;
}
#define KEEP(kind, page) do { if (kr_aside) keep_page((kind), (page)); } while (0)
#else
#define KEEP(kind, page) ((void)0)
#endif

/* Dirty pages (kr.h): a byte per 4 KB page, for rewind checkpoints */
#define MARK(kind, pages, offset, bytes) do { \
    size_t from = (offset), size = (bytes); \
    if (!size) break; \
    for (size_t i = from >> 12, last = (from + size - 1u) >> 12; i <= last && i < sizeof (pages); i++) { \
        KEEP(kind, i); \
        (pages)[i] = 1; \
    } \
} while (0)
void kr_ram_written(uint32_t offset, size_t bytes) { MARK(RAM_PAGE, kr_ram_pages, offset & 0x00FFFFFFu, bytes); }
void kr_vram_written(uint32_t offset, size_t bytes) { MARK(VRAM_PAGE, vram_pages, offset & 0x007FFFFFu, bytes); }
void kr_sound_ram_written(uint32_t offset, size_t bytes) { MARK(SOUND_PAGE, sound_pages, offset & 0x001FFFFFu, bytes); }

/* A slow-path store goes to p: mark it if p is in video or sound memory. */
static void stored(const uint8_t *p, size_t bytes) {
    if (p >= kr_vram && p < kr_vram + (8u << 20)) MARK(VRAM_PAGE, vram_pages, (size_t)(p - kr_vram), bytes);
    else if (p >= kr_aica_ram && p < kr_aica_ram + (2u << 20)) MARK(SOUND_PAGE, sound_pages, (size_t)(p - kr_aica_ram), bytes);
}

#ifdef KR_TRACE
/* Group by guest instruction and aligned 8 MiB bus window, never by data.
 * Bounded open addressing keeps the cost independent of the trace length. */
#define SQ_SLOTS 256u
static struct sq_site {
    uint32_t pc, low, high;
    uint64_t count[2];
} sites[SQ_SLOTS];
static int log_sq;
static uint64_t sq_untracked;

static void trace_flush(uint32_t pc, uint32_t dest, uint32_t q) {
    uint32_t window = dest >> 23;
    uint32_t start = (pc >> 1) ^ (window * 31u);
    for (unsigned i = 0; i < SQ_SLOTS; i++) {
        struct sq_site *site = &sites[(start + i) % SQ_SLOTS];
        if (!(site->count[0] | site->count[1])) {
            site->pc = pc;
            site->low = site->high = dest;
        } else if (site->pc != pc || (site->low >> 23) != window) continue;
        if (dest < site->low) site->low = dest;
        if (dest > site->high) site->high = dest;
        site->count[q]++;
        return;
    }
    sq_untracked++;
}

void kr_trace_sq_summary(void) {
    if (!log_sq) return;
    for (unsigned i = 0; i < SQ_SLOTS; i++) {
        const struct sq_site *site = &sites[i];
        if (!(site->count[0] | site->count[1])) continue;
        fprintf(stderr, "katana-recomp: sq pc=%08x low=%08x high=%08x q0=%llu q1=%llu\n",
                site->pc, site->low, site->high,
                (unsigned long long)site->count[0], (unsigned long long)site->count[1]);
    }
    fprintf(stderr, "katana-recomp: sq untracked=%llu\n", (unsigned long long)sq_untracked);
}
#endif

#ifndef KR_STANDALONE
/* Storage that is mostly zero (area 0, the on-chip registers): a snapshot holds the pages
 * that are not, with their numbers. Every pointer into it is handed out by backing() or
 * kr_p4_ptr(), which note the page as touched: only touched pages can be other than zero, so
 * only they are looked at, and a rewind checkpoint does not scan 18 MB. When pages are being
 * checked (kr_state_verify_pages) the whole storage is scanned too, to prove it. */
typedef struct { uint8_t **base; size_t size; uint8_t *touched; const char *name; } sparse;
#define SPARSE_PAGE 4096u

static int zero_page(const uint8_t *p) {
    const uint64_t *w = (const uint64_t *)(const void *)p;
    for (unsigned i = 0; i < SPARSE_PAGE / 8u; i++)
        if (w[i]) return 0;
    return 1;
}

static void sparse_check(const sparse *s) {
    for (size_t page = 0; page * SPARSE_PAGE < s->size; page++)
        if (!s->touched[page] && !zero_page(*s->base + page * SPARSE_PAGE))
            kr_state_unmarked_found(s->name, page * SPARSE_PAGE);
}

static size_t sparse_size(void *user) {
    const sparse *s = user;
    if (kr_state_verifying()) sparse_check(s);
    size_t n = 4;
    for (size_t page = 0; page * SPARSE_PAGE < s->size; page++)
        if (s->touched[page] && !zero_page(*s->base + page * SPARSE_PAGE)) n += 4u + SPARSE_PAGE;
    return n;
}

static void sparse_save(void *user, uint8_t *out) {
    const sparse *s = user;
    uint32_t count = 0;
    uint8_t *at = out + 4;
    for (size_t page = 0; page * SPARSE_PAGE < s->size; page++) {
        const uint8_t *p = *s->base + page * SPARSE_PAGE;
        if (!s->touched[page] || zero_page(p)) continue;
        uint32_t n = (uint32_t)page;
        memcpy(at, &n, 4);
        memcpy(at + 4, p, SPARSE_PAGE);
        at += 4u + SPARSE_PAGE;
        count++;
    }
    memcpy(out, &count, 4);
}

static int sparse_load(void *user, const uint8_t *in, size_t size, int apply) {
    const sparse *s = user;
    uint32_t count;
    if (size < 4) return 0;
    memcpy(&count, in, 4);
    if (size != 4u + (size_t)count * (4u + SPARSE_PAGE)) return 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t page;
        memcpy(&page, in + 4u + (size_t)i * (4u + SPARSE_PAGE), 4);
        if ((size_t)page * SPARSE_PAGE >= s->size) return 0;
    }
    if (!apply) return 1;
    for (size_t page = 0; page * SPARSE_PAGE < s->size; page++)       /* zero what may not be */
        if (s->touched[page]) memset(*s->base + page * SPARSE_PAGE, 0, SPARSE_PAGE);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *entry = in + 4u + (size_t)i * (4u + SPARSE_PAGE);
        uint32_t page;
        memcpy(&page, entry, 4);
        memcpy(*s->base + (size_t)page * SPARSE_PAGE, entry + 4, SPARSE_PAGE);
        s->touched[page] = 1;
    }
    return 1;
}

static sparse area0 = {&kr_rom, (2u << 20) + (128u << 10), rom_touched, "area-0"},
              p4 = {&kr_p4, 16u << 20, p4_touched, "on-chip"};
#endif

void kr_dev_register_state(void);
void kr_disc_register_state(void);
void kr_core_register_state(void);

static void register_state(void) {
    kr_core_register_state();
    kr_dev_register_state();
    kr_disc_register_state();
    kr_state_block_pages("ram", kr_ram, 16u << 20, KR_STATE_GAME, kr_ram_pages);
    kr_state_block_pages("video-ram", kr_vram, 8u << 20, KR_STATE_GAME, vram_pages);
    kr_state_block_pages("sound-ram", kr_aica_ram, 2u << 20, KR_STATE_GAME, sound_pages);
    kr_state_block("operand-cache", kr_ocram, sizeof kr_ocram, KR_STATE_GAME);
    kr_state_block("holly", kr_holly, sizeof kr_holly, KR_STATE_GAME);
#ifndef KR_STANDALONE
    kr_state_part("area-0", &(kr_state_code){sparse_size, sparse_save, sparse_load, &area0}, KR_STATE_GAME);
    kr_state_part("on-chip", &(kr_state_code){sparse_size, sparse_save, sparse_load, &p4}, KR_STATE_GAME);
#else
    kr_state_block("queue-controls", controls, sizeof controls, KR_STATE_GAME);
#endif
}

void kr_runtime_init(void) {
#ifdef KR_TRACE
    log_sq = getenv("KR_LOG_SQ") != NULL;
    sq_untracked = 0;
    memset(sites, 0, sizeof sites);
#endif
    memset(kr_ocram, 0, sizeof kr_ocram);
    memset(kr_ram_pages, 0, sizeof kr_ram_pages);
#ifndef KR_STANDALONE
    memset(rom_touched, 0, sizeof rom_touched);
    memset(p4_touched, 0, sizeof p4_touched);
#else
    memset(controls, 0, sizeof controls);
#endif
    memset(vram_pages, 0, sizeof vram_pages);
    memset(sound_pages, 0, sizeof sound_pages);
    kr_ram = calloc(1, 16u << 20);
    kr_vram = calloc(1, 8u << 20);
    kr_aica_ram = calloc(1, 2u << 20);
#ifndef KR_STANDALONE
    kr_p4 = calloc(1, 16u << 20);
    kr_rom = calloc(1, (2u << 20) + (128u << 10));
    if (!kr_ram || !kr_vram || !kr_aica_ram || !kr_p4 || !kr_rom) {
#else
    if (!kr_ram || !kr_vram || !kr_aica_ram) {
#endif
        fprintf(stderr, "katana-recomp: out of memory\n");
        exit(1);
    }
    register_state();
#ifndef KR_STANDALONE
    kr_aica_reset(kr_aica_ram);
#else
    kr_voice_reset(kr_aica_ram);
#endif
    kr_maple_reset();
}

static void warn_once(const char *what, uint32_t a) {
    static uint32_t seen[256];
    static unsigned n;
    for (unsigned i = 0; i < n; i++)
        if (seen[i] == (a & ~0xFFu)) return;
    if (n < 256) seen[n++] = a & ~0xFFu;
    fprintf(stderr, "katana-recomp: unhandled %s at %08x\n", what, a);
}

#ifndef KR_STANDALONE
static uint8_t kr_scratch[8];   /* sink for cache-array writes */
#endif

/* Video memory is kept in its 32-bit-path layout. On the 64-bit path consecutive 32-bit
 * words alternate between the two 4 MB banks. */
uint32_t kr_vram64_to_32(uint32_t off) {
    return ((off & 0x007FFFF8u) >> 1) | ((off & 4u) << 20) | (off & 3u);
}

static void texture_written(uint32_t address, uint32_t count) {
    uint32_t first = kr_vram64_to_32(address & ~7u), last = kr_vram64_to_32((address + 4u * (count - 1u)) & ~7u);
    kr_vram_written(first, last - first + 4u);
    kr_vram_written(first + 0x00400000u, last - first + 4u);
}

void kr_vram_put(uint32_t address, const uint32_t *words, unsigned count) {
    address &= 0x007FFFFCu;
    if (!count || count > (0x00800000u - address) / 4u) return;
    texture_written(address, count);
    for (unsigned i = 0; i < count; i++) memcpy(kr_vram + kr_vram64_to_32(address + 4u * i), &words[i], 4);
}

void kr_vram_move(uint32_t to, uint32_t from, uint32_t bytes) {
    uint32_t count = bytes / 4u;
    to &= 0x007FFFFCu;
    from &= 0x007FFFFCu;
    if (!count || to == from || count > (0x00800000u - (to > from ? to : from)) / 4u) return;
    texture_written(to, count);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at = 4u * (to < from ? i : count - 1u - i);
        memcpy(kr_vram + kr_vram64_to_32(to + at), kr_vram + kr_vram64_to_32(from + at), 4);
    }
}

/* Map an address outside main RAM to backing storage, or NULL. */
static uint8_t *backing(uint32_t a, uint32_t size) {
    if (KR_IN_CACHE_RAM(a)) return kr_cache_ram(a, size);       /* the virtual address, before physical aliasing */
#ifndef KR_STANDALONE
    if (a >= 0xFF000000u) return kr_p4_ptr(a);
    if (a >= 0xF0000000u && a < 0xF8000000u) { memset(kr_scratch, 0, sizeof kr_scratch); return kr_scratch; }
#else
    if (a - 0xFF000000u <= sizeof controls - size) return controls + (a - 0xFF000000u);
#endif
    if (a >= 0xE0000000u) return NULL;
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x04000000u && p < 0x08000000u) {
        if (p & 0x01000000u) return kr_vram + (p & 0x007FFFFFu);           /* 32-bit path */
        if (size > 4 || ((p & 3u) + size) > 4) return NULL;
        return kr_vram + kr_vram64_to_32(p & 0x007FFFFFu);                 /* 64-bit path */
    }
    if (p >= 0x00800000u && p < 0x00A00000u) return kr_aica_ram + (p & 0x001FFFFFu);
#ifndef KR_STANDALONE
    if (p + size <= (2u << 20) + (128u << 10)) {                    /* no boot-ROM content is used */
        rom_touched[p >> 12] = 1;
        rom_touched[(p + size - 1u) >> 12] = 1;
        return kr_rom + p;
    }
#endif
    if (p >= 0x005F6800u && p + size <= 0x005FA000u) return (uint8_t *)kr_holly + (p - 0x005F6800u);
    return NULL;
}

/* A read of video memory, as an offset on the 32-bit path, goes past the front end first:
 * it may have a frame the game is about to read back (kr_host.h). */
static void vram_read(uint32_t a, uint32_t size) {
    uint32_t p = a & 0x1FFFFFFFu;
    if (a >= 0xE0000000u || p < 0x04000000u || p >= 0x08000000u) return;
    kr_host_vram_read((p & 0x01000000u) ? (p & 0x007FFFFFu) : kr_vram64_to_32(p & 0x007FFFFFu), size);
}

/* Reads and writes that are not of main RAM. Nearly all are of the cache as memory or of the
 * store queues, which come first and need nothing else. The rest go to a device, or to storage. */
static uint32_t read_elsewhere(kr_ctx *c, uint32_t a, uint32_t size, const char *what) {
    uint32_t v = 0;
    const uint8_t *p;
    if (kr_is_ram(a)) p = kr_ram + (a & 0x00FFFFFFu);
    else {
#ifndef KR_STANDALONE
        if (kr_dev_read(c, a, size, &v)) return v;
#else
        (void)c;
#endif
        vram_read(a, size);
        p = backing(a, size);
    }
    if (!p) { warn_once(what, a); return 0; }
    if (size == 1) return *p;
    if (size == 2) { uint16_t half; memcpy(&half, p, 2); return half; }
    memcpy(&v, p, 4);
    return v;
}

static void write_elsewhere(kr_ctx *c, uint32_t a, uint32_t size, uint32_t v, const char *what) {
    (void)c;
    uint8_t *p;
    if (kr_is_ram(a)) { p = kr_ram + (a & 0x00FFFFFFu); kr_ram_written(a, size); }
#ifndef KR_STANDALONE
    else if (kr_dev_write(c, a, size, v)) return;
#endif
    else p = backing(a, size);
    if (!p) { warn_once(what, a); return; }
    stored(p, size);
    if (size == 1) *p = (uint8_t)v;
    else if (size == 2) { uint16_t half = (uint16_t)v; memcpy(p, &half, 2); }
    else memcpy(p, &v, 4);
}

uint8_t kr_read8_slow(kr_ctx *c, uint32_t a) {
    const uint8_t *p = KR_IN_CACHE_RAM(a) ? kr_cache_ram(a, 1) : NULL;
    return p ? *p : (uint8_t)read_elsewhere(c, a, 1, "read8");
}

uint16_t kr_read16_slow(kr_ctx *c, uint32_t a) {
    const uint8_t *p = KR_IN_CACHE_RAM(a) ? kr_cache_ram(a, 2) : NULL;
    if (p) { uint16_t v; memcpy(&v, p, 2); return v; }
    return (uint16_t)read_elsewhere(c, a, 2, "read16");
}

uint32_t kr_read32_slow(kr_ctx *c, uint32_t a) {
    const uint8_t *p = KR_IN_CACHE_RAM(a) ? kr_cache_ram(a, 4) : NULL;
    if (p) { uint32_t v; memcpy(&v, p, 4); return v; }
    if (KR_IN_STORE_QUEUES(a)) return c->sq[kr_sq_index(a)];
    return read_elsewhere(c, a, 4, "read32");
}

void kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v) {
    uint8_t *p = KR_IN_CACHE_RAM(a) ? kr_cache_ram(a, 1) : NULL;
    if (p) *p = v;
    else write_elsewhere(c, a, 1, v, "write8");
}

void kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v) {
    uint8_t *p = KR_IN_CACHE_RAM(a) ? kr_cache_ram(a, 2) : NULL;
    if (p) memcpy(p, &v, 2);
    else write_elsewhere(c, a, 2, v, "write16");
}

void kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v) {
    if (KR_IN_STORE_QUEUES(a)) { c->sq[kr_sq_index(a)] = v; return; }
    uint8_t *p = KR_IN_CACHE_RAM(a) ? kr_cache_ram(a, 4) : NULL;
    if (p) memcpy(p, &v, 4);
    else write_elsewhere(c, a, 4, v, "write32");
}

/* pref on a store-queue address sends that queue's 32 bytes to the external address
 * formed from QACR0/QACR1 (bits 4:2 give address bits 28:26). */
void kr_pref(kr_ctx *c, uint32_t a) { kr_pref_at(c, a, 0); }

void kr_pref_at(kr_ctx *c, uint32_t a, uint32_t pc) {
    if (a < 0xE0000000u || a >= 0xE4000000u) return;
    uint32_t q = (a >> 5) & 1u;
    uint32_t qacr; memcpy(&qacr, kr_p4 + 0x38u + 4u * q, 4);
    uint32_t ext = ((qacr & 0x1Cu) << 24) | (a & 0x03FFFFE0u);
#ifdef KR_TRACE
    if (log_sq) trace_flush(pc, ext, q);
#else
    (void)pc;
#endif
    const uint32_t *src = &c->sq[q * 8u];
#ifdef KR_TRACE
    if (kr_boundary_on && ext >= 0x10000000u && ext < 0x14000000u) {
        uint32_t sub = ext & 0x01FFFFFFu;
        kr_boundary_flush(pc, sub < 0x00800000u ? KR_DEV_TA_POLY : sub < 0x01000000u ? KR_DEV_TA_YUV : KR_DEV_TA_TEX);
    }
#endif
    if (ext >= 0x10000000u && ext < 0x14000000u) { kr_ta_write(c, ext, src); return; }
    for (int i = 0; i < 8; i++) kr_write32(c, ext + 4u * (uint32_t)i, src[i]);
}

/* ---- dispatch -------------------------------------------------------------------------- */

static kr_fn search(uint32_t target) {
    uint32_t lo = 0, hi = kr_fn_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (kr_fn_table[mid].addr < target) lo = mid + 1; else hi = mid;
    }
    return (lo < kr_fn_count && kr_fn_table[lo].addr == target) ? kr_fn_table[lo].fn : NULL;
}

/* A game calls the same few functions through pointers thousands of times a frame, so what was
 * found last is kept, one address to a place. The table it comes from never changes. */
static kr_fn lookup(uint32_t target) {
    static struct { uint32_t addr; kr_fn fn; } found[1024];         /* address 0 has no function */
    unsigned place = ((target >> 1) ^ (target >> 11)) % 1024u;
    if (found[place].addr != target) {
        found[place].fn = search(target);
        found[place].addr = target;
    }
    return found[place].fn;
}

#ifdef KR_STANDALONE
/* The game owns all code. Numeric keys in data are allowed to name only its C
 * callbacks. Never inspect bytes at the address to find a substitute. */
static void kr_call_once(kr_ctx *c, uint32_t target) {
    if (kr_is_ram(target)) target = 0x8C000000u | (target & 0x00FFFFFFu);
    kr_fn fn = lookup(target);
    if (!fn) {
        fprintf(stderr, "native: unbound callback %08x (caller %08x)\n", target, c->pr);
        abort();
    }
    fn(c);
}

enum { ON_NATIVE_STACK = 1 };
static int native_wait(uint32_t pc) { return pc == ON_NATIVE_STACK; }
void kr_core_register_state(void) { kr_safe_point_core(native_wait); }

void kr_call(kr_ctx *c, uint32_t target) {
    kr_call_depth++;
    kr_call_once(c, target);
    kr_call_depth--;
}

void kr_go_on(kr_ctx *c) {
    uint32_t checkpoint = c->resume;
    c->resume = 0;
    kr_call_depth = 1;
    kr_call_here = 0;
    kr_native_resume(c, checkpoint);
    kr_call_depth = 0;
}
#else
/* Code copied at run time. Library start-up copies small stubs to fixed places, such as
 * the exception and interrupt entry stubs a Katana program installs at VBR+0x100, +0x400
 * and +0x600. A call to an address with no function of its own is matched by content
 * against the known functions: if the bytes there are a copy of one, that function runs.
 * Their pool loads read the original's slots, which the installers patch before copying.
 * Matches are cached; the comparison window is long enough to be unambiguous in practice. */
#define COPY_WINDOW 32u
static struct { uint32_t addr; kr_fn fn; } copies[32];
static unsigned n_copies;

static kr_fn find_copy(uint32_t target) {
    for (unsigned i = 0; i < n_copies; i++)
        if (copies[i].addr == target) return copies[i].fn;
    uint32_t off = target & 0x00FFFFFFu;
    if (off + COPY_WINDOW > (16u << 20)) return NULL;
    const uint8_t *code = kr_ram + off;
    kr_fn found = NULL;
    for (uint32_t i = 0; i < kr_fn_count; i++) {
        uint32_t e = kr_fn_table[i].addr;
        if (!kr_is_ram(e) || e == target || (e & 0x00FFFFFFu) + COPY_WINDOW > (16u << 20)) continue;
        if (memcmp(kr_ram + (e & 0x00FFFFFFu), code, COPY_WINDOW) == 0) {
            if (found && found != kr_fn_table[i].fn) return NULL;    /* ambiguous */
            found = kr_fn_table[i].fn;
        }
    }
    if (found && n_copies < 32) {
        copies[n_copies].addr = target;
        copies[n_copies++].fn = found;
        fprintf(stderr, "katana-recomp: code at %08x is a copy of a known function\n", target);
    }
    return found;
}

extern const kr_fn_entry kr_continuation_table[];
extern const uint32_t kr_continuation_count;

static kr_fn lookup_continuation(uint32_t target) {
    uint32_t lo = 0, hi = kr_continuation_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (kr_continuation_table[mid].addr < target) lo = mid + 1; else hi = mid;
    }
    return (lo < kr_continuation_count && kr_continuation_table[lo].addr == target) ?
           kr_continuation_table[lo].fn : NULL;
}

static int resumable(uint32_t pc) {
    if (kr_is_ram(pc)) pc = 0x8C000000u | (pc & 0x00FFFFFFu);
    return lookup_continuation(pc) != NULL;
}

/* The copies found so far, in a save state: by the address of the function each one is,
 * since a function's place in this build is not its place in another. */
static size_t copies_size(void *user) { (void)user; return 4u + 8u * n_copies; }

static void copies_save(void *user, uint8_t *out) {
    (void)user;
    uint32_t n = n_copies;
    memcpy(out, &n, 4);
    for (unsigned i = 0; i < n_copies; i++) {
        uint32_t entry = 0;
        for (uint32_t k = 0; k < kr_fn_count; k++)
            if (kr_fn_table[k].fn == copies[i].fn) { entry = kr_fn_table[k].addr; break; }
        memcpy(out + 4u + 8u * i, &copies[i].addr, 4);
        memcpy(out + 8u + 8u * i, &entry, 4);
    }
}

static int copies_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    uint32_t n;
    if (size < 4u) return 0;
    memcpy(&n, in, 4);
    if (n > 32u || size != 4u + 8u * n) return 0;
    kr_fn fns[32];
    for (uint32_t i = 0; i < n; i++) {
        uint32_t entry;
        memcpy(&entry, in + 8u + 8u * i, 4);
        if (!(fns[i] = lookup(entry))) return 0;
    }
    if (!apply) return 1;
    n_copies = n;
    for (uint32_t i = 0; i < n; i++) {
        memcpy(&copies[i].addr, in + 4u + 8u * i, 4);
        copies[i].fn = fns[i];
    }
    return 1;
}

void kr_core_register_state(void) {
    kr_safe_point_core(resumable);
    kr_state_part("code-copies", &(kr_state_code){copies_size, copies_save, copies_load, NULL}, KR_STATE_GAME);
}

static void kr_call_once(kr_ctx *c, uint32_t target) {
    /* code in RAM is called through any mirror (P2 uncached aliases are common in start-up
     * and cache-control code); the dispatch table is keyed by the P1 (0x8C......) address */
    if (kr_is_ram(target)) target = 0x8C000000u | (target & 0x00FFFFFFu);
    kr_fn fn = lookup(target);
    if (!fn && kr_is_ram(target) && kr_hle_call(c, target)) return;
    if (!fn && kr_is_ram(target)) {
        /* "rte; nop" copied to a fixed place (Katana puts one at VBR+0): exception handlers
         * jump there to return. SPC is where the interrupted code resumes, which here is
         * the C caller further up. */
        uint32_t off = target & 0x00FFFFFFu;
        uint16_t w0, w1;
        memcpy(&w0, kr_ram + off, 2); memcpy(&w1, kr_ram + off + 2, 2);
        if (w0 == 0x002Bu && w1 == 0x0009u) { kr_rte(c); return; }
    }
    if (!fn && kr_is_ram(target)) fn = find_copy(target);
    if (fn) { fn(c); return; }
    fprintf(stderr, "katana-recomp: call to unknown function %08x (pr %08x)\n", target, c->pr);
    abort();
}

/* Goes on at c->resume, whose native callers have all returned. If the code there returns with
 * rts, what follows is at its guest PR: c->resume is left there for the next turn. */
static void go_on(kr_ctx *c) {
    uint32_t target = c->resume;
    if (kr_is_ram(target)) target = 0x8C000000u | (target & 0x00FFFFFFu);
#ifdef KR_TRACE
    if (kr_boundary_on) kr_boundary_resume(target, c);
#endif
    /* A loop can resume at its own entry address. Prefer the continuation
     * so the generated switch bypasses KR_ENTER and its event poll. */
    kr_fn fn = lookup_continuation(target);
    if (fn) {
        c->resume = target;   /* the switch also expects the canonical P1 address */
    } else {
        c->resume = 0;
        fn = lookup(target);
        if (!fn) {
            fprintf(stderr, "katana-recomp: unknown non-local resume target %08x (pr %08x)\n",
                    target, c->pr);
            abort();
        }
    }
    fn(c);
    if (c->resume == 0) c->resume = c->pr;
}

void kr_go_on(kr_ctx *c) {
    kr_call_depth = kr_call_here = 1;
    while (c->resume != 0) {
        kr_safe_point_reached(c);
        go_on(c);
    }
    kr_call_depth = 0;
}

void kr_call(kr_ctx *c, uint32_t target) {
    unsigned depth = kr_call_depth++;
    kr_call_once(c, target);

    /* A nested call returns to its generated caller even when that call requested a
     * non-local continuation. Only once all generated frames have unwound does the outer
     * trampoline transfer control to the pending interior label. */
    if (depth == 0) {
        while (c->resume != 0) {
            kr_safe_point_reached(c);           /* nothing generated is on the stack here */
            go_on(c);
        }
    }
    kr_call_depth--;
}

#endif

/* ---- a port (kr_port.h) --------------------------------------------------------------------- */

int kr_port_off;
uint32_t kr_port_entry, kr_port_running[KR_PORT_DEEPEST];
kr_port_holder kr_port_held[4096];
static uint32_t port_revision;
void kr_port_register(uint32_t revision) { port_revision = revision; }
uint32_t kr_port_revision(void) { return port_revision; }

/* It has asked for something in the operand cache's memory, which the game has not switched on, or beyond its end. */
_Noreturn void kr_port_nothing_at(uint32_t address);
void kr_port_nothing_at(uint32_t address) {
    fprintf(stderr, "katana-recomp: the port asks for memory in the operand cache, at %08x, where there is none\n", address);
    abort();
}

_Noreturn void kr_port_too_deep(uint32_t address);
void kr_port_too_deep(uint32_t address) {
    fprintf(stderr, "katana-recomp: %08x is called from %u routines in C, one inside the other: more than there is room for\n", address,
            KR_PORT_DEEPEST);
    abort();
}

float (*kr_port_given)(int n, float otherwise);
void (*kr_port_given_room)(uint32_t at, uint32_t bytes);
#define BACK_IN_C 0x8C000001u

#ifdef KR_STANDALONE
void kr_port_event_at(kr_ctx *c, uint32_t pc) {
    kr_event_at(c, pc);
    if (!kr_safe_point_due) return;
    /* Rollback preserves the actual C stack. Disk saves wait for CAN_SAVE. */
    unsigned here = kr_call_here;
    kr_call_here = kr_call_depth;
    kr_safe_point_offer(c, ON_NATIVE_STACK);
    kr_safe_point_reached(c);
    c->resume = 0;
    kr_call_here = here;
}

void kr_port_event(kr_ctx *c, uint32_t entry) { kr_port_event_at(c, entry); }

static void call_until(kr_ctx *c, uint32_t target, uint32_t back) {
    c->pr = back;
    kr_call_once(c, target);
}
#else
/* Something is due. After an interrupt the game goes on where it was, at pc: generated code would
 * unwind and be entered there again. Whoever calls this is still there and just goes on. A handler
 * may also wake another of the game's tasks. That one runs from here until it gives the CPU back.
 * If the game has a stack of its own, this is as good a safe point as any (kr_state.h), after an
 * interrupt or without one. Returns whether there was one. */
static int interrupted(kr_ctx *c, uint32_t pc) {
    kr_event_at(c, pc);
    int was = c->resume != 0;
    if (!was) {
        if (!kr_safe_point_due) return 0;
        c->resume = pc;
        kr_safe_point_offer(c, pc);
    }
    for (kr_safe_point_reached(c); c->resume != pc; kr_safe_point_reached(c)) go_on(c);
    c->resume = 0;
    return was;
}

/* Generated code that was interrupted as it entered a routine enters it once more, which takes
 * its time once more. */
static int entered_again(kr_ctx *c) {
    (void)c;
    KR_SPEND_AT(KR_CYCLES_PER_CALL, 0u);
    return kr_cycles >= kr_next_event;
}

void kr_port_event_at(kr_ctx *c, uint32_t pc) {
    while (interrupted(c, pc) && !resumable(pc) && entered_again(c)) {}
}

/* The same for a routine in C, which is at no address: it gets one of its own while it waits.
 * entry is the routine it stands for if it is only being entered, or 0. */
void kr_port_event(kr_ctx *c, uint32_t entry) {
    uint32_t pc = 0x8C000003u + 4u * kr_port_waits++;
    unsigned here = kr_call_here;
    kr_call_here = kr_call_depth;
    while (interrupted(c, pc) && entry) {
        KR_TRACE_ENTRY(entry);
        if (!entered_again(c)) break;
    }
    kr_call_here = here;
    kr_port_waits--;
}

/* Calls generated code from a routine in C. If that unwinds, for an interrupt or because the CPU
 * goes to another of the game's tasks, whose code then returns elsewhere, all goes on from here
 * until something returns to an address that is no code's: ours. */
static void call_until(kr_ctx *c, uint32_t target, uint32_t back) {
    unsigned here = kr_call_here;
    kr_call_here = kr_call_depth;
    c->pr = back;
    kr_call_once(c, target);
    if (c->resume == 0 && c->pr != back) c->resume = c->pr;
    while (c->resume != 0) {
        kr_safe_point_reached(c);
        if (c->resume == back) break;
        go_on(c);
    }
    c->resume = 0;
    kr_call_here = here;
}
#endif
void kr_port_call(kr_ctx *c, uint32_t target) {
    uint32_t pr = c->pr;
    call_until(c, target, BACK_IN_C);
    c->pr = pr;
}

/* In C, where the recompiled code could go on at pc instead: the machine is what it would be at a safe point there. At a
 * routine's own address it would only be entered. */
static void save_for(void *user) {
    void (*save)(kr_ctx *) = kr_port_saver;
    kr_port_saver = NULL;
    save(user);
}
void kr_port_save_here(kr_ctx *c, uint32_t pc) {
    if (kr_port_shown + 1u != kr_port_depth || kr_safe_point_held || c->resume) return;
#ifdef KR_STANDALONE
    kr_ctx saved = *c;
    saved.resume = pc;
    if (!kr_native_can_resume(&saved)) {
#else
    if (!lookup_continuation(pc) && !lookup(pc)) {
#endif
        fprintf(stderr, "katana-recomp: state: the port at %08x says that the game could go on at %08x, where nothing begins\n",
                kr_port_outermost, pc);
        abort();
    }
    kr_port_shown++;
    c->resume = pc;
    kr_on_host_stack(save_for, c);
    c->resume = 0;
    kr_port_shown--;
}

/* The address that the original goes on at is code, but the C runs in its place, so nothing else can get there. */
void kr_port_call_seen_from(kr_ctx *c, uint32_t target, uint32_t back) { call_until(c, target, back); }
void kr_port_call_from(kr_ctx *c, uint32_t target, uint32_t back) {
    unsigned shown = kr_port_shown;
    if (shown + 1u == kr_port_depth) kr_port_shown++;
    if (kr_port_depth) kr_port_running[kr_port_depth - 1u] = kr_port_next_entry();      /* LET_GO in kr_port.h */
    call_until(c, target, back);
    kr_port_shown = shown;
}

#ifndef KR_STANDALONE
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

#endif

/* The native port also reports the game's own assertion sites. */
void kr_trapa(kr_ctx *c, uint32_t imm, uint32_t pc) {
    fprintf(stderr, "katana-recomp: trapa #%u at %08x\n", imm, pc);
    (void)c;
}

/* ---- status register and FPU control ---------------------------------------------------- */

uint32_t kr_get_sr(const kr_ctx *c) {
    return c->sr | (c->t & 1u) | ((c->s & 1u) << 1) | ((c->q & 1u) << 8) | ((c->m & 1u) << 9);
}

void kr_set_sr(kr_ctx *c, uint32_t v) {
    uint32_t old_rb = c->sr & KR_SR_RB;
    uint32_t old_mask = (c->sr & KR_SR_BL) ? 16u : (c->sr & KR_SR_IMASK) >> 4;
    uint32_t new_mask = (v & KR_SR_BL) ? 16u : (v & KR_SR_IMASK) >> 4;
    if (new_mask < old_mask) kr_next_event = kr_cycles;   /* unmasked: deliver anything pending */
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

#ifndef KR_STANDALONE
void kr_rte(kr_ctx *c) {
    kr_set_sr(c, c->ssr);
    if (c->spc != 0) c->resume = c->spc;
}
#endif

/* ---- vector instructions ------------------------------------------------------------------ */

/* Reduce the integer phase before converting to radians. Host libm
 * results can differ by a binary32 step under FE_TOWARDZERO. The sine
 * series through x^19 on [0, pi/2] has remainder below 3e-16 before
 * rounding. Explicit endpoints keep whole quarter turns exact. */
float kr_turn_sine(uint32_t phase) {
    unsigned step = phase & 0x3FFFu;
    if (phase & 0x4000u) step = 0x4000u - step;
    if (!step) return 0.0f;
    if (step == 0x4000u) return (phase & 0x8000u) ? -1.0f : 1.0f;
    double x = step * (6.283185307179586 / 65536.0);
    double z = x * x;
    double p = -1.0 / 121645100408832000.0;
    p =  1.0 / 355687428096000.0 + z * p;
    p = -1.0 / 1307674368000.0 + z * p;
    p =  1.0 / 6227020800.0 + z * p;
    p = -1.0 / 39916800.0 + z * p;
    p =  1.0 / 362880.0 + z * p;
    p = -1.0 / 5040.0 + z * p;
    p =  1.0 / 120.0 + z * p;
    p = -1.0 / 6.0 + z * p;
    float value = (float)(x * (1.0 + z * p));
    return (phase & 0x8000u) ? -value : value;
}

#ifndef KR_STANDALONE
void kr_fsca(kr_ctx *c, int n) {
    kr_setf(c, n, kr_turn_sine(c->fpul));
    kr_setf(c, n + 1, kr_turn_sine(c->fpul + 0x4000u));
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
#endif
