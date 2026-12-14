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
#include "kr/kr_aica.h"
#include "kr/kr_mixer.h"
#include "kr_capture.h"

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
void kr_bios_install(kr_ctx *c);
int kr_disc_open(const char *dir);
uint32_t kr_disc_read(uint32_t lba, uint32_t count, uint8_t *dst);

static kr_ctx ctx;

#ifdef KR_TRACE
uint32_t kr_trace_ring[256];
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
    put32(h + 24, KR_MIXER_RATE);
    put32(h + 28, KR_MIXER_RATE * 4u);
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
    kr_aica_finish_audio();
    int ok = !audio_failed && audio_header();
    if (fclose(audio_file) != 0) ok = 0;
    audio_file = NULL;
    kr_mixer_set_sink(NULL, NULL);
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
        uint32_t a = kr_trace_ring[(kr_trace_pos + i) & 255u];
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
    if (cycle_target && kr_cycles >= cycle_target) snapshot("cycle target", 0);
    if (deadline_ms && monotonic_ms() >= deadline_ms) snapshot("timeout", 3);
}
#endif
void kr_call(kr_ctx *c, uint32_t target);

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s 1ST_READ.BIN [load-address]\n", argv[0]);
        return 2;
    }
    uint32_t base = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 0x8C010000u;
    kr_runtime_init();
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
    if (!kr_capture_configure(requests, count, (int)rgb)) {
        fprintf(stderr, "katana-recomp: cannot allocate preview recorder\n");
        return 1;
    }
    if (seconds) deadline_ms = monotonic_ms() + seconds * 1000u;
#endif
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    size_t n = fread(kr_ram + (base & 0x00FFFFFFu), 1, (16u << 20) - (base & 0x00FFFFFFu), f);
    int bad_image = !n || fgetc(f) != EOF || ferror(f);
    fclose(f);
    if (bad_image) {
        fprintf(stderr, "katana-recomp: empty, unreadable or oversized boot executable\n");
        return 1;
    }
    fprintf(stderr, "loaded %zu bytes at %08x\n", n, base);

    kr_ctx *c = &ctx;
    c->r[15] = 0x8D000000u;          /* stack at the top of main RAM */
    c->vbr = 0x8C00F400u;            /* where the boot ROM leaves VBR for a Katana program */
    c->sr = KR_SR_MD | KR_SR_BL | KR_SR_IMASK;
    kr_set_fpscr(c, 0x00040001u);    /* the Katana default: round to zero, denormals to zero */
    c->pr = 0xDEADBEEFu;
    kr_bios_install(c);
    /* KR_DISC: a directory written by tools/dcdisc.py tracks. IP.BIN (the first 16 sectors
     * of the high-density area) goes where the boot ROM puts it. */
    const char *disc = getenv("KR_DISC");
    if (disc && (!kr_disc_open(disc) || kr_disc_read(45000u, 16u, kr_ram + 0x8000u) != 16u)) {
        fprintf(stderr, "katana-recomp: could not open the disc or read IP.BIN\n");
        return 1;
    }
    kr_call(c, base);
#ifdef KR_TRACE
    dump_trace(-1);                 /* a boot entry point returning is a diagnostic stop */
#endif
    fprintf(stderr, "entry point returned\n");
    return 0;
}
