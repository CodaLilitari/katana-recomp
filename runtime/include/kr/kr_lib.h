/* katana-recomp runtime: helpers for native replacements of a game's library functions.
 *
 * A replacement is a `void name(kr_ctx *c)` that recompile.py --overrides puts at an
 * address. It is entered as the function there was: arguments in R4 to R7, the result
 * expected in R0, R8 to R15 and PR to be left as found. It takes no virtual time.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_LIB_H
#define KR_LIB_H

#include "kr/kr.h"

#include <stdio.h>
#include <stdlib.h>

/* Call a function of the game from a replacement, as recompiled code would: four
 * arguments in, R0 out. The callee keeps R8 to R15; PR is restored here. */
static inline uint32_t kr_lib_call(kr_ctx *c, uint32_t target, uint32_t a, uint32_t b, uint32_t d, uint32_t e) {
    uint32_t pr = c->pr;
    c->r[4] = a;
    c->r[5] = b;
    c->r[6] = d;
    c->r[7] = e;
    kr_safe_point_held++;               /* no save or rewind while the replacement waits for this */
    kr_call(c, target);
    kr_safe_point_held--;
    if (c->resume) {
        fprintf(stderr, "katana-recomp: the function at %08x called from a native replacement "
                        "did not return (it continues at %08x)\n", target, c->resume);
        exit(2);
    }
    c->pr = pr;
    return c->r[0];
}

/* A string of the game's, copied out. Returns its length, cut to fit. */
static inline size_t kr_lib_string(kr_ctx *c, uint32_t address, char *out, size_t size) {
    size_t n = 0;
    while (n + 1 < size) {
        char ch = (char)kr_read8(c, address + (uint32_t)n);
        if (!ch) break;
        out[n++] = ch;
    }
    out[n] = 0;
    return n;
}

#endif
