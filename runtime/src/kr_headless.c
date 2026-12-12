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

#include <stdio.h>
#include <stdlib.h>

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

static int parse_watches(const char *p) {
    if (!p) return 1;
    for (;;) {
        if (watch_count == MAX_WATCHES) return 0;
        uint32_t address = 0;
        for (int i = 0; i < 8; i++) {
            char c = *p++;
            address <<= 4;
            if (c >= '0' && c <= '9') address |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') address |= (unsigned)(c - 'a') + 10u;
            else if (c >= 'A' && c <= 'F') address |= (unsigned)(c - 'A') + 10u;
            else return 0;
        }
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

void kr_trace_hit(uint32_t address, const kr_ctx *c) {
    for (unsigned i = kr_watch_heads[KR_WATCH_BUCKET(address)]; i; i = watches[i].next) {
        if (watches[i].address != address) continue;
        if (watches[i].count++ == 0) {
            watches[i].first = kr_cycles;
            watches[i].first_pr = c->pr;
        }
        watches[i].last = kr_cycles;
        watches[i].last_pr = c->pr;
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
        if (digit > 9 || n > (max - digit) / 10u) return 0;
        n = n * 10u + digit;
    }
    *value = n;
    return 1;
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

static void snapshot(const char *reason, int status) {
    fprintf(stderr, "katana-recomp: %s at virtual cycle %llu (frame %llu), pr %08x sr %08x\n",
            reason, (unsigned long long)kr_cycles,
            (unsigned long long)(kr_cycles / KR_FRAME_CYCLES), ctx.pr, kr_get_sr(&ctx));
    kr_trace_devices();
    kr_trace_sq_summary();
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
    if (!parse_limit(getenv("KR_WATCH_ARGS"), 64, &watch_args)) {
        fprintf(stderr, "katana-recomp: invalid KR_WATCH_ARGS (expected 0 through 64)\n");
        return 2;
    }
    if (!parse_watches(getenv("KR_WATCH"))) {
        fprintf(stderr, "katana-recomp: invalid KR_WATCH (up to 32 unique even addresses, 8 hex digits each)\n");
        return 2;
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
