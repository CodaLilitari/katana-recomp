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
    uint8_t unset;                    /* the game calls it without all of its arguments (Game.unset) */
    uint8_t waits;                    /* it goes on for many frames, or for ever (Game.waits) */
    uint32_t unread;                  /* bit n: nobody reads its result if its second argument is n; all: ever (Game.unread) */
    uint8_t spare_of, spare;          /* a register, or 0, and how far behind what it points to there is a word that the
                                       * original fills with whatever its stack holds (Game.spare) */
    uint8_t mode;
    unsigned long calls, compared;
    unsigned long interrupted;        /* of those: with an interrupt or timer event in between */
    unsigned long wrong, other_time;
    unsigned long other_stack;        /* it led to something with another stack pointer than the original, where that matters */
    unsigned long left;               /* not compared, as another of the game's tasks ran meanwhile */
    uint64_t longest;
    uint16_t of_kind[33];             /* how many were compared for each second argument up to 31, and for all others */
} check_routine;

extern check_routine check_table[];
extern const uint32_t check_count;
extern const uint32_t check_frame;    /* the routine that the game enters about once a frame */
extern const uint32_t check_leftovers[][2];                       /* from, to (Game.leftovers), and at last two zeros */

/* Every routine of the game's own is replaced by one that comes here. */
void check_enter(kr_ctx *c, check_routine *f);
/* and so is every one of the libraries whose time depends on the stack pointer (Game.stack_matters). */
void check_stack(kr_ctx *c, uint32_t address, kr_fn original);

/* A game may have a say (Game.checker). */

/* May the word at this address of main RAM differ after this routine, for a reason known to the game? */
int check_may_differ(uint32_t routine, uint32_t address);

/* Does the game's checker answer for this routine itself, for the original and for ours? That is for what a library asks the console,
 * when Katana's has no such thing and the library's C says something else. 1 if it has answered: neither is played then. */
int check_answers(kr_ctx *c, uint32_t routine);

/* While whole runs are compared (`runs` and `rewind`): a routine is called or has come back, the original or the C. One of a library's
 * that works in memory of the game's leaves something else there than the C that stands for it, and the game gets that memory back.
 * Nobody reads what is in it, so it can be cleared here for both. */
void check_before(kr_ctx *c, uint32_t routine);
void check_after(kr_ctx *c, uint32_t routine);
extern int kr_capture_no_textures;    /* A game sets this for as long as a texture is another one, as those of a film are. */

#endif
