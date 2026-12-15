/* Save states and safe points (kr_state.h, docs/state.md).
 *
 * A snapshot: "KRSTATE1", the version and the number of parts as two 32-bit words, then
 * each part (the context first, as "cpu"): its name's length (one byte), the name, its
 * flags (one byte), its size (64 bits) and its bytes. Words are little-endian.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PARTS 128u
#define NAME_MAX 31u
#define VERSION 1u

typedef struct {
    char name[NAME_MAX + 1];
    unsigned flags;
    void *data;                 /* a block */
    size_t size;
    kr_state_code code;         /* or a part with code */
    int has_code;
} part;

static part parts[MAX_PARTS];
static unsigned part_count;

int kr_safe_point_due;
static int unwinding;
static kr_safe_point_fn safe_fn;
static void *safe_user;
static int (*resumable)(uint32_t pc);
static const unsigned *open_calls;

static uint8_t *scratch;        /* a code part's bytes, for hashing */
static size_t scratch_size;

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
    p->has_code = 0;
}

void kr_state_part(const char *name, const kr_state_code *code, unsigned flags) {
    part *p = named(name);
    p->flags = flags;
    p->data = NULL;
    p->size = 0;
    p->code = *code;
    p->has_code = 1;
}

/* ---- safe points ------------------------------------------------------------------------------ */

void kr_safe_points(kr_safe_point_fn fn, void *user) {
    safe_fn = fn;
    safe_user = user;
    kr_safe_point_due = 0;                  /* the first is after the next vertical blank */
    if (!fn) unwinding = 0;
}

void kr_safe_point_core(int (*fn)(uint32_t pc), const unsigned *calls) {
    resumable = fn;
    open_calls = calls;
}

void kr_safe_point_offer(kr_ctx *c, uint32_t pc) {
    if (!kr_safe_point_due || !safe_fn || !open_calls || *open_calls != 1u) return;
    /* Already unwinding (an interrupt returned): the outermost call goes on from c->resume,
     * which is a safe point. Otherwise make one where a continuation resumes exactly at
     * this poll. A function's entry has none: resuming there would run its entry again,
     * so wait for the next poll. */
    if (!c->resume) {
        if (!pc || !resumable || !resumable(pc)) return;
        c->resume = pc;
    }
    kr_safe_point_due = 0;
    unwinding = 1;
}

void kr_safe_point_reached(kr_ctx *c) {
    if (!unwinding) return;
    unwinding = 0;
    if (safe_fn) safe_fn(c, safe_user);
}

/* ---- snapshots -------------------------------------------------------------------------------- */

static size_t part_size(const part *p) {
    return p->has_code ? p->code.size(p->code.user) : p->size;
}

static size_t header_size(const char *name) { return 1u + strlen(name) + 1u + 8u; }

size_t kr_state_size(void) {
    size_t n = 8u + 8u + header_size("cpu") + sizeof(kr_ctx);
    for (unsigned i = 0; i < part_count; i++) n += header_size(parts[i].name) + part_size(&parts[i]);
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
    if (size < need) return 0;
    uint8_t *at = out;
    memcpy(at, "KRSTATE1", 8);
    put32(at + 8, VERSION);
    put32(at + 12, part_count + 1u);
    at += 16;
    at = put_header(at, "cpu", KR_STATE_GAME, sizeof *c);
    memcpy(at, c, sizeof *c);
    at += sizeof *c;
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        size_t n = part_size(p);
        at = put_header(at, p->name, p->flags, n);
        if (p->has_code) p->code.save(p->code.user, at);
        else memcpy(at, p->data, n);
        at += n;
    }
    return (size_t)(at - out);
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

int kr_state_load(kr_ctx *c, const uint8_t *in, size_t size) {
    if (size < 16u || memcmp(in, "KRSTATE1", 8) || get32(in + 8) != VERSION || get32(in + 12) != part_count + 1u)
        return 0;
    const uint8_t *end = in + size, *at = in + 16;
    const uint8_t *data[MAX_PARTS + 1];
    uint64_t sizes[MAX_PARTS + 1];
    /* First check every part, so that a snapshot that does not fit changes nothing. */
    if (!(data[0] = take(&at, end, "cpu", &sizes[0])) || sizes[0] != sizeof *c) return 0;
    kr_ctx saved;
    memcpy(&saved, data[0], sizeof saved);
    if (!saved.resume) return 0;                /* generated code goes on from there */
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (!(data[i + 1] = take(&at, end, p->name, &sizes[i + 1]))) return 0;
        if (!p->has_code && sizes[i + 1] != p->size) return 0;
        if (p->has_code && !p->code.load(p->code.user, data[i + 1], (size_t)sizes[i + 1], 0)) return 0;
    }
    if (at != end) return 0;
    *c = saved;
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (p->has_code) p->code.load(p->code.user, data[i + 1], (size_t)sizes[i + 1], 1);
        else memcpy(p->data, data[i + 1], p->size);
    }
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

static uint64_t mix(uint64_t h, const uint8_t *p, size_t n) {
    uint64_t a = h, b = h ^ UINT64_C(0x243F6A8885A308D3), c = h ^ UINT64_C(0x13198A2E03707344),
             d = h ^ UINT64_C(0xA4093822299F31D0);
    while (n >= 32u) {
        uint64_t w[4];
        memcpy(w, p, 32);
        a = lane(a, w[0]);
        b = lane(b, w[1]);
        c = lane(c, w[2]);
        d = lane(d, w[3]);
        p += 32;
        n -= 32;
    }
    h = lane(lane(lane(lane(h, a), b), c), d);
    while (n >= 8u) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = lane(h, w);
        p += 8;
        n -= 8;
    }
    while (n--) h = lane(h, *p++);
    return h;
}

uint64_t kr_state_hash(const kr_ctx *c, unsigned flags) {
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    if (flags & KR_STATE_GAME) h = mix(mix(h, (const uint8_t *)"cpu", 3), (const uint8_t *)c, sizeof *c);
    for (unsigned i = 0; i < part_count; i++) {
        const part *p = &parts[i];
        if (!(p->flags & flags)) continue;
        h = mix(h, (const uint8_t *)p->name, strlen(p->name));
        if (!p->has_code) {
            h = mix(h, p->data, p->size);
            continue;
        }
        size_t n = p->code.size(p->code.user);
        if (n > scratch_size) {
            uint8_t *grown = realloc(scratch, n);
            if (!grown) {
                fprintf(stderr, "katana-recomp: out of memory for a state fingerprint\n");
                abort();
            }
            scratch = grown;
            scratch_size = n;
        }
        p->code.save(p->code.user, scratch);
        h = mix(h, scratch, n);
    }
    return h;
}
