/* Save states and safe points (kr_state.h, docs/state.md).
 *
 * A snapshot: "KRSTATE1", the version and the number of parts as two 32-bit words, then
 * each part (the context first, as "cpu"): its name's length (one byte), the name, its
 * flags (one byte), its size (64 bits) and its bytes. Words are little-endian.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_state.h"
#ifdef KR_STANDALONE
#include "kr/kr_native.h"
#endif

#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PARTS 128u
#define NAME_MAX 31u
#ifdef KR_STANDALONE
#define VERSION 0x4e000001u   /* Explicit native loop checkpoints, no generated return addresses. */
#else
#define VERSION 1u
#endif

typedef struct {
    char name[NAME_MAX + 1];
    unsigned flags;
    void *data;                 /* a block */
    size_t size;
    uint8_t *pages;             /* a block's dirty byte per page, or NULL */
    uint8_t *shadow;            /* while rewinding: its bytes at the newest checkpoint */
    kr_state_code code;         /* or a part with code */
    kr_state_keep keep;         /* and what it puts into a checkpoint, if not what it saves */
    int has_code, has_keep;
} part;

static part parts[MAX_PARTS];
static unsigned part_count;

int kr_safe_point_due;
unsigned kr_safe_point_held;
unsigned kr_call_depth, kr_call_here = 1;
unsigned kr_port_depth, kr_port_waits, kr_port_shown;
void (*kr_port_saver)(kr_ctx *c);
uint32_t kr_port_outermost, kr_port_stack;
static int unwinding;
static kr_safe_point_fn safe_fn;
static void *safe_user;
static int (*resumable)(uint32_t pc);
static int (*leave_stack)(void);        /* these two while the game has one of its own */
static void (*run_errand)(void (*fn)(void *arg), void *arg);

static uint8_t *scratch;        /* a code part's bytes, for hashing */
static size_t scratch_size;

static void ring_free(void);

/* The parts are kept in the order of their names, so that a snapshot does not depend on
 * the order modules happened to register in. */
static part *named(const char *name) {
    size_t n = strlen(name);
    if (!n || n > NAME_MAX || !strcmp(name, "cpu")) {
        fprintf(stderr, "katana-recomp: a state part cannot be named \"%s\"\n", name);
        abort();
    }
    unsigned at = 0;
    while (at < part_count && strcmp(parts[at].name, name) < 0) at++;
    ring_free();                    /* checkpoints and shadows are of the parts as they were */
    if (at < part_count && !strcmp(parts[at].name, name)) return &parts[at];
    if (part_count == MAX_PARTS) {
        fprintf(stderr, "katana-recomp: more than %u state parts\n", MAX_PARTS);
        abort();
    }
    memmove(&parts[at + 1], &parts[at], (part_count - at) * sizeof *parts);
    part_count++;
    part *p = &parts[at];
    memset(p, 0, sizeof *p);
    memcpy(p->name, name, n + 1);
    return p;
}

void kr_state_block(const char *name, void *data, size_t size, unsigned flags) {
    part *p = named(name);
    p->flags = flags;
    p->data = data;
    p->size = size;
    p->pages = NULL;
    p->has_code = p->has_keep = 0;
}

void kr_state_block_pages(const char *name, void *data, size_t size, unsigned flags, uint8_t *pages) {
    if (!size || size % KR_STATE_PAGE || size / KR_STATE_PAGE > 0x100000u) {
        fprintf(stderr, "katana-recomp: state part \"%s\" is not a whole number of pages\n", name);
        abort();
    }
    kr_state_block(name, data, size, flags);
    named(name)->pages = pages;
}

void kr_state_part(const char *name, const kr_state_code *code, unsigned flags) {
    part *p = named(name);
    p->flags = flags;
    p->data = NULL;
    p->size = 0;
    p->pages = NULL;
    p->code = *code;
    p->has_code = 1;
    p->has_keep = 0;
}

void kr_state_part_keep(const char *name, const kr_state_keep *keep) {
    part *p = named(name);
    if (!p->has_code) {
        fprintf(stderr, "katana-recomp: state part \"%s\" has no code to keep it by\n", name);
        abort();
    }
    p->keep = *keep;
    p->has_keep = 1;
}

/* ---- safe points ------------------------------------------------------------------------------ */

void kr_safe_points(kr_safe_point_fn fn, void *user) {
    safe_fn = fn;
    safe_user = user;
    kr_safe_point_due = 0;                  /* the first is after the next vertical blank */
    if (!fn) unwinding = 0;
}

void kr_safe_point_core(int (*fn)(uint32_t pc)) { resumable = fn; }

void kr_safe_point_offer(kr_ctx *c, uint32_t pc) {
    if (!kr_safe_point_due || !safe_fn || !resumable || kr_safe_point_held || kr_call_depth != kr_call_here) return;
    if (kr_port_depth && !leave_stack) return;          /* nothing could go back into the middle of a C function */
    /* Already unwinding (an interrupt returned): the outermost call goes on from c->resume,
     * which is a safe point. Otherwise make one where a continuation resumes exactly at
     * this poll. A function's entry has none: resuming there would run its entry again,
     * so wait for the next poll. */
    if (!c->resume) {
        if (!pc || !resumable(pc)) return;
        c->resume = pc;
    }
    kr_safe_point_due = 0;
    unwinding = 1;
}

void kr_safe_point_stack(int (*leave)(void), void (*errand)(void (*fn)(void *arg), void *arg)) {
    leave_stack = leave;
    run_errand = errand;
}

void kr_on_host_stack(void (*fn)(void *arg), void *arg) {
    if (run_errand) run_errand(fn, arg);
    else fn(arg);
}

void kr_safe_point_now(kr_ctx *c) {
    if (safe_fn) safe_fn(c, safe_user);
}

void kr_safe_point_reached(kr_ctx *c) {
    if (!unwinding) return;
    unwinding = 0;
    if (!leave_stack || !leave_stack()) kr_safe_point_now(c);
}

/* ---- snapshots -------------------------------------------------------------------------------- */

static size_t part_size(const part *p) {
    return p->has_code ? p->code.size(p->code.user) : p->size;
}

static size_t header_size(const char *name) { return 1u + strlen(name) + 1u + 8u; }

/* Whether it is in a snapshot, or only in checkpoints */
static int is_saved(const part *p) { return !(p->flags & KR_STATE_REWIND_ONLY); }

static unsigned saved_count(void) {
    unsigned n = 1;                         /* the context */
    for (unsigned i = 0; i < part_count; i++) n += is_saved(&parts[i]);
    return n;
}

size_t kr_state_size(void) {
    size_t n = 8u + 8u + header_size("cpu") + sizeof(kr_ctx);
    for (unsigned i = 0; i < part_count; i++)
        if (is_saved(&parts[i])) n += header_size(parts[i].name) + part_size(&parts[i]);
    return n;
}

static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4u; i++) p[i] = (uint8_t)(v >> (8u * i));
}

static uint32_t get32(const uint8_t *p) {
    uint32_t v = 0;
    for (unsigned i = 0; i < 4u; i++) v |= (uint32_t)p[i] << (8u * i);
    return v;
}

static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32; }

static uint8_t *put_header(uint8_t *at, const char *name, unsigned flags, uint64_t size) {
    size_t n = strlen(name);
    *at++ = (uint8_t)n;
    memcpy(at, name, n);
    at += n;
    *at++ = (uint8_t)flags;
    put32(at, (uint32_t)size);
    put32(at + 4, (uint32_t)(size >> 32));
    return at + 8;
}

size_t kr_state_save(const kr_ctx *c, uint8_t *out, size_t size) {
    size_t need = kr_state_size();
    if (size < need || !kr_state_can_save()) return 0;
    uint8_t *at = out;
    memcpy(at, "KRSTATE1", 8);
    put32(at + 8, VERSION);
    put32(at + 12, saved_count());
    at += 16;
    at = put_header(at, "cpu", KR_STATE_GAME, sizeof *c);
    memcpy(at, c, sizeof *c);
    at += sizeof *c;
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (!is_saved(p)) continue;
        size_t n = part_size(p);
        at = put_header(at, p->name, p->flags, n);
        if (p->has_code) p->code.save(p->code.user, at);
        else memcpy(at, p->data, n);
        at += n;
    }
    return (size_t)(at - out);
}

int kr_state_save_soon(kr_ctx *c, void (*save)(kr_ctx *c)) {
    int can = kr_state_can_save();
    kr_port_saver = can ? NULL : save;
    if (can) save(c);
    return can;
}

/* Read one part's header at *at: its name must be want; returns its bytes and size. */
static const uint8_t *take(const uint8_t **at, const uint8_t *end, const char *want, uint64_t *size) {
    const uint8_t *p = *at;
    size_t n = strlen(want);
    if ((size_t)(end - p) < 1u || p[0] != n || (size_t)(end - p) < 1u + n + 1u + 8u || memcmp(p + 1, want, n))
        return NULL;
    p += 1u + n + 1u;
    *size = get64(p);
    p += 8;
    if (*size > (uint64_t)(end - p)) return NULL;
    *at = p + *size;
    return p;
}

static int ring_restart(void);

int kr_state_load(kr_ctx *c, const uint8_t *in, size_t size) {
    if (size < 16u || memcmp(in, "KRSTATE1", 8) || get32(in + 8) != VERSION || get32(in + 12) != saved_count())
        return 0;
    const uint8_t *end = in + size, *at = in + 16;
    const uint8_t *data[MAX_PARTS + 1];
    uint64_t sizes[MAX_PARTS + 1];
    /* First check every part, so that a snapshot that does not fit changes nothing. */
    if (!(data[0] = take(&at, end, "cpu", &sizes[0])) || sizes[0] != sizeof *c) return 0;
    kr_ctx saved;
    memcpy(&saved, data[0], sizeof saved);
#ifdef KR_STANDALONE
    if (!kr_native_can_resume(&saved)) return 0;
#else
    if (!saved.resume) return 0;                /* generated code goes on from there */
#endif
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (!is_saved(p)) {
            data[i + 1] = NULL;
            sizes[i + 1] = 0;
            continue;
        }
        if (!(data[i + 1] = take(&at, end, p->name, &sizes[i + 1]))) return 0;
        if (!p->has_code && sizes[i + 1] != p->size) return 0;
        if (p->has_code && !p->code.load(p->code.user, data[i + 1], (size_t)sizes[i + 1], 0)) return 0;
    }
    if (at != end) return 0;
    *c = saved;
    fesetround((c->fpscr & KR_FPSCR_RM) == 1 ? FE_TOWARDZERO : FE_TONEAREST);
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (p->has_code) p->code.load(p->code.user, data[i + 1], (size_t)sizes[i + 1], 1);
        else if (is_saved(p)) memcpy(p->data, data[i + 1], p->size);
    }
    ring_restart();                 /* the checkpoints were of another history */
    return 1;
}

/* ---- fingerprints ---------------------------------------------------------------------------- */

/* Four lanes, so that the multiplications can overlap: a fingerprint of the whole machine
 * is some 26 MB, once a frame. Words are read in the host's order, little-endian on every
 * host this runs on. */
#define MUL UINT64_C(0x9E3779B97F4A7C15)

static uint64_t lane(uint64_t h, uint64_t w) {
    h = (h ^ w) * MUL;
    return h ^ (h >> 29);
}

/* 0/0 is FFC00000 on x86 and 7FC00000 on ARM: a number that is none, with a sign and without.
 * No arithmetic tells the two apart, so they count as the same: w without the sign, in each
 * half that is one of them. */
static uint64_t signless(uint64_t w) {
    const uint64_t rest = UINT64_C(0x7FFFFFFF7FFFFFFF);
    uint64_t others = ((w & rest) ^ UINT64_C(0x7FC000007FC00000)) + rest;  /* the top bit of a half that is none */
    return w & (others | rest);
}

static uint64_t mix(uint64_t h, const uint8_t *p, size_t n) {
    uint64_t a = h, b = h ^ UINT64_C(0x243F6A8885A308D3), c = h ^ UINT64_C(0x13198A2E03707344),
             d = h ^ UINT64_C(0xA4093822299F31D0);
    while (n >= 32u) {
        uint64_t w[4];
        memcpy(w, p, 32);
        a = lane(a, signless(w[0]));
        b = lane(b, signless(w[1]));
        c = lane(c, signless(w[2]));
        d = lane(d, signless(w[3]));
        p += 32;
        n -= 32;
    }
    h = lane(lane(lane(lane(h, a), b), c), d);
    while (n >= 8u) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = lane(h, signless(w));
        p += 8;
        n -= 8;
    }
    if (n >= 4u) {
        h = lane(h, signless(get32(p)));
        p += 4;
        n -= 4;
    }
    while (n--) h = lane(h, *p++);
    return h;
}

/* Main memory without the stretches in `without`, which are in order. */
static uint64_t mix_ram(uint64_t h, const uint8_t *ram, size_t size, const kr_state_range *without, unsigned count) {
    size_t at = 0;
    for (unsigned i = 0; i < count; i++) {
        h = mix(h, ram + at, without[i].from - at);
        at = without[i].to;
    }
    return mix(h, ram + at, size - at);
}

static uint8_t *scratch_of(size_t n) {
    if (n <= scratch_size) return scratch;
    uint8_t *grown = realloc(scratch, n);
    if (!grown) {
        fprintf(stderr, "katana-recomp: out of memory for a state fingerprint\n");
        abort();
    }
    scratch_size = n;
    return scratch = grown;
}

static uint64_t hash(const kr_ctx *c, unsigned flags, const kr_state_range *without, unsigned count) {
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    if (flags & KR_STATE_GAME) h = mix(mix(h, (const uint8_t *)"cpu", 3), (const uint8_t *)c, sizeof *c);
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (!(p->flags & flags)) continue;
        if (flags & KR_STATE_MEMORY && strcmp(p->name, "ram") && strcmp(p->name, "operand-cache")) continue;
        h = mix(h, (const uint8_t *)p->name, strlen(p->name));
        if (!p->has_code) {
            h = strcmp(p->name, "ram") ? mix(h, p->data, p->size) : mix_ram(h, p->data, p->size, without, count);
            continue;
        }
        size_t n = p->code.size(p->code.user);
        p->code.save(p->code.user, scratch_of(n));
        h = mix(h, scratch, n);
    }
    return h;
}

uint64_t kr_state_hash(const kr_ctx *c, unsigned flags) { return hash(c, flags, NULL, 0); }

uint64_t kr_state_hash_live(const kr_ctx *c, const kr_state_range *without, unsigned count, unsigned flags) {
    kr_ctx live = *c;
    memset(live.r, 0, 8 * sizeof live.r[0]);
    memset(live.rbank, 0, sizeof live.rbank);
    memset(live.fr, 0, 12 * sizeof live.fr[0]);
    live.t = live.fpul = live.ssr = live.spc = live.sgr = 0;
    uint32_t top = c->r[15] & 0x00FFFFFFu;
    if (!top) top = 16u << 20;
    kr_state_range out[KR_STATE_RANGES + 1u] = {{top > KR_STATE_STACK ? top - KR_STATE_STACK : 0, top}};
    unsigned n = 1;
    for (unsigned i = 0; i < count && n <= KR_STATE_RANGES; i++) {          /* put each in its place */
        unsigned at = n++;
        for (; at && out[at - 1u].from > without[i].from; at--) out[at] = out[at - 1u];
        out[at] = without[i];
    }
    for (unsigned i = 1; i < n; i++) {                                       /* one that reaches into the next ends there */
        if (out[i].from < out[i - 1u].to) out[i].from = out[i - 1u].to;
        if (out[i].to < out[i].from) out[i].to = out[i].from;
    }
    return hash(&live, KR_STATE_GAME | flags, out, n);
}

/* ---- rewinding ------------------------------------------------------------------------------------
 * Kept besides the live state: a shadow of each block with pages, its bytes at the newest
 * checkpoint; and for each checkpoint the context, every part without pages (as a snapshot
 * holds it), and, once the next one is taken, the pages written in between as they were at
 * this one: its undo pages. A checkpoint moves each page written since the last into the
 * shadow and keeps the shadow's old bytes as the last checkpoint's undo. A rewind puts back
 * the pages written since the newest checkpoint from the shadow, then each checkpoint's undo
 * pages, newest first, down to the one wanted, then that checkpoint's other parts. A part that
 * keeps itself some other way (kr_state_part_keep) writes its own bytes for a checkpoint, and is
 * told when that checkpoint goes. */

typedef struct {
    uint64_t id;
    kr_ctx ctx;
    uint8_t *rest;                  /* the parts without pages: each one's size (64 bits), then its bytes */
    size_t rest_size, rest_cap;
    uint32_t *undo;                 /* part << 20 | page */
    uint8_t *undo_bytes;            /* KR_STATE_PAGE bytes for each */
    size_t undo_count, undo_cap;
} checkpoint;

static checkpoint *ring;
static unsigned ring_size, ring_first, ring_count;  /* oldest first: ring[(ring_first + i) % ring_size] */
static int verifying;
static unsigned long unmarked;

static checkpoint *nth(unsigned i) { return &ring[(ring_first + i) % ring_size]; }

static void put64(uint8_t *p, uint64_t v) {
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

/* A part's bytes in a checkpoint: how many. */
static size_t rest_size(const part *p) { return p->has_keep ? p->keep.size : part_size(p); }

/* A checkpoint goes: say so to the parts that keep something for it. */
static void forget(checkpoint *cp) {
    const uint8_t *at = cp->rest;
    if (!cp->rest_size) return;
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (p->pages || (p->flags & KR_STATE_FILE_ONLY)) continue;
        uint64_t n = get64(at);
        at += 8;
        if (p->has_keep) p->keep.drop(p->code.user, at);
        at += n;
    }
    cp->rest_size = 0;
}

static void forget_from(unsigned first) {
    for (unsigned i = first; i < ring_count; i++) forget(nth(i));
    if (first < ring_count) ring_count = first;
}

static void ring_free(void) {
    forget_from(0);
    for (unsigned i = 0; i < ring_size; i++) {
        free(ring[i].rest);
        free(ring[i].undo);
        free(ring[i].undo_bytes);
    }
    free(ring);
    ring = NULL;
    ring_size = ring_first = ring_count = 0;
    for (unsigned i = 0; i < part_count; i++) {
        free(parts[i].shadow);
        parts[i].shadow = NULL;
    }
}

/* No checkpoint, the shadows from the live state and every page unmarked. */
static int ring_restart(void) {
    if (!ring_size) return 1;
    forget_from(0);
    ring_first = 0;
    for (unsigned i = 0; i < part_count; i++) {
        part *p = &parts[i];
        if (!p->pages) continue;
        if (!p->shadow && !(p->shadow = malloc(p->size))) {
            ring_free();
            return 0;
        }
        memcpy(p->shadow, p->data, p->size);
        memset(p->pages, 0, p->size / KR_STATE_PAGE);
    }
    return 1;
}

int kr_state_ring(unsigned depth) {
    ring_free();
    if (!depth) return 1;
    if (!(ring = calloc(depth, sizeof *ring))) return 0;
    ring_size = depth;
    return ring_restart();
}

void kr_state_verify_pages(int on) { verifying = on; }
unsigned long kr_state_unmarked(void) { return unmarked; }
int kr_state_verifying(void) { return verifying; }

void kr_state_unmarked_found(const char *where, size_t offset) {
    if (unmarked++ < 20u)
        fprintf(stderr, "katana-recomp: state: %s at offset 0x%llx was written and not marked\n", where, (unsigned long long)offset);
}
unsigned kr_state_kept(void) { return ring_count; }
uint64_t kr_state_kept_id(unsigned i) { return i < ring_count ? nth(i)->id : 0; }

static int keep_undo(checkpoint *cp, unsigned index, size_t page, const uint8_t *bytes) {
    if (cp->undo_count == cp->undo_cap) {
        size_t cap = cp->undo_cap ? 2u * cp->undo_cap : 256u;
        uint32_t *undo = realloc(cp->undo, cap * sizeof *undo);
        if (!undo) return 0;
        cp->undo = undo;
        uint8_t *grown = realloc(cp->undo_bytes, cap * KR_STATE_PAGE);
        if (!grown) return 0;
        cp->undo_bytes = grown;
        cp->undo_cap = cap;
    }
    cp->undo[cp->undo_count] = (uint32_t)index << 20 | (uint32_t)page;
    memcpy(cp->undo_bytes + cp->undo_count * KR_STATE_PAGE, bytes, KR_STATE_PAGE);
    cp->undo_count++;
    return 1;
}

int kr_state_checkpoint(const kr_ctx *c, uint64_t id) {
    if (!ring_size || !c->resume || (ring_count && id <= nth(ring_count - 1)->id)) return 0;
    checkpoint *last = ring_count ? nth(ring_count - 1) : NULL;
    /* The first takes the shadows whole: whatever was written before it, marked or not
     * (a boot image read into memory, a snapshot loaded), is what it starts from. */
    if (!last && !ring_restart()) return 0;
    for (unsigned i = 0; last && i < part_count; i++) {
        part *p = &parts[i];
        if (!p->pages) continue;
        size_t pages = p->size / KR_STATE_PAGE;
        for (size_t k = 0; k < pages; k++) {
            uint8_t *live = (uint8_t *)p->data + k * KR_STATE_PAGE, *shadow = p->shadow + k * KR_STATE_PAGE;
            if (!p->pages[k] && !verifying) continue;
            if (memcmp(live, shadow, KR_STATE_PAGE)) {
                if (!p->pages[k] && unmarked++ < 20u)
                    fprintf(stderr, "katana-recomp: state: page %llu of %s (offset 0x%llx) was written and not marked\n",
                            (unsigned long long)k, p->name, (unsigned long long)(k * KR_STATE_PAGE));
                if (last && !keep_undo(last, i, k, shadow)) {
                    fprintf(stderr, "katana-recomp: out of memory for a rewind checkpoint\n");
                    abort();
                }
                memcpy(shadow, live, KR_STATE_PAGE);
            }
            p->pages[k] = 0;
        }
    }
    checkpoint *cp;
    if (ring_count == ring_size) {          /* the oldest goes, and its buffers serve the new one */
        cp = nth(0);
        forget(cp);
        ring_first = (ring_first + 1u) % ring_size;
        ring_count--;
    } else {
        cp = nth(ring_count);
    }
    size_t need = 0;
    for (unsigned i = 0; i < part_count; i++)
        if (!parts[i].pages && !(parts[i].flags & KR_STATE_FILE_ONLY)) need += 8u + rest_size(&parts[i]);
    if (need > cp->rest_cap) {
        uint8_t *grown = realloc(cp->rest, need + need / 8u);
        if (!grown) {
            fprintf(stderr, "katana-recomp: out of memory for a rewind checkpoint\n");
            abort();
        }
        cp->rest = grown;
        cp->rest_cap = need + need / 8u;
    }
    uint8_t *at = cp->rest;
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (p->pages || (p->flags & KR_STATE_FILE_ONLY)) continue;
        size_t n = rest_size(p);
        put64(at, n);
        at += 8;
        if (p->has_keep) p->keep.keep(p->code.user, at);
        else if (p->has_code) p->code.save(p->code.user, at);
        else memcpy(at, p->data, n);
        at += n;
    }
    cp->rest_size = need;
    cp->id = id;
    cp->ctx = *c;
    cp->undo_count = 0;
    ring_count++;
    return 1;
}

int kr_state_rewind(kr_ctx *c, uint64_t id) {
    unsigned target = ring_count;
    while (target && nth(target - 1)->id != id) target--;
    if (!target--) return 0;
    checkpoint *cp = nth(target);
    /* Every part with code has to take its bytes before anything changes. */
    const uint8_t *at = cp->rest;
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (p->pages || (p->flags & KR_STATE_FILE_ONLY)) continue;
        uint64_t n = get64(at);
        at += 8;
        if (p->has_keep) { if (n != p->keep.size) return 0; }
        else if (p->has_code ? !p->code.load(p->code.user, at, (size_t)n, 0) : n != p->size) return 0;
        at += n;
    }
    for (unsigned i = 0; i < part_count; i++) {
        part *p = &parts[i];
        if (!p->pages) continue;
        size_t pages = p->size / KR_STATE_PAGE;
        for (size_t k = 0; k < pages; k++) {
            if (!p->pages[k]) continue;
            memcpy((uint8_t *)p->data + k * KR_STATE_PAGE, p->shadow + k * KR_STATE_PAGE, KR_STATE_PAGE);
            p->pages[k] = 0;
        }
    }
    for (unsigned j = ring_count - 1u; j-- > target;) {
        const checkpoint *u = nth(j);
        for (size_t r = 0; r < u->undo_count; r++) {
            part *p = &parts[u->undo[r] >> 20];
            size_t k = u->undo[r] & 0xFFFFFu;
            const uint8_t *bytes = u->undo_bytes + r * KR_STATE_PAGE;
            memcpy((uint8_t *)p->data + k * KR_STATE_PAGE, bytes, KR_STATE_PAGE);
            memcpy(p->shadow + k * KR_STATE_PAGE, bytes, KR_STATE_PAGE);
        }
    }
    at = cp->rest;
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (p->pages || (p->flags & KR_STATE_FILE_ONLY)) continue;
        uint64_t n = get64(at);
        at += 8;
        if (p->has_keep) p->keep.back(p->code.user, at);
        else if (p->has_code) p->code.load(p->code.user, at, (size_t)n, 1);
        else memcpy(p->data, at, (size_t)n);
        at += n;
    }
    *c = cp->ctx;
    fesetround((c->fpscr & KR_FPSCR_RM) == 1 ? FE_TOWARDZERO : FE_TONEAREST);
    cp->undo_count = 0;                     /* what came after it is gone */
    forget_from(target + 1u);
    return 1;
}

/* ---- aside ------------------------------------------------------------------------------------------------
 * Main memory, video memory and sound memory keep each page before they change it (kr_core.c). The other parts are small and
 * are copied, all of them, as a checkpoint has them. */

#ifdef KR_STANDALONE
int kr_aside;
int kr_core_begin_aside(void);
unsigned kr_core_end_aside(void);

/* One with code that is only for rewinding stands for something of the host's, which nothing done aside changes. */
static int comes_back(const part *p) {
    return !p->pages && !(p->flags & (KR_STATE_FILE_ONLY | KR_STATE_NOT_ASIDE)) &&
           !(p->flags & KR_STATE_REWIND_ONLY && p->has_code);
}

/* What each part is now, to compare */
static void look(const kr_ctx *c, uint64_t *prints) {
    prints[0] = mix(0, (const uint8_t *)c, sizeof *c);
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        size_t n = part_size(p);
        prints[i + 1] = 0;
        if (p->flags & KR_STATE_FILE_ONLY || !n) continue;
        if (p->has_code) p->code.save(p->code.user, scratch_of(n));
        prints[i + 1] = mix(0, p->has_code ? scratch : p->data, n);
        if (p->pages) prints[i + 1] = mix(prints[i + 1], p->pages, p->size / KR_STATE_PAGE);
    }
}

int kr_state_aside(kr_ctx *c, void (*fn)(kr_ctx *c, void *user), void *user) {
    static uint8_t *copies;
    static size_t room;
    static uint64_t before[MAX_PARTS + 1], after[MAX_PARTS + 1];
    static int times;
    size_t need = 0;
    if (kr_aside || kr_port_depth >= KR_PORT_DEEPEST) return 0;
    for (unsigned i = 0; i < part_count; i++)
        if (comes_back(&parts[i])) need += 8u + rest_size(&parts[i]);
    if (need > room) {
        uint8_t *grown = realloc(copies, need);
        if (!grown) return 0;
        copies = grown;
        room = need;
    }
    if (!kr_core_begin_aside()) return 0;
    if (verifying) look(c, before);

    uint8_t *to = copies;
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (!comes_back(p)) continue;
        size_t n = rest_size(p);
        put64(to, n);
        to += 8;
        if (p->has_keep) p->keep.keep(p->code.user, to);
        else if (p->has_code) p->code.save(p->code.user, to);
        else memcpy(to, p->data, n);
        to += n;
    }
    kr_ctx context = *c;
    unsigned calls = kr_call_depth, here = kr_call_here, depth = kr_port_depth, shown = kr_port_shown, waits = kr_port_waits;
    uint32_t outermost = kr_port_outermost, stack = kr_port_stack;
    int due = kr_safe_point_due;

    /* What fn gets to write to is its own, as if it were a routine: nobody writes there through a pointer from here later. */
    kr_port_running[kr_port_depth++] = kr_port_next_entry();
    kr_safe_point_due = 0;
    kr_safe_point_held++;
    kr_aside = times = times == 0x7FFFFFFF ? 1 : times + 1;
    fn(c, user);
    kr_aside = 0;
    kr_safe_point_held--;
    kr_safe_point_due = due;
    kr_port_outermost = outermost;
    kr_port_stack = stack;
    kr_port_depth = depth;
    kr_port_shown = shown;
    kr_port_waits = waits;
    kr_call_depth = calls;
    kr_call_here = here;

    kr_core_end_aside();
    const uint8_t *at = copies;
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (!comes_back(p)) continue;
        size_t n = (size_t)get64(at);
        at += 8;
        if (p->has_keep) {
            p->keep.back(p->code.user, at);
            p->keep.drop(p->code.user, at);
        } else if (p->has_code) {
            p->code.load(p->code.user, at, n, 1);
        } else {
            memcpy(p->data, at, n);
        }
        at += n;
    }
    *c = context;
    fesetround((c->fpscr & KR_FPSCR_RM) == 1 ? FE_TOWARDZERO : FE_TONEAREST);

    if (!verifying) return 1;
    look(c, after);
    for (unsigned i = 0; i <= part_count; i++) {
        if (before[i] == after[i]) continue;
        if (unmarked++ < 20u)
            fprintf(stderr, "katana-recomp: state: something done aside has changed %s\n", i ? parts[i - 1].name : "the context");
    }
    return 1;
}
#else
int kr_state_aside(kr_ctx *c, void (*fn)(kr_ctx *c, void *user), void *user) {
    (void)c;
    (void)fn;
    (void)user;
    return 0;
}
#endif
