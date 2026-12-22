/* The port's checker (tools/port/check.c): what is known about each of the game's own routines.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_PORT_CHECK_H
#define KR_PORT_CHECK_H

#include "kr/kr.h"

enum { READS_R0 = 1, READS_R1 = 2, READS_FR0 = 4, READS_FR1 = 8, READS_MATRIX = 16, READS_MACL = 32,
       READS_MACH = 64 };

typedef struct check_routine {
    uint32_t address;
    const char *name;                 /* the file its C is in */
    kr_fn original, ours;             /* ours is 0 while the routine is not in C */
    uint8_t reads;                    /* which results some caller reads */
    uint8_t mode;
    unsigned long calls, compared;
    unsigned long interrupted;        /* of those: with an interrupt or timer event in between */
    unsigned long wrong, other_time;
    uint64_t longest;
} check_routine;

extern check_routine check_table[];
extern const uint32_t check_count;

/* Every routine of the game's own is replaced by one that comes here. */
void check_enter(kr_ctx *c, check_routine *f);

/* A game may have a say (Game.checker). */

/* May the word at this address of main RAM differ after this routine, for a reason known to the game? */
int check_may_differ(uint32_t routine, uint32_t address);

#endif
