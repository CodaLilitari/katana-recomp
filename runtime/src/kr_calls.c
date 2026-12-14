/* katana-recomp runtime: a log of calls to chosen functions, with what they returned.
 *
 * KR_CALLS=8c029906,8c0292b4 (up to 32 entry addresses) prints, for every call of one of
 * them from anywhere, a line with the cycle, the return address and R4 to R7, and a line
 * with R0 when it has returned. An argument that points at printable text is followed by
 * the text. KR_CALLS_LIMIT (default 2000) bounds the lines per address; calls past it are
 * only counted. It is for working out what a library function does before replacing it,
 * and for comparing a replacement with the original afterwards. Trace builds only.
 *
 * A call has returned when a call-return point runs above the stack pointer it was entered
 * with, or at it in a function that is not part of the call. A function jumped to with the
 * stack and return address untouched is part of the call that jumped (a stub and its
 * target are one call, logged under the stub). Calls made inside an interrupt handler are
 * followed the same way.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef KR_TRACE

#define WATCHED 32u
#define DEPTH   64u

int kr_calls_on;
static struct { uint32_t address; uint64_t calls, limit; } watched[WATCHED];
static unsigned n_watched;
#define PARTS   4u
static struct {
    uint32_t address, sp, pr, part[PARTS];             /* part: functions the call jumped on to */
    unsigned parts;
    uint64_t id;
    int shown;
} stack[DEPTH];
static unsigned depth;
static uint64_t next_id = 1, lost;

int kr_calls_configure(const char *list, const char *limit_text) {
    if (!list) return 1;
    uint64_t limit = 2000;
    if (limit_text) {
        char *end;
        limit = strtoull(limit_text, &end, 10);
        if (!*limit_text || *end) return 0;
    }
    const char *s = list;
    while (*s) {
        char *end;
        unsigned long long a = strtoull(s, &end, 16);
        if (end == s || (*end && *end != ',') || a > 0xFFFFFFFFull || (a & 1) || n_watched == WATCHED) return 0;
        for (unsigned i = 0; i < n_watched; i++) if (watched[i].address == (uint32_t)a) return 0;
        watched[n_watched].address = (uint32_t)a;
        watched[n_watched++].limit = limit;
        s = *end ? end + 1 : end;
        if (*end && !*s) return 0;                     /* a trailing comma */
    }
    kr_calls_on = n_watched != 0;
    return n_watched != 0;
}

/* Up to 24 printable characters, if that is what the argument points at. */
static void text_at(uint32_t address, char *out, size_t size) {
    out[0] = 0;
    if (!kr_is_ram(address)) return;
    uint32_t off = address & 0x00FFFFFFu;
    size_t n = 0;
    while (n + 1 < size && off + n < (16u << 20)) {
        unsigned char ch = kr_ram[off + n];
        if (ch < 0x20 || ch > 0x7E || ch == '"') break;
        out[n++] = (char)ch;
    }
    if (n < 3 || (off + n < (16u << 20) && kr_ram[off + n] != 0)) n = 0;     /* text ends with a zero byte */
    out[n] = 0;
}

void kr_calls_enter(uint32_t address, const kr_ctx *c) {
    uint32_t sp = c->r[15];
    while (depth && sp > stack[depth - 1].sp) depth--;                 /* frames that never reported back */
    if (depth && stack[depth - 1].sp == sp && stack[depth - 1].pr == c->pr) {
        /* Same stack, same return address: the open call again (an interrupt at its first
         * instruction) or a jump onwards inside it. */
        unsigned i = 0;
        if (address == stack[depth - 1].address) return;
        while (i < stack[depth - 1].parts && stack[depth - 1].part[i] != address) i++;
        if (i == stack[depth - 1].parts && i < PARTS) stack[depth - 1].part[stack[depth - 1].parts++] = address;
        return;
    }
    unsigned w = 0;
    while (w < n_watched && watched[w].address != address) w++;
    if (w == n_watched) return;
    watched[w].calls++;
    if (depth == DEPTH) { lost++; return; }
    int shown = watched[w].calls <= watched[w].limit;
    stack[depth].address = address;
    stack[depth].sp = sp;
    stack[depth].pr = c->pr;
    stack[depth].parts = 0;
    stack[depth].id = next_id++;
    stack[depth].shown = shown;
    if (shown) {
        fprintf(stderr, "calls: #%llu call %08x cycle=%llu pr=%08x", (unsigned long long)stack[depth].id, address,
                (unsigned long long)kr_cycles, c->pr);
        for (unsigned k = 4; k < 8; k++) {
            char text[25];
            text_at(c->r[k], text, sizeof text);
            fprintf(stderr, " r%u=%08x", k, c->r[k]);
            if (text[0]) fprintf(stderr, "\"%s\"", text);
        }
        fputc('\n', stderr);
    }
    depth++;
}

void kr_calls_back(uint32_t function, const kr_ctx *c) {
    uint32_t sp = c->r[15];
    while (depth) {
        unsigned top = depth - 1, i = 0;
        if (sp < stack[top].sp) break;
        if (sp == stack[top].sp) {                     /* still inside, if this is the call's own code */
            while (i < stack[top].parts && stack[top].part[i] != function) i++;
            if (function == stack[top].address || i < stack[top].parts) break;
        }
        depth--;
        if (stack[depth].shown)
            fprintf(stderr, "calls: #%llu ret  %08x cycle=%llu r0=%08x\n", (unsigned long long)stack[depth].id,
                    stack[depth].address, (unsigned long long)kr_cycles, c->r[0]);
    }
}

void kr_calls_report(void) {
    if (!kr_calls_on) return;
    for (unsigned i = 0; i < n_watched; i++)
        fprintf(stderr, "katana-recomp: calls %08x count=%llu\n", watched[i].address,
                (unsigned long long)watched[i].calls);
    if (lost) fprintf(stderr, "katana-recomp: calls nested too deep to follow: %llu\n", (unsigned long long)lost);
}

#else
typedef int kr_calls_unused;       /* not an empty translation unit */
#endif
