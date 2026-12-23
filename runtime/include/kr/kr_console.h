/* The console itself, for native code: what happens by itself, what time it is, and the way out.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_CONSOLE_H
#define KR_CONSOLE_H

#include "kr/kr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- what happens by itself ----
 * On the console a library hears of it by interrupts: it sets up the CPU's vector table and the graphics chip's masks, and a
 * handler finds out what it was. Once native code stands in for a game's system library there is nobody left to do that. It
 * gives one routine instead, which is called with what has happened.
 *
 * This is at the same moments as an interrupt would be: when code that runs in virtual time enters a function, jumps back in a
 * loop or waits. As long as the game has interrupts blocked (IMASK or BL in SR), and while the routine is at work, it is put off. */
enum {
    KR_AT_BLANK = 1,                            /* The vertical blank has begun, 60 times a second. */
    KR_PICTURE_DRAWN = 2                        /* The picture that was begun last is done (kr_picture.h). */
};

/* From now on `routine` hears of these, of several at once if they had to wait, and there are no interrupts for them. It may use
 * the CPU's registers as it likes: they are as before when it returns. Its stack begins at `stack`, or if that is 0 below the one
 * that was in use. A program says this once, before the game runs, in a constructor for example: it is no part of a snapshot. */
void kr_events_to(void (*routine)(kr_ctx *c, unsigned what), uint32_t stack);
extern int kr_events_off;                       /* not 0: interrupts after all, as without the port (kr_port_off) */

/* ---- the clock ----
 * Seconds since the beginning of 1950. It begins at the same moment in every run, since a run is to depend on nothing but its input. */
uint32_t kr_clock(void);

/* ---- the way out ----
 * The program ends. The console would show its menu now. */
_Noreturn void kr_leave(void);

#ifdef __cplusplus
}
#endif
#endif /* KR_CONSOLE_H */
