/* katana-recomp runtime: the boot ROM's system calls, in C.
 *
 * A Katana program reaches the boot ROM through vectors in the system area: it loads the
 * word at 0x8C0000B0, B4, B8, BC, C0 or E0 and calls it, with the function number in r7
 * (r1 for the font call, r6 selecting a group for the GD-ROM call). The runtime fills
 * those vectors with addresses that have no code behind them, and kr_call routes a call
 * to one of those addresses here. No boot-ROM code is used or needed.
 *
 * What each call does is described in the comments; the GD-ROM calls read the disc
 * through kr_disc.c. Calls not implemented yet are logged once with their arguments.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_console.h"

#include <stdio.h>
#include <stdlib.h>

#define VEC_SYSINFO 0x8C0000B0u
#define VEC_ROMFONT 0x8C0000B4u
#define VEC_FLASHROM 0x8C0000B8u
#define VEC_GDROM 0x8C0000BCu
#define VEC_GDROM2 0x8C0000C0u
#define VEC_SYSTEM 0x8C0000E0u

/* Where the vectors point. The boot ROM's own entry points live in the same system area;
 * any distinct addresses with no game code behind them would do. */
#define HLE_SYSINFO 0x8C003C00u
#define HLE_ROMFONT 0x8C003B80u
#define HLE_FLASHROM 0x8C003D00u
#define HLE_GDROM 0x8C001000u
#define HLE_GDROM2 0x8C0010F0u
#define HLE_SYSTEM 0x8C000800u

int kr_gdrom_call(kr_ctx *c);     /* kr_disc.c, both */
unsigned kr_gdrom_reads(const kr_ctx *c);

void kr_bios_install(kr_ctx *c) {
    kr_write32(c, VEC_SYSINFO, HLE_SYSINFO);
    kr_write32(c, VEC_ROMFONT, HLE_ROMFONT);
    kr_write32(c, VEC_FLASHROM, HLE_FLASHROM);
    kr_write32(c, VEC_GDROM, HLE_GDROM);
    kr_write32(c, VEC_GDROM2, HLE_GDROM2);
    kr_write32(c, VEC_SYSTEM, HLE_SYSTEM);
}

static void log_call(const char *what, kr_ctx *c) {
    static uint32_t seen[64];
    static unsigned n;
    uint32_t key = ((uint32_t)(uintptr_t)what << 8) ^ (c->r[7] & 0xFFu) ^ ((c->r[6] & 0xFFu) << 16);
    for (unsigned i = 0; i < n; i++)
        if (seen[i] == key) return;
    if (n < 64) seen[n++] = key;
    fprintf(stderr, "katana-recomp: bios %s r4=%08x r5=%08x r6=%08x r7=%08x (pr %08x)\n",
            what, c->r[4], c->r[5], c->r[6], c->r[7], c->pr);
}

/* System information. r7: 0 initialise, 2 read an icon, 3 address of the 8-byte console ID. */
static void sysinfo(kr_ctx *c) {
    switch (c->r[7]) {
    case 0:
        for (uint32_t i = 0; i < 8; i++) kr_write8(c, 0x8C000068u + i, (uint8_t)(0x4B + i));
        c->r[0] = 0;
        return;
    case 3:
        c->r[0] = 0x8C000068u;
        return;
    }
    log_call("sysinfo", c);
    c->r[0] = (uint32_t)-1;
}

/* ROM font. r1: 0 font address, 1 lock (0 = acquired), 2 unlock. The font area reads as
 * blank glyphs; text drawn with it comes from the game's own fonts in practice. */
static void romfont(kr_ctx *c) {
    switch (c->r[1]) {
    case 0: c->r[0] = 0xA0100020u; return;
    case 1: c->r[0] = 0; return;
    case 2: c->r[0] = 0; return;
    }
    log_call("romfont", c);
    c->r[0] = (uint32_t)-1;
}

/* Flash memory: r7 0 partition info, 1 read, 2 write, 3 delete. Not present yet: every
 * call fails, which Katana libraries treat as "use defaults". */
static void flashrom(kr_ctx *c) {
    log_call("flashrom", c);
    c->r[0] = (uint32_t)-1;
}

_Noreturn void kr_leave(void) {
    fprintf(stderr, "katana-recomp: the program asked to return to the system menu or reset\n");
    if (getenv("KR_ABORT_ON_MENU")) abort();           /* request a headless trace for diagnosis */
    exit(0);
}

static void system_call(kr_ctx *c) {
    log_call("system", c);
    if (c->r[4] == 1 || c->r[4] == (uint32_t)-1 || c->r[4] == (uint32_t)-3) kr_leave();
    c->r[0] = 0;
}

/* Which of r4 to r7 a call looks at, a bit for each. A caller may have left anything in the others. */
unsigned kr_hle_reads(const kr_ctx *c, uint32_t target) {
    enum { R4 = 1, R5 = 2, R6 = 4, R7 = 8 };
    uint32_t function = c->r[7];
    switch (target) {
    case HLE_SYSINFO: return function == 2 ? R4 | R5 | R7 : R7;
    case HLE_ROMFONT: return 0;                                     /* r1 says which */
    case HLE_FLASHROM: return function == 1 || function == 2 ? R4 | R5 | R6 | R7 : function ? R4 | R7 : R4 | R5 | R7;
    case HLE_GDROM: return kr_gdrom_reads(c);
    case HLE_GDROM2: return R7;
    case HLE_SYSTEM: return R4;
    }
    return R4 | R5 | R6 | R7;
}

/* How many bytes one would put where r5 points if it did its work. After one that did not, the caller may still read them. */
unsigned kr_hle_fills(const kr_ctx *c, uint32_t target) {
    if (target == HLE_FLASHROM) return c->r[7] == 0 ? 8u : c->r[7] == 1 ? c->r[6] : 0u;
    return target == HLE_SYSINFO && c->r[7] == 2 ? 704u : 0u;
}

int kr_hle_call(kr_ctx *c, uint32_t target) {
    switch (target) {
    case HLE_SYSINFO: KR_TOUCH(KR_DEV_SYSINFO); sysinfo(c); return 1;
    case HLE_ROMFONT: KR_TOUCH(KR_DEV_ROMFONT); romfont(c); return 1;
    case HLE_FLASHROM: KR_TOUCH(KR_DEV_FLASH_CALL); flashrom(c); return 1;
    case HLE_GDROM:
        KR_TOUCH(KR_DEV_GDROM_CALL);
        if (!kr_gdrom_call(c)) log_call("gdrom", c);
        return 1;
    case HLE_GDROM2:
        KR_TOUCH(KR_DEV_GDROM_CALL);
        log_call("gdrom2", c);
        c->r[0] = 0;
        return 1;
    case HLE_SYSTEM: KR_TOUCH(KR_DEV_SYSTEM); system_call(c); return 1;
    }
    return 0;
}
