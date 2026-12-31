/* Headless runner: loads a boot executable into RAM and calls its entry point.
 *
 *     kr_headless 1ST_READ.BIN [load-address]
 *
 * Trace builds stop at a device event once the diagnostic timeout has elapsed.
 * The timeout never advances the guest clock or modifies game-visible state.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "kr/kr.h"
#include "kr/kr_files.h"
#include "kr/kr_backup.h"
#include "kr/kr_overlay.h"
#include "kr/kr_state.h"
#include "kr/kr_disc.h"
#ifndef KR_STANDALONE
#include "kr/kr_aica.h"
#endif
#include "kr/kr_mixer.h"
#include "kr_capture.h"
#include "kr_host.h"
#ifdef KR_TRANSLATES
#include "kr_translate.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <signal.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

void kr_runtime_init(void);
#ifndef KR_STANDALONE
void kr_bios_install(kr_ctx *c);
#endif

static kr_ctx ctx;

/* ---- save states (docs/state.md) --------------------------------------------------------------
 * KR_STATE_HASHES=FILE   a line at every safe point: its number, the virtual cycle, and two
 *                        fingerprints: of what the game can observe, and of the host's part
 * KR_STATE_SAVE=N:FILE   write a snapshot at safe point N, or as soon as there can be one (kr_state_save_soon)
 * KR_STATE_LOAD=FILE     load one at the first safe point and go on from there
 * KR_STATE_TEST=N:M      save at N (or as soon as), run to M, load, run to M again, and compare
 *                        every safe point's fingerprints between the two passes; then stop
 * KR_STATE_STOP=M        stop at safe point M
 * KR_STATE_REWIND=E:B    a rewind checkpoint at every safe point, and at every Eth one reached
 *                        for the first time, back B safe points and on again: each safe
 *                        point gone through again must give the fingerprints it gave the
 *                        first time (docs/state.md#rewinding)
 * KR_STATE_VERIFY_PAGES=1  with KR_STATE_REWIND, check at every checkpoint that every page
 *                        written was marked as written (slow); the run fails if one was not.
 *                        With KR_PICTURE_BESIDE, check that nothing is left of what is done aside
 * KR_PICTURE_BESIDE=N    let native code draw its pictures once more with N pixels at each side,
 *                        as for a window that is wider than they are (kr/kr_picture.h). 0 is for code
 *                        that has something else to show there than the game's own picture.
 * The number of a safe point is restored with a snapshot, so the lines of a run that loaded
 * one carry on from the run that saved it. */
static struct {
    uint64_t at;                     /* safe points reached: part of the state, as the host's */
    FILE *hashes;
    uint64_t save_at, stop_at, test_from, test_to;
    const char *save_file, *load_file;
    uint8_t *snapshot;               /* KR_STATE_TEST's */
    size_t snapshot_size;
    uint64_t snapshot_at, snapshot_is[2];   /* the last safe point before it, and its own fingerprints */
    uint64_t (*first)[2];            /* the first pass's fingerprints, from test_from to test_to */
    int pass;                        /* 0 before test_from, then 1, then 2 */
    uint64_t rewind_every, rewind_back;
    uint64_t (*seen)[2];             /* KR_STATE_REWIND: each safe point's fingerprints, the first time */
    uint64_t seen_count, seen_cap;   /* not part of the state: they outlast a rewind */
    uint64_t rewinds, again, in_c;   /* rewinds made, safe points gone through again, and those where C waited */
} state;

static int state_count(const char *p, uint64_t *value) {
    char *end;
    if (!p || *p < '0' || *p > '9') return 0;
    unsigned long long v = strtoull(p, &end, 10);
    if (*end && *end != ':') return 0;
    *value = v;
    return 1;
}

static void state_stop(const char *why, int status) {
    if (state.hashes) fclose(state.hashes);
    fprintf(stderr, "katana-recomp: state: %s\n", why);
    fflush(stderr);
    exit(status);
}

static int state_write(kr_ctx *c, const char *path) {
    size_t size = kr_state_size();
    uint8_t *buffer = malloc(size);
    int ok = buffer && kr_state_save(c, buffer, size) == size;
    FILE *f = ok ? fopen(path, "wb") : NULL;
    ok = f && fwrite(buffer, 1, size, f) == size;
    if (f && fclose(f)) ok = 0;
    free(buffer);
    return ok;
}

static void state_save(kr_ctx *c) {
    if (!state_write(c, state.save_file)) {
        fprintf(stderr, "katana-recomp: state: could not write %s\n", state.save_file);
        exit(1);
    }
    fprintf(stderr, "katana-recomp: state: saved %s at safe point %llu, cycle %llu (%llu bytes)\n",
            state.save_file, (unsigned long long)state.at, (unsigned long long)kr_cycles, (unsigned long long)kr_state_size());
    state.save_file = NULL;
}

static void state_keep(kr_ctx *c) {
    state.snapshot_size = kr_state_size();
    state.snapshot = malloc(state.snapshot_size);
    if (!state.snapshot || kr_state_save(c, state.snapshot, state.snapshot_size) != state.snapshot_size)
        state_stop("test: could not make a snapshot", 1);
    state.snapshot_at = state.at;
    state.snapshot_is[0] = kr_state_hash(c, KR_STATE_GAME);
    state.snapshot_is[1] = kr_state_hash(c, KR_STATE_HOST);
    state.pass = 1;
}

static int state_read(kr_ctx *c, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t *buffer = NULL;
    size_t size = 0, cap = 0, n;
    do {
        if (size == cap) {
            uint8_t *grown = realloc(buffer, cap = cap ? 2 * cap : 64u << 20);
            if (!grown) { free(buffer); fclose(f); return 0; }
            buffer = grown;
        }
        n = fread(buffer + size, 1, cap - size, f);
        size += n;
    } while (n);
    int ok = !ferror(f) && kr_state_load(c, buffer, size);
    fclose(f);
    free(buffer);
    return ok;
}

static void state_safe_point(kr_ctx *c, void *user) {
    (void)user;
    state.at++;
    if (state.load_file) {
        if (!state_read(c, state.load_file)) {
            fprintf(stderr, "katana-recomp: state: %s is not a snapshot this build can load\n", state.load_file);
            exit(1);
        }
        fprintf(stderr, "katana-recomp: state: loaded %s at safe point %llu, cycle %llu\n", state.load_file,
                (unsigned long long)state.at, (unsigned long long)kr_cycles);
        state.load_file = NULL;
    }
    uint64_t game = kr_state_hash(c, KR_STATE_GAME), host = kr_state_hash(c, KR_STATE_HOST);
    if (state.rewind_every) {
        if (state.at <= state.seen_count) {
            const uint64_t *was = state.seen[state.at - 1u];
            if (was[0] != game || was[1] != host) {
                char why[160];
                snprintf(why, sizeof why, "rewind: safe point %llu differs when gone through again (%s)",
                         (unsigned long long)state.at, was[0] != game ? "what the game observes" : "the host's part only");
                state_stop(why, 1);
            }
            state.again++;
            state.in_c += kr_port_depth != 0;
            if (!kr_state_checkpoint(c, state.at)) state_stop("rewind: could not take a checkpoint", 1);
            return;                         /* its line, its save and its test were done the first time */
        }
        if (state.at > state.seen_cap) {
            uint64_t cap = state.seen_cap ? 2u * state.seen_cap : 4096u;
            uint64_t (*grown)[2] = realloc(state.seen, cap * sizeof *grown);
            if (!grown) state_stop("rewind: out of memory", 1);
            state.seen = grown;
            state.seen_cap = cap;
        }
        state.seen[state.at - 1u][0] = game;
        state.seen[state.at - 1u][1] = host;
        state.seen_count = state.at;
    }
    if (state.hashes) {                     /* whole lines, even if a trace stop ends the run with _Exit */
        fprintf(state.hashes, "%llu %llu %016llx %016llx\n", (unsigned long long)state.at,
                (unsigned long long)kr_cycles, (unsigned long long)game, (unsigned long long)host);
        fflush(state.hashes);
    }
    if (state.save_file && state.at >= state.save_at) kr_state_save_soon(c, state_save);
    if (state.test_to) {
        if (state.pass == 0 && state.at >= state.test_from) kr_state_save_soon(c, state_keep);
        if (state.at >= state.test_from && state.at <= state.test_to) {
            uint64_t *slot = state.first[state.at - state.test_from];
            if (state.pass <= 1) {
                slot[0] = game;
                slot[1] = host;
            } else if (slot[0] != game || slot[1] != host) {
                char why[160];
                snprintf(why, sizeof why, "test: safe point %llu differs after loading the snapshot of %llu (%s)",
                         (unsigned long long)state.at, (unsigned long long)state.snapshot_at,
                         slot[0] != game ? "what the game observes" : "the host's part only");
                state_stop(why, 1);
            }
        }
        if (state.at == state.test_to) {
            if (state.pass == 2) {
                char why[160];
                snprintf(why, sizeof why, "test: safe points %llu to %llu the same after loading the snapshot of %llu",
                         (unsigned long long)state.snapshot_at, (unsigned long long)state.test_to,
                         (unsigned long long)state.snapshot_at);
                state_stop(why, 0);
            }
            if (!state.pass) state_stop("test: there could not be a snapshot all the while: a routine of the port's waited", 1);
            if (!kr_state_load(c, state.snapshot, state.snapshot_size))
                state_stop("test: could not load the snapshot", 1);
            if (state.at != state.snapshot_at || kr_state_hash(c, KR_STATE_GAME) != state.snapshot_is[0] ||
                    kr_state_hash(c, KR_STATE_HOST) != state.snapshot_is[1])
                state_stop("test: the loaded state is not the one saved", 1);
            state.pass = 2;
        }
    }
    if (state.stop_at && state.at >= state.stop_at) {
        char why[64];
        snprintf(why, sizeof why, "stopped at safe point %llu", (unsigned long long)state.at);
        state_stop(why, 0);
    }
    if (state.rewind_every) {
        if (!kr_state_checkpoint(c, state.at)) state_stop("rewind: could not take a checkpoint", 1);
        if (state.at % state.rewind_every == 0 && state.at > state.rewind_back) {
            if (!kr_state_rewind(c, state.at - state.rewind_back)) state_stop("rewind: the checkpoint is gone", 1);
            state.rewinds++;
        }
    }
}

/* KR_PICTURE_BESIDE: nobody looks at these pictures, but the game goes on as if there were none, and that can be seen. */
static unsigned beside;
static unsigned long long asides;
static unsigned beside_all(unsigned width, unsigned height) { (void)width; (void)height; return beside; }
static int want_aside(int begins) { asides += begins != 0; return 1; }
static int one_is_kept;
static void keep_one(uint32_t to) { (void)to; one_is_kept = 1; }
static int is_one_kept(void) { return one_is_kept; }
static int beside_configure(void) {
    static const kr_host wide = {.beside = beside_all, .picture_aside = want_aside, .picture_keep = keep_one, .picture_is_kept = is_one_kept};
    const char *e = getenv("KR_PICTURE_BESIDE");
    char *end;
    if (!e) return 1;
    unsigned long n = strtoul(e, &end, 10);
    if (*e < '0' || *e > '9' || *end || n > 1024) return 0;
    beside = (unsigned)n;
    kr_host_attach(&wide);
    return 1;
}

/* At the end of a run: what KR_STATE_REWIND and KR_PICTURE_BESIDE did; 0 if a page was written and not marked, or something was
 * left of what was done aside. */
static int state_report(void) {
    if (getenv("KR_PICTURE_BESIDE"))
        fprintf(stderr, "katana-recomp: %llu times drawn aside, with %u pixels at each side%s\n", asides, beside,
                !getenv("KR_STATE_VERIFY_PAGES") ? "" : kr_state_unmarked() ? "; not all is as it was before" : "; all was as before each time");
    if (!state.rewind_every) return kr_state_unmarked() == 0;
    fprintf(stderr, "katana-recomp: state: %llu rewinds of %llu safe points; %llu safe points gone through again, "
            "each the same", (unsigned long long)state.rewinds, (unsigned long long)state.rewind_back,
            (unsigned long long)state.again);
    if (state.in_c) fprintf(stderr, "; a routine in C waited at %llu", (unsigned long long)state.in_c);
    if (getenv("KR_STATE_VERIFY_PAGES"))
        fprintf(stderr, "; %lu pages written and not marked", kr_state_unmarked());
    fprintf(stderr, "\n");
    return kr_state_unmarked() == 0;
}

/* Read the KR_STATE_* variables; 0 if one is malformed. */
static int state_configure(void) {
    const char *hashes = getenv("KR_STATE_HASHES"), *save = getenv("KR_STATE_SAVE");
    const char *load = getenv("KR_STATE_LOAD"), *test = getenv("KR_STATE_TEST"), *stop = getenv("KR_STATE_STOP");
    if (save) {
        const char *colon = strchr(save, ':');
        if (!state_count(save, &state.save_at) || !state.save_at || !colon || !colon[1]) return 0;
        state.save_file = colon + 1;
    }
    if (load) {
        if (!*load) return 0;
        state.load_file = load;
    }
    if (test) {
        const char *colon = strchr(test, ':');
        if (!state_count(test, &state.test_from) || !colon || !state_count(colon + 1, &state.test_to) ||
                !state.test_from || state.test_to <= state.test_from || state.test_to - state.test_from > 100000u)
            return 0;
        state.first = calloc(state.test_to - state.test_from + 1u, sizeof *state.first);
        if (!state.first) return 0;
    }
    if (stop && (!state_count(stop, &state.stop_at) || !state.stop_at || strchr(stop, ':'))) return 0;
    const char *rewind = getenv("KR_STATE_REWIND");
    if (rewind) {
        const char *colon = strchr(rewind, ':');
        if (!state_count(rewind, &state.rewind_every) || !colon || !state_count(colon + 1, &state.rewind_back) ||
                !state.rewind_back || state.rewind_every <= state.rewind_back || state.rewind_back > 1000u)
            return 0;
    }
    if (hashes && !(state.hashes = fopen(hashes, "w"))) return 0;
    kr_state_block("headless-safe-points", &state.at, sizeof state.at, KR_STATE_HOST);
    if (rewind) {                           /* after every part is registered: registering drops the ring */
        if (!kr_state_ring((unsigned)state.rewind_back + 2u)) return 0;
    }
    kr_state_verify_pages(getenv("KR_STATE_VERIFY_PAGES") != NULL);
    if (hashes || save || load || test || stop || rewind) kr_safe_points(state_safe_point, NULL);
    return 1;
}

#ifdef KR_TRACE
uint32_t kr_trace_ring[KR_TRACE_SIZE], kr_trace_stack[KR_TRACE_SIZE];
uint64_t kr_trace_clock[KR_TRACE_SIZE];
uint32_t kr_trace_pos;

static uint64_t deadline_ms;

static uint64_t cycle_target;

#define MAX_WATCHES 32
uint8_t kr_watch_heads[8192];
static struct {
    uint32_t address, first_pr, last_pr;
    uint64_t first, last, count;
    uint8_t next;
} watches[MAX_WATCHES + 1];   /* index 0 terminates each bucket */
static unsigned watch_count;
static uint64_t watch_args;

static int parse_word(const char **cursor, uint32_t *out) {
    const char *p = *cursor;
    uint32_t word = 0;
    for (int i = 0; i < 8; i++) {
        char c = *p++;
        word <<= 4;
        if (c >= '0' && c <= '9') word |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') word |= (unsigned)(c - 'a') + 10u;
        else if (c >= 'A' && c <= 'F') word |= (unsigned)(c - 'A') + 10u;
        else return 0;
    }
    *cursor = p;
    *out = word;
    return 1;
}

static int parse_watches(const char *p) {
    if (!p) return 1;
    for (;;) {
        if (watch_count == MAX_WATCHES) return 0;
        uint32_t address;
        if (!parse_word(&p, &address)) return 0;
        if (address & 1u) return 0;
        unsigned bucket = KR_WATCH_BUCKET(address);
        for (unsigned i = kr_watch_heads[bucket]; i; i = watches[i].next)
            if (watches[i].address == address) return 0;
        unsigned index = ++watch_count;
        watches[index].address = address;
        watches[index].next = kr_watch_heads[bucket];
        kr_watch_heads[bucket] = (uint8_t)index;
        if (!*p) return 1;
        if (*p++ != ',') return 0;
    }
}

/* Sample three adjacent aligned words directly from main RAM. A watch is
 * explicit, bounded and never routed through a device read or guest code. */
#define MAX_VECTORS 4
#define VECTOR_HITS 1024u
static struct vector_watch {
    uint32_t pc, source;
    int relative;
} vectors[MAX_VECTORS];
static unsigned n_vectors;

static int valid_vector(uint32_t address) {
    return kr_is_ram(address) && !(address & 3u) && (address & 0xFFFFFFu) <= 0x1000000u - 12u;
}

/* KR_WATCH_HASH=ADDRESS:FILE: at every entry of this watched function a line with its number, the
 * virtual cycle and a fingerprint of what the game may still read (kr_state_hash_live).
 * Where a port's routine waits in C, the recompiled game has what that routine and those it has
 * called work with in registers and on the stack, and the C has it elsewhere. So this is left out
 * there. Behind the fingerprint is then the routine, and the stack pointer it was entered with.
 * KR_WATCH_HASH_LIKE=FILE: leaving out the same where the run did that wrote this file. It is the
 * recompiled game's, with the same entries.
 * KR_WATCH_HASH_WITHOUT=FROM-TO,...: leaving these parts of main memory out (WORD?FROM-TO: only while
 * the word at that address is not 0), with "matrix" as one
 * of them the second bank of floats too, with "mac" MACH and MACL, and with "devices" all that is not main memory or the
 * operand cache's.
 * KR_WATCH_HASH_SAVE=NUMBER:FILE: a save state at this one of the entries, where the run ends. */
static uint32_t hash_at;
static int hash_no_matrix, hash_no_mac;
static unsigned hash_flags;
static FILE *hash_file, *hash_like;
static uint64_t hash_save_at;
static const char *hash_save_file;
static struct { kr_state_range range; uint32_t word; } hash_without[KR_STATE_RANGES];    /* word 0: always */
static unsigned hash_ranges;

static int parse_hash(const char *p, const char *without, const char *save, const char *like) {
    if (without) {
        for (;;) {
            kr_state_range r;
            uint32_t word = 0;
            const char *question = strpbrk(without, "?,");
            if (!strncmp(without, "matrix", 6)) {
                without += 6;
                hash_no_matrix = 1;
            } else if (!strncmp(without, "mac", 3)) {
                without += 3;
                hash_no_mac = 1;
            } else if (!strncmp(without, "devices", 7)) {
                without += 7;
                hash_flags = KR_STATE_MEMORY;
            } else {
                if (question && *question == '?' && (!parse_word(&without, &word) || *without++ != '?' || !kr_is_ram(word) || word & 3u))
                    return 0;
                if (hash_ranges == KR_STATE_RANGES || !parse_word(&without, &r.from) || *without++ != '-' ||
                        !parse_word(&without, &r.to) || !kr_is_ram(r.from) || !kr_is_ram(r.to - 1u)) return 0;
                r.from &= 0x00FFFFFFu;
                r.to = ((r.to - 1u) & 0x00FFFFFFu) + 1u;
                if (r.from >= r.to) return 0;
                hash_without[hash_ranges].word = word;
                hash_without[hash_ranges++].range = r;
            }
            if (!*without) break;
            if (*without++ != ',') return 0;
        }
    }
    if (save) {
        const char *colon = strchr(save, ':');
        if (!state_count(save, &hash_save_at) || !hash_save_at || !colon || !colon[1]) return 0;
        hash_save_file = colon + 1;
    }
    if (!p) return !without && !save && !like;
    if (like && !(hash_like = fopen(like, "r"))) return 0;
    if (!parse_word(&p, &hash_at) || *p++ != ':' || !*p) return 0;
    unsigned i = kr_watch_heads[KR_WATCH_BUCKET(hash_at)];
    while (i && watches[i].address != hash_at) i = watches[i].next;
    return i && (hash_file = fopen(p, "w"));
}

static void write_hash(const kr_ctx *c, uint64_t number) {
    kr_ctx seen = *c;
    kr_state_range without[KR_STATE_RANGES];
    unsigned ranges = 0;
    for (unsigned i = 0; i < hash_ranges; i++) {
        uint32_t word = hash_without[i].word, value = 1;
        if (word) memcpy(&value, kr_ram + (word & 0x00FFFFFFu), sizeof value);
        if (value) without[ranges++] = hash_without[i].range;
    }
    uint32_t routine = kr_port_depth ? kr_port_outermost : 0u, stack = kr_port_depth ? kr_port_stack : 0u, their_stack;
    if (hash_like) {
        char line[128];
        if (!fgets(line, sizeof line, hash_like)) fclose(hash_like), hash_like = NULL;
        else if (sscanf(line, "%*u %*u %*x %*x %x", &their_stack) == 1 && their_stack) stack = their_stack;
    }
    if (stack) {
        memset(seen.r, 0, sizeof seen.r);
        seen.r[15] = stack;
        memset(seen.fr, 0, sizeof seen.fr);
        seen.pr = seen.q = seen.m = 0;
    }
    if (hash_no_matrix) memset(seen.xf, 0, sizeof seen.xf);
    if (hash_no_mac) seen.mach = seen.macl = 0;
    fprintf(hash_file, "%llu %llu %016llx %08x %08x\n", (unsigned long long)number, (unsigned long long)kr_cycles,
            (unsigned long long)kr_state_hash_live(&seen, without, ranges, hash_flags), routine, routine ? stack : 0u);
    fflush(hash_file);
}

static int parse_vectors(const char *p) {
    if (!p) return 1;
    for (;;) {
        if (n_vectors == MAX_VECTORS) return 0;
        struct vector_watch *v = &vectors[n_vectors];
        if (!parse_word(&p, &v->pc) || *p++ != ':') return 0;
        unsigned i = kr_watch_heads[KR_WATCH_BUCKET(v->pc)];
        while (i && watches[i].address != v->pc) i = watches[i].next;
        if (!i) return 0;
        v->relative = strncmp(p, "r4+", 3) == 0;
        if (v->relative) p += 3;
        if (!parse_word(&p, &v->source) || (v->source & 3u)) return 0;
        if (v->relative ? v->source > 0x1000000u - 12u : !valid_vector(v->source)) return 0;
        for (unsigned j = 0; j < n_vectors; ++j)
            if (vectors[j].pc == v->pc && vectors[j].relative == v->relative &&
                vectors[j].source == v->source) return 0;
        n_vectors++;
        if (!*p) return 1;
        if (*p++ != ',') return 0;
    }
}

static void sample_vectors(uint32_t pc, const kr_ctx *c, uint64_t hit) {
    for (unsigned j = 0; j < n_vectors; ++j) {
        const struct vector_watch *v = &vectors[j];
        if (v->pc != pc) continue;
        uint32_t base = v->relative ? c->r[4] : 0;
        uint32_t address = base + v->source;
        fprintf(stderr, "katana-recomp: vec %u pc=%08x hit=%llu cycle=%llu pr=%08x address=%08x",
                j, pc, (unsigned long long)hit, (unsigned long long)kr_cycles, c->pr, address);
        if (!valid_vector(address) || (v->relative && (!kr_is_ram(base) ||
                (base & 0xFFFFFFu) + v->source >= 0x1000000u))) {
            fprintf(stderr, " unavailable\n");
            continue;
        }
        uint32_t w[3];
        memcpy(w, kr_ram + (address & 0xFFFFFFu), sizeof w);
        fprintf(stderr, " words=%08x,%08x,%08x\n", w[0], w[1], w[2]);
    }
}

void kr_trace_hit(uint32_t address, const kr_ctx *c) {
    for (unsigned i = kr_watch_heads[KR_WATCH_BUCKET(address)]; i; i = watches[i].next) {
        if (watches[i].address != address) continue;
        if (watches[i].count++ == 0) {
            watches[i].first = kr_cycles;
            watches[i].first_pr = c->pr;
        }
        watches[i].last = kr_cycles;
        watches[i].last_pr = c->pr;
        if (n_vectors && watches[i].count <= VECTOR_HITS)
            sample_vectors(address, c, watches[i].count);
        if (hash_file && address == hash_at) {
            write_hash(c, watches[i].count);
            if (hash_save_file && watches[i].count == hash_save_at) {
                kr_ctx seen = *c;
                kr_port_depth = kr_port_shown = 0;      /* to look at, not to go on from: the run ends here */
                if (!state_write(&seen, hash_save_file)) state_stop("could not write the watched function's state", 1);
                state_stop("saved at the watched function", 0);
            }
        }
        if (watches[i].count <= watch_args) {
            fprintf(stderr, "katana-recomp: args %08x hit=%llu cycle=%llu pr=%08x "
                    "r4=%08x r5=%08x r6=%08x r7=%08x\n", address,
                    (unsigned long long)watches[i].count, (unsigned long long)kr_cycles,
                    c->pr, c->r[4], c->r[5], c->r[6], c->r[7]);
        }
        return;
    }
}

static int parse_limit(const char *p, uint64_t max, uint64_t *value) {
    if (!p) return 1;
    if (!*p) return 0;
    uint64_t n = 0;
    while (*p) {
        unsigned digit = (unsigned)(*p++ - '0');
        if (digit > 9 || digit > max || n > (max - digit) / 10u) return 0;
        n = n * 10u + digit;
    }
    *value = n;
    return 1;
}

/* A missing list disables capture. An empty element is always an error. */
static int parse_requests(const char *p, uint32_t *requests, unsigned *count) {
    *count = 0;
    if (!p) return 1;
    for (;;) {
        if (*count == KR_MAX_PREVIEWS) return 0;
        uint32_t n = 0;
        while (*p && *p != ',') {
            unsigned digit = (unsigned)(*p++ - '0');
            if (digit > 9 || n > (UINT32_MAX - digit) / 10u) return 0;
            n = 10u * n + digit;
        }
        if (!n || (*count && n <= requests[*count - 1])) return 0;
        requests[(*count)++] = n;
        if (!*p) return 1;
        ++p;
    }
}

static uint64_t monotonic_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        perror("clock_gettime");
        exit(1);
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

/* ---- KR_AUDIO: the mixed sound as a WAV file, with a digest of its samples ------------------ */

static FILE *audio_file;
static uint64_t audio_frames, audio_hash = 14695981039346656037ull;
static int audio_peak, audio_failed;
static unsigned audio_ramp;

static void audio_sink(const int16_t *frames, unsigned count, void *user) {
    uint8_t bytes[4u * 512u];
    (void)user;
    while (count) {
        unsigned n = count > 512u ? 512u : count;
        for (unsigned i = 0; i < 2u * n; i++) {
            int v = frames[i];
            if (v > audio_peak) audio_peak = v;
            if (-v > audio_peak) audio_peak = -v;
            bytes[2u * i] = (uint8_t)(v & 0xFF);
            bytes[2u * i + 1u] = (uint8_t)((v >> 8) & 0xFF);
        }
        for (unsigned i = 0; i < 4u * n; i++) audio_hash = (audio_hash ^ bytes[i]) * 1099511628211ull;
        if (fwrite(bytes, 4, n, audio_file) != n) audio_failed = 1;
        audio_frames += n;
        frames += 2u * n;
        count -= n;
    }
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static int audio_header(void) {
    uint8_t h[44] = "RIFF\0\0\0\0WAVEfmt ";
    uint64_t bytes = audio_frames * 4u;
    if (bytes > 0xFFFFFFFFu - 36u) return 0;            /* more than a WAV file can describe */
    put32(h + 4, (uint32_t)bytes + 36u);
    put32(h + 16, 16);                                  /* PCM format chunk */
    h[20] = 1; h[22] = 2;                               /* integer samples, two channels */
    put32(h + 24, kr_mixer_output_rate());
    put32(h + 28, kr_mixer_output_rate() * 4u);
    h[32] = 4; h[34] = 16;
    memcpy(h + 36, "data", 4);
    put32(h + 40, (uint32_t)bytes);
    return fseek(audio_file, 0, SEEK_SET) == 0 && fwrite(h, 1, sizeof h, audio_file) == sizeof h;
}

static int audio_open(const char *path) {
    if (!path) return 1;
    const char *text = getenv("KR_AUDIO_RAMP");         /* samples; not for reference digests */
    if (text) {                                         /* checked before any file is made */
        char *end;
        unsigned long frames = strtoul(text, &end, 10);
        if (*text < '0' || *text > '9' || *end || frames > KR_MIXER_RATE / 10u) return 0;
        audio_ramp = (unsigned)frames;
    }
    audio_file = *path ? fopen(path, "wbx") : NULL;     /* a new file: never overwrite */
    if (!audio_file || !audio_header()) return 0;
    kr_mixer_set_ramp(audio_ramp);
    kr_mixer_set_sink(audio_sink, NULL);
    return 1;
}

static int audio_close(void) {
    if (!audio_file) return 1;
#ifdef KR_STANDALONE
    kr_mixer_render(kr_audio_tick());
#else
    kr_aica_finish_audio();
#endif
    kr_mixer_finish();
    int ok = !audio_failed && audio_header();
    if (fclose(audio_file) != 0) ok = 0;
    audio_file = NULL;
    kr_mixer_set_sink(NULL, NULL);
    if (kr_mixer_output_rate() == KR_MIXER_HD_RATE)
        fprintf(stderr, "katana-recomp: HD audio at %u Hz\n", kr_mixer_output_rate());
    char ramped[32] = "";
    if (audio_ramp) snprintf(ramped, sizeof ramped, " ramp=%u", audio_ramp);
    fprintf(stderr, "katana-recomp: audio frames=%llu peak=%d fnv64=%016llx%s%s\n", (unsigned long long)audio_frames,
            audio_peak, (unsigned long long)audio_hash, ramped, ok ? "" : " error=write");
    return ok;
}

static void snapshot(const char *reason, int status) {
    fprintf(stderr, "katana-recomp: %s at virtual cycle %llu (frame %llu), pr %08x sr %08x\n",
            reason, (unsigned long long)kr_cycles,
            (unsigned long long)(kr_cycles / KR_FRAME_CYCLES), ctx.pr, kr_get_sr(&ctx));
    kr_trace_devices();
    kr_trace_sq_summary();
    kr_boundary_report();
    kr_calls_report();
    kr_files_check_report();
    if (!state_report() && !status) status = 1;
    if (!audio_close() && !status) status = 4;
    if (!status && !kr_capture_report()) status = 4;
    for (unsigned i = 1; i <= watch_count; i++) {
        fprintf(stderr, "katana-recomp: watch %08x hits=%llu first=%llu last=%llu first_pr=%08x last_pr=%08x\n",
                watches[i].address, (unsigned long long)watches[i].count,
                (unsigned long long)watches[i].first, (unsigned long long)watches[i].last,
                watches[i].first_pr, watches[i].last_pr);
    }
    fprintf(stderr, "katana-recomp: last function entries, oldest first:\n");
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t a = kr_trace_ring[(kr_trace_pos - 256u + i) % KR_TRACE_SIZE];
        if (a) fprintf(stderr, " %08x", a);
    }
    fprintf(stderr, "\n");
    fflush(stderr);
    _Exit(status);
}

static void dump_trace(int sig) {
    (void)sig;
    snapshot("stopped", 3);
}

/* Take the snapshot on the guest thread. A watchdog reading ctx or the trace
 * ring concurrently would race with the generated code that writes them. */
void kr_trace_check_timeout(void) {
    if (cycle_target && !kr_aside && kr_cycles >= cycle_target) snapshot("cycle target", 0);
    if (deadline_ms && monotonic_ms() >= deadline_ms) snapshot("timeout", 3);
}
#endif

#ifdef KR_STANDALONE
/* For a native run KR_DISC alone suffices. Existing comparison tools can
 * also supply their already extracted data file. Neither path executes it. */
static int game_data(const char *path, uint32_t base) {
    uint32_t offset = base & 0x00FFFFFFu;
    if (kr_boot_bytes > (16u << 20) - offset) return 0;
    uint8_t *dst = kr_ram + offset;
    if (path) {
        FILE *f = fopen(path, "rb");
        if (!f) return 0;
        int ok = fread(dst, 1, kr_boot_bytes, f) == kr_boot_bytes && fgetc(f) == EOF && !ferror(f);
        fclose(f);
        if (!ok) return 0;
    } else {
        char name[17];
        memcpy(name, kr_ram + 0x8060u, 16);
        name[16] = 0;
        for (int i = 15; i >= 0 && name[i] == ' '; i--) name[i] = 0;
        struct kr_disc_file file;
        if (!*name || !kr_disc_find(name, &file.lba, &file.bytes) || file.bytes != kr_boot_bytes ||
            kr_disc_read_file(&file, 0, dst, file.bytes) != file.bytes) return 0;
    }
    uint8_t digest[32];
    kr_sha256(dst, kr_boot_bytes, digest);
    return !memcmp(digest, kr_boot_sha256, sizeof digest);
}
#endif

int main(int argc, char **argv) {
#ifdef KR_STANDALONE
    uint32_t base = kr_boot_base;
    if (argc > 3 || (argc == 3 && strtoul(argv[2], NULL, 0) != base)) return 2;
#else
    if (argc < 2) {
        fprintf(stderr, "usage: %s 1ST_READ.BIN [load-address]\n", argv[0]);
        return 2;
    }
    uint32_t base = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 0x8C010000u;
#endif
    const char *hd = getenv("KR_AUDIO_HD");
    if (hd && strcmp(hd, "0") && strcmp(hd, "1")) {
        fprintf(stderr, "katana-recomp: KR_AUDIO_HD must be 0 or 1\n");
        return 2;
    }
    kr_mixer_set_hd(hd && *hd == '1' && getenv("KR_AUDIO"));
    kr_runtime_init();
    kr_files_register_state();
    kr_backup_register_state();
    kr_stack_register_state();
    if (!state_configure()) {
        fprintf(stderr, "katana-recomp: invalid KR_STATE_HASHES (a file to write), KR_STATE_SAVE (N:FILE), "
                        "KR_STATE_LOAD (FILE), KR_STATE_TEST (N:M, M after N), KR_STATE_STOP (N) or "
                        "KR_STATE_REWIND (E:B, B from 1 to 1000 and E above it)\n");
        return 2;
    }
    if (!beside_configure()) {
        fprintf(stderr, "katana-recomp: invalid KR_PICTURE_BESIDE (a number of pixels, up to 1024)\n");
        return 2;
    }
    const char *no_port = getenv("KR_NO_PORT");         /* the recompiled routines instead of a port's C */
#ifdef KR_STANDALONE
    if (no_port && strcmp(no_port, "0")) {
        fprintf(stderr, "native: KR_NO_PORT needs the separate recompiled runner\n");
        return 2;
    }
#else
    kr_port_off = no_port && strcmp(no_port, "0");
#endif
#ifdef KR_TRACE
    signal(SIGABRT, dump_trace);
    uint64_t seconds = 20;
    if (!parse_limit(getenv("KR_TIMEOUT"), UINT32_MAX, &seconds) ||
        !parse_limit(getenv("KR_CYCLES"), UINT64_MAX, &cycle_target)) {
        fprintf(stderr, "katana-recomp: invalid KR_TIMEOUT or KR_CYCLES (unsigned decimal expected)\n");
        return 2;
    }
    uint64_t probes = 0;
    if (!parse_limit(getenv("KR_TEX_PROBE"), 1, &probes)) {
        fprintf(stderr, "katana-recomp: invalid KR_TEX_PROBE (expected 0 or 1)\n");
        return 2;
    }
    kr_trace_probe_textures((int)probes);
    if (!parse_limit(getenv("KR_WATCH_ARGS"), 64, &watch_args)) {
        fprintf(stderr, "katana-recomp: invalid KR_WATCH_ARGS (expected 0 through 64)\n");
        return 2;
    }
    if (!parse_watches(getenv("KR_WATCH"))) {
        fprintf(stderr, "katana-recomp: invalid KR_WATCH (up to 32 unique even addresses, 8 hex digits each)\n");
        return 2;
    }
    if (!audio_open(getenv("KR_AUDIO"))) {
        fprintf(stderr, "katana-recomp: invalid KR_AUDIO (a new WAV file to write) or KR_AUDIO_RAMP "
                "(0 to 4410 samples)\n");
        return 2;
    }
    if (!kr_calls_configure(getenv("KR_CALLS"), getenv("KR_CALLS_LIMIT"))) {
        fprintf(stderr, "katana-recomp: invalid KR_CALLS (up to 32 unique even addresses, 8 hex digits each) "
                "or KR_CALLS_LIMIT\n");
        return 2;
    }
    if (!kr_boundary_configure(getenv("KR_BOUNDARY"))) {
        fprintf(stderr, "katana-recomp: invalid KR_BOUNDARY (expected LOW:HIGH, even hexadecimal addresses)\n");
        return 2;
    }
    if (!parse_hash(getenv("KR_WATCH_HASH"), getenv("KR_WATCH_HASH_WITHOUT"), getenv("KR_WATCH_HASH_SAVE"), getenv("KR_WATCH_HASH_LIKE"))) {
        fprintf(stderr, "katana-recomp: invalid KR_WATCH_HASH (expected ADDRESS:FILE, with the address in KR_WATCH) or "
                        "KR_WATCH_HASH_WITHOUT (up to %u of FROM-TO or WORD?FROM-TO in main RAM, \"matrix\", \"mac\" and \"devices\", with commas) or "
                        "KR_WATCH_HASH_SAVE (NUMBER:FILE) or KR_WATCH_HASH_LIKE (a FILE that KR_WATCH_HASH wrote)\n",
                KR_STATE_RANGES);
        return 2;
    }
    if (!parse_vectors(getenv("KR_WATCH_VEC"))) {
        fprintf(stderr, "katana-recomp: invalid KR_WATCH_VEC (expected watched PC and RAM address or r4+offset)\n");
        return 2;
    }
    uint64_t rgb = 0;
    uint32_t requests[KR_MAX_PREVIEWS];
    unsigned count;
    if (!parse_requests(getenv("KR_PREVIEW_REQUEST"), requests, &count) ||
        !parse_limit(getenv("KR_PREVIEW_RGB"), 1, &rgb) || (rgb && !count)) {
        fprintf(stderr, "katana-recomp: invalid KR_PREVIEW_REQUEST (increasing positive decimals) "
                        "or KR_PREVIEW_RGB (0 or 1, needs a request)\n");
        return 2;
    }
    const char *shown = getenv("KR_PICTURES_SHOW");
    if (!kr_capture_pictures(getenv("KR_PICTURES"), getenv("KR_PICTURES_TEXTURES"), shown ? (uint32_t)strtoul(shown, NULL, 10) : 0)) {
        fprintf(stderr, "katana-recomp: invalid KR_PICTURES (a file that can be written) or KR_PICTURES_TEXTURES (FROM-TO in video memory)\n");
        return 2;
    }
    if (!kr_capture_configure(requests, count, (int)rgb)) {
        fprintf(stderr, "katana-recomp: cannot allocate preview recorder\n");
        return 1;
    }
    if (seconds) deadline_ms = monotonic_ms() + seconds * 1000u;
#endif
#ifndef KR_STANDALONE
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    size_t n = fread(kr_ram + (base & 0x00FFFFFFu), 1, (16u << 20) - (base & 0x00FFFFFFu), f);
    int bad_image = !n || fgetc(f) != EOF || ferror(f);
    fclose(f);
    if (bad_image) {
        fprintf(stderr, "katana-recomp: empty, unreadable or oversized boot executable\n");
        return 1;
    }
    fprintf(stderr, "loaded %llu bytes at %08x\n", (unsigned long long)n, base);
#endif
#ifdef KR_TRANSLATES
    if (!kr_translate(kr_ram + (base & 0x00FFFFFFu), (uint32_t)n, base, kr_replaced, kr_replaced_count)) {
        fprintf(stderr, "katana-recomp: the executable could not be translated: %s\n", kr_translate_error());
        return 1;
    }
    fprintf(stderr, "translated: %u functions\n", kr_fn_count);
#endif

    kr_ctx *c = &ctx;
    c->r[15] = 0x8D000000u;          /* stack at the top of main RAM */
    c->vbr = 0x8C00F400u;            /* where the boot ROM leaves VBR for a Katana program */
    c->sr = KR_SR_MD | KR_SR_BL | KR_SR_IMASK;
    kr_set_fpscr(c, 0x00040001u);    /* the Katana default: round to zero, denormals to zero */
    c->pr = 0xDEADBEEFu;
#ifndef KR_STANDALONE
    kr_bios_install(c);
#endif
    /* KR_DISC: a directory written by tools/dcdisc.py tracks. IP.BIN (the first 16 sectors
     * of the high-density area) goes where the boot ROM puts it. */
    const char *disc = getenv("KR_DISC");
    if (disc && (!kr_disc_open(disc) || kr_disc_read(45000u, 16u, kr_ram + 0x8000u) != 16u)) {
        fprintf(stderr, "katana-recomp: could not open the disc or read IP.BIN\n");
        return 1;
    }
#ifdef KR_STANDALONE
    if (!game_data(argc > 1 ? argv[1] : NULL, base)) {
        fprintf(stderr, "native: missing or incorrect game data. Supply the matching disc with KR_DISC\n");
        return 1;
    }
    fprintf(stderr, "native C, verified %u bytes of game data at %08x\n", kr_boot_bytes, base);
#endif
    kr_run(c, base);
#ifdef KR_TRACE
    dump_trace(-1);                 /* a boot entry point returning is a diagnostic stop */
#endif
    fprintf(stderr, "entry point returned\n");
    return state_report() ? 0 : 1;
}

/* ---- headless stubs for kr_overlay.h -------------------------------------------------------------- */
int kr_overlay_is_player(void) { return 0; }
int kr_overlay_agent_observer(kr_agent_observer observer) { (void)observer; return 0; }
int kr_overlay_classic_mode(void) {
    const char *e = getenv("KR_ENHANCED_HEADLESS");
    return !(e && e[0] && e[0] != '0');
}
int kr_overlay_is_online(void) { return 0; }
unsigned kr_overlay_net_rtt(void) { return 0; }
unsigned kr_overlay_net_port(void) { return 0; }
const char *kr_overlay_net_status(void) { return ""; }
uint64_t kr_overlay_code_identity(void) { return 0; }
void kr_overlay_register_net_features(uint64_t revision, uint8_t (*probe)(void)) {
    (void)revision;
    (void)probe;
}
uint8_t kr_overlay_net_features(void) { return 0; }
void kr_overlay_register_rumble(unsigned (*strength)(kr_ctx *c, unsigned port)) { (void)strength; }
void kr_overlay_register_view_key(void (*pressed)(void)) { (void)pressed; }
void kr_overlay_register_pointer(int (*is_free)(void), uint16_t (*does)(const kr_pointer *p)) { (void)is_free; (void)does; }
void kr_overlay_register_escape(int (*does)(uint16_t *buttons)) { (void)does; }
void kr_overlay_register_writing(int (*wants)(unsigned port), void (*written)(unsigned port, uint32_t character)) { (void)wants; (void)written; }
void kr_overlay_register(void (*on_draw)(void),
                         int (*on_event)(const kr_overlay_event *ev),
                         int (*is_modal)(void)) {
    (void)on_draw; (void)on_event; (void)is_modal;
}
void kr_overlay_repack_vertical(float a, float b, float c) { (void)a; (void)b; (void)c; }
void kr_overlay_repack_bands(float a, float b, float c, float d, float e, float f, float g_y, float h) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g_y; (void)h;
}
void kr_overlay_rect(float x, float y, float w, float h, uint32_t rgba) {
    (void)x; (void)y; (void)w; (void)h; (void)rgba;
}
void kr_overlay_frame(float x, float y, float w, float h, float t, uint32_t rgba) {
    (void)x; (void)y; (void)w; (void)h; (void)t; (void)rgba;
}
void kr_overlay_text(float x, float y, float s, uint32_t rgba, const char *t) {
    (void)x; (void)y; (void)s; (void)rgba; (void)t;
}
void kr_overlay_text_centered(float cx, float y, float s, uint32_t rgba, const char *t) {
    (void)cx; (void)y; (void)s; (void)rgba; (void)t;
}
unsigned kr_overlay_create_texture(unsigned w, unsigned h, const uint32_t *rgba) {
    (void)w; (void)h; (void)rgba;
    return 0;
}
void kr_overlay_blit(unsigned tex, float x, float y, float w, float h, uint32_t rgba) {
    (void)tex; (void)x; (void)y; (void)w; (void)h; (void)rgba;
}
void kr_overlay_blit_uv(unsigned tex, float x, float y, float w, float h,
                        float u0, float v0, float u1, float v1, uint32_t rgba) {
    (void)tex; (void)x; (void)y; (void)w; (void)h;
    (void)u0; (void)v0; (void)u1; (void)v1; (void)rgba;
}
void kr_overlay_launch_online(const kr_online_launch_req *req) { (void)req; }
int kr_overlay_last_online(kr_online_launch_req *req) { (void)req; return 0; }
void kr_overlay_leave_online(void) {}
