/* Holding a run to 60 frames a second, its pictures to an even beat, and the run to the others'
 * time online (kr_play.c). It is told the host's time in nanoseconds and never asks for it, so
 * tests/test_pace.c can make it up. Once a frame, in this order: kr_pace_with (online),
 * kr_pace_even (with rollback) and the wait it asks for, kr_pace_shown, kr_pace_wait and that
 * wait, kr_pace_go. tools/model_rollback.py plays two machines by the same rules.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_PACE_H
#define KR_PACE_H

#include <stdint.h>

#define KR_PACE_FRAME (UINT64_C(1000000000) / 60u)
#define KR_PACE_LATE UINT64_C(4000000)      /* a picture that comes this much after its time is a late one */
#define KR_PACE_HOLD UINT64_C(3000000)      /* how much longer a frame lasts on a machine that is ahead */
#define KR_PACE_EASE UINT64_C(50000)        /* how much sooner pictures come with each frame, as things calm down */
#define KR_PACE_SLOW UINT64_C(1000000)      /* a frame that lasts this much too long is a slow one */

typedef struct {
    uint64_t deadline;                      /* when the frame's time is up; 0 starts again from the next one */
    uint64_t shown;                         /* when the last picture came */
    uint64_t pictures, late, very_late;     /* pictures timed, those 4 ms late, and those half a frame late */
    uint64_t latest, lost;                  /* the latest by; time given up, by not making up for it */
    uint64_t ready;                         /* how long after its start the slowest frame lately was ready */
    uint64_t evened;                        /* what pictures waited for it, in all */
    double lead;                            /* frames ahead of the others, over about half a second */
    uint64_t held;                          /* frames that lasted longer for it */
    uint64_t begun, longer;                 /* when this frame began, and how much longer it shall last for that */
    uint32_t slow;                          /* the last 32 frames, the newest lowest: a bit for each slow one */
} kr_pace;

/* How long a frame that is done at `now` has to wait for its time to be up. */
static inline uint64_t kr_pace_wait(const kr_pace *p, uint64_t now) {
    return p->deadline > now ? p->deadline - now : 0;
}

/* The next frame starts at `now`, after that wait. If it is late by no more than `make_up` the
 * ones after it wait less, until they are back on time; if by more, that time is given up and
 * the next frame is timed from now.
 *
 * A run alone makes up for 4 ms. A long load or a dragged window is not raced after: that
 * would only hand the sound device a burst it has to play late. With
 * rollback it is a whole frame: some frames have others to play again first and the next ones
 * have time to spare, the sound queued is a longer cushion than that, and time one machine
 * gives up is time the others lose too. */
static inline void kr_pace_go(kr_pace *p, uint64_t now, uint64_t make_up) {
    p->slow = p->slow << 1 | (p->begun && now - p->begun > KR_PACE_FRAME + p->longer + KR_PACE_SLOW);
    p->begun = now;
    p->longer = 0;
    uint64_t late = p->deadline && now > p->deadline ? now - p->deadline : 0;
    if (!p->deadline || late > make_up) {
        p->lost += late;
        p->deadline = now;
    }
    p->deadline += KR_PACE_FRAME;
}

/* Whether nearly every frame has lasted too long for half a second. Something holds all of them up
 * then, such as a display with fewer than 60 pictures a second that each has to wait for. A load
 * is one long frame, and after some that were played again others are shorter. */
static inline int kr_pace_too_slow(const kr_pace *p) {
    unsigned slow = 0;
    for (uint32_t left = p->slow; left; left &= left - 1u) slow++;
    return slow >= 28u;
}

/* With rollback: how long to keep a picture that is ready at `now`, so that pictures come
 * evenly. A frame that has others to play again first has its picture ready milliseconds
 * after the rest. Shown as they come, they would jerk although every frame is on time. So a
 * picture comes as long after its frame's start as the slowest one lately was ready, less 3 ms
 * for every second since, and never after the frame's time is up. */
static inline uint64_t kr_pace_even(kr_pace *p, uint64_t now) {
    if (!p->deadline) return 0;
    uint64_t start = p->deadline - KR_PACE_FRAME, ready = now > start ? now - start : 0;
    if (ready > KR_PACE_FRAME) ready = KR_PACE_FRAME;
    p->ready = p->ready > ready + KR_PACE_EASE ? p->ready - KR_PACE_EASE : ready;
    p->evened += p->ready - ready;
    return p->ready - ready;
}

/* The frame's picture goes to the screen at `now`. */
static inline void kr_pace_shown(kr_pace *p, uint64_t now) {
    uint64_t stood = now - p->shown;                /* how long the one before was there */
    p->shown = now;
    if (!p->deadline) return;                       /* nothing to time it by: the first, or after a load */
    p->pictures++;
    if (stood <= KR_PACE_FRAME + KR_PACE_LATE) return;
    p->late++;
    p->very_late += stood > KR_PACE_FRAME * 3u / 2u;
    if (stood - KR_PACE_FRAME > p->latest) p->latest = stood - KR_PACE_FRAME;
}

/* Keeping time with the others: once a frame, how many frames this machine is ahead of them
 * (kr_net_ahead). More than one, over the last half second, and this frame lasts 3 ms longer
 * (1). By an average, because on an uneven line a single reading can be a frame or two out,
 * on both sides at once, and then both would slow down for nothing. */
static inline int kr_pace_with(kr_pace *p, double ahead) {
    p->lead += (ahead - p->lead) / 32.0;
    if (p->lead <= 1.0) return 0;
    if (p->deadline) p->deadline += KR_PACE_HOLD;
    p->longer += KR_PACE_HOLD;
    p->lead -= (double)KR_PACE_HOLD / (double)KR_PACE_FRAME;        /* what that gives back */
    p->held++;
    return 1;
}

#endif
