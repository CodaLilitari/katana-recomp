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

static void dump_trace(int sig) {
    fprintf(stderr, "katana-recomp: %s at virtual cycle %llu (frame %llu), pr %08x sr %08x\n",
            sig == 0 ? "timeout" : "stopped", (unsigned long long)kr_cycles,
            (unsigned long long)(kr_cycles / 3333333u), ctx.pr, kr_get_sr(&ctx));
    fprintf(stderr, "katana-recomp: last function entries, oldest first:\n");
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t a = kr_trace_ring[(kr_trace_pos + i) & 255u];
        if (a) fprintf(stderr, " %08x", a);
    }
    fprintf(stderr, "\n");
    fflush(stderr);
    _Exit(3);
}

/* Take the snapshot on the guest thread. A watchdog reading ctx or the trace
 * ring concurrently would race with the generated code that writes them. */
void kr_trace_check_timeout(void) {
    if (deadline_ms && monotonic_ms() >= deadline_ms) dump_trace(0);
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
    const char *timeout = getenv("KR_TIMEOUT");
    unsigned seconds = timeout ? (unsigned)strtoul(timeout, NULL, 10) : 20u;
    if (seconds) deadline_ms = monotonic_ms() + (uint64_t)seconds * 1000u;
#endif
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    size_t n = fread(kr_ram + (base & 0x00FFFFFFu), 1, (16u << 20) - (base & 0x00FFFFFFu), f);
    fclose(f);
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
    if (disc && kr_disc_open(disc) && kr_disc_read(45000u, 16u, kr_ram + 0x8000u) != 16u)
        fprintf(stderr, "katana-recomp: could not read IP.BIN from the disc\n");
    kr_call(c, base);
#ifdef KR_TRACE
    dump_trace(-1);                 /* a boot entry point returning is a diagnostic stop */
#endif
    fprintf(stderr, "entry point returned\n");
    return 0;
}
