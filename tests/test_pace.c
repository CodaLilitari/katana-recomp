/* The pace of a run (runtime/play/kr_pace.h) on a made-up clock: on time, late and made up for,
 * late and given up, a machine too slow, a display too slow, pictures on an even beat, and keeping
 * time with others over an uneven line.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "../runtime/play/kr_pace.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define MS UINT64_C(1000000)
#define FRAME KR_PACE_FRAME

/* A frame that starts at `now` and is ready `work` later: shown at once, then its time waited
 * for. When the next one starts. */
static uint64_t frame(kr_pace *p, uint64_t now, uint64_t work, uint64_t make_up) {
    now += work;
    kr_pace_shown(p, now);
    now += kr_pace_wait(p, now);
    kr_pace_go(p, now, make_up);
    return now;
}

/* The same with rollback: its picture comes on the beat. */
static uint64_t even_frame(kr_pace *p, uint64_t now, uint64_t work) {
    now += work;
    now += kr_pace_even(p, now);
    kr_pace_shown(p, now);
    now += kr_pace_wait(p, now);
    kr_pace_go(p, now, FRAME);
    return now;
}

static void on_time(void) {
    kr_pace p = {0};
    uint64_t t = frame(&p, 5000 * MS, 0, KR_PACE_LATE);     /* the first starts the clock and is not counted */
    CHECK(t == 5000 * MS && p.pictures == 0);
    for (unsigned i = 1; i <= 600; i++)
        CHECK(frame(&p, t + (i - 1) * FRAME, 9 * MS + i % 4u * MS, KR_PACE_LATE) == t + i * FRAME);
    CHECK(p.pictures == 600 && p.late == 0 && p.very_late == 0 && p.latest == 0 && p.lost == 0);
}

/* 3 ms late is made up for in any run: the next frame waits that much less, and nothing is lost. */
static void a_little_late(void) {
    kr_pace p = {0};
    uint64_t start = frame(&p, MS, 0, KR_PACE_LATE), t = frame(&p, start, FRAME + 3 * MS, KR_PACE_LATE);
    CHECK(t == start + FRAME + 3 * MS && p.late == 0 && p.lost == 0);
    CHECK(frame(&p, t, 2 * MS, KR_PACE_LATE) == start + 2 * FRAME);
    CHECK(p.pictures == 2 && p.late == 0 && p.lost == 0);
}

/* 10 ms late: alone the time is given up. With rollback the next frames, which take 12 ms, make
 * up for it by 4.7 ms each, until they wait again. The picture that came late counts, once. */
static void late(void) {
    kr_pace alone = {0}, online = {0};
    uint64_t start = frame(&alone, MS, 0, KR_PACE_LATE), t = frame(&alone, start, FRAME + 10 * MS, KR_PACE_LATE);
    CHECK(alone.late == 1 && alone.very_late == 1 && alone.latest == 10 * MS && alone.lost == 10 * MS);
    CHECK(frame(&alone, t, 12 * MS, KR_PACE_LATE) == t + FRAME);

    CHECK(frame(&online, MS, 0, FRAME) == start);
    t = frame(&online, start, FRAME + 10 * MS, FRAME);
    CHECK(online.late == 1 && online.latest == 10 * MS && online.lost == 0);
    t = frame(&online, t, 12 * MS, FRAME);
    CHECK(t == start + FRAME + 22 * MS);                    /* 5.3 ms late still: no wait */
    t = frame(&online, t, 12 * MS, FRAME);
    CHECK(t == start + FRAME + 34 * MS);                    /* 0.7 ms */
    CHECK(frame(&online, t, 12 * MS, FRAME) == start + 4 * FRAME);
    CHECK(online.pictures == 4 && online.late == 1 && online.lost == 0);

    /* More than a frame late is a load or a dragged window, there too. */
    t = frame(&online, start + 4 * FRAME, 2 * FRAME + MS, FRAME);
    CHECK(online.late == 2 && online.lost == FRAME + MS && frame(&online, t, 0, FRAME) == t + FRAME);
}

/* 6 ms late is a late picture, but not by half a frame. */
static void not_very_late(void) {
    kr_pace p = {0};
    uint64_t t = frame(&p, MS, 0, FRAME);
    frame(&p, t, FRAME + 6 * MS, FRAME);
    CHECK(p.late == 1 && p.very_late == 0 && p.latest == 6 * MS);
}

/* 18 ms for every frame: the game runs slower and says by how much, but no picture comes late. */
static void too_slow(void) {
    kr_pace p = {0};
    uint64_t start = frame(&p, MS, 0, FRAME), t = start;
    for (unsigned i = 0; i < 600; i++) t = frame(&p, t, 18 * MS, FRAME);
    CHECK(t == start + 600 * 18 * MS && p.late == 0);
    CHECK(p.lost > 700 * MS && p.lost <= 800 * MS);         /* 600 times 1.33 ms, but for the last not yet given up */
}

/* No deadline (a state loaded, fast-forward held): it starts again, and the gap is no late picture. */
static void again(void) {
    kr_pace p = {0};
    uint64_t t = frame(&p, MS, 0, KR_PACE_LATE);
    t = frame(&p, t, MS, KR_PACE_LATE);
    p.deadline = 0;
    t = frame(&p, t, 300 * MS, KR_PACE_LATE);
    CHECK(p.pictures == 1 && p.late == 0 && p.lost == 0);
    CHECK(frame(&p, t, MS, KR_PACE_LATE) == t + FRAME && p.pictures == 2 && p.late == 0);
}

/* Every third frame has others to play again and is ready after 14 ms, the others after 4. As
 * they come, one picture in three is 10 ms late. On the beat of the slowest, none is by even a
 * tenth of a millisecond, and no frame starts late for it. Once nothing is played again the
 * pictures come sooner and sooner, 0.05 ms a frame, and in the end at once. */
static void an_even_beat(void) {
    kr_pace jerky = {0}, even = {0};
    uint64_t t = frame(&jerky, MS, 0, FRAME), start = even_frame(&even, MS, 0);
    for (unsigned i = 0; i < 300; i++) t = frame(&jerky, t, i % 3u == 2 ? 14 * MS : 4 * MS, FRAME);
    CHECK(jerky.late == 100 && jerky.very_late == 100 && jerky.latest == 10 * MS && jerky.lost == 0);
    for (unsigned i = 0; i < 300; i++) {
        uint64_t before = even.shown;
        CHECK(even_frame(&even, start + i * FRAME, i % 3u == 2 ? 14 * MS : 4 * MS) == start + (i + 1) * FRAME);
        if (i > 2) CHECK(even.shown - before > FRAME - MS / 5 && even.shown - before < FRAME + MS / 5);
    }
    CHECK(even.late == 1 && even.lost == 0);                /* the first of them, before the beat was known */
    CHECK(even.evened > 1900 * MS && even.evened < 2000 * MS);      /* 10 ms for two pictures in three */
    t = start + 300 * FRAME;
    unsigned calm = 0;
    while (even.ready > 4 * MS) {
        uint64_t before = even.shown;
        t = even_frame(&even, t, 4 * MS);
        CHECK(even.shown - before == FRAME - KR_PACE_EASE);
        CHECK(++calm <= 201);
    }
    CHECK(calm >= 199);
    uint64_t evened = even.evened;
    even_frame(&even, t, 4 * MS);
    CHECK(even.evened == evened);

    /* A frame that takes longer than its time is not waited for by the next ones: no picture is
     * kept past the time its frame is up. */
    kr_pace p = {0};
    t = even_frame(&p, MS, 0);
    t = even_frame(&p, t, 60 * MS);
    CHECK(p.ready == FRAME && kr_pace_even(&p, t + 4 * MS) <= FRAME - 4 * MS);
    p.deadline = 0;
    CHECK(kr_pace_even(&p, t + 500 * MS) == 0);
}

/* A display that every frame waits for. With 30 or 50 pictures a second it is found out within half a second, with and
 * without rollback. One with 59.94 is not too slow, nor is a load, a frame in three that has others to play again, or a run
 * that others hold back. */
static uint64_t on_display(kr_pace *p, uint64_t t, uint64_t work, uint64_t beat, uint64_t make_up) {
    t += work;
    kr_pace_shown(p, t);
    t += beat - t % beat;
    t += kr_pace_wait(p, t);
    kr_pace_go(p, t, make_up);
    return t;
}
static void too_slow_a_display(void) {
    static const struct { double rate; int slow; } displays[] = {{24, 1}, {30, 1}, {50, 1}, {59.94, 0}, {60, 0}, {144, 0}};
    for (unsigned d = 0; d < sizeof displays / sizeof displays[0]; d++)
        for (unsigned back = 0; back < 2; back++) {
            kr_pace p = {0};
            uint64_t t = MS, beat = (uint64_t)(1e9 / displays[d].rate);
            unsigned found = 0;
            for (unsigned i = 1; i <= 3000 && !found; i++) {
                t = on_display(&p, t, 4 * MS + i % 3u * MS, beat, back ? FRAME : KR_PACE_LATE);
                if (kr_pace_too_slow(&p)) found = i;
            }
            CHECK(displays[d].slow ? found >= 28 && found <= 33 : !found);
        }
    kr_pace p = {0};
    uint64_t t = frame(&p, MS, 0, FRAME);
    for (unsigned i = 0; i < 3000; i++) {
        kr_pace_with(&p, i % 200u < 40 ? 6.0 : 0.0);
        t = frame(&p, t, i % 500u == 0 ? 900 * MS : i % 3u == 2 ? 30 * MS : 4 * MS, FRAME);
        CHECK(!kr_pace_too_slow(&p));
    }
    CHECK(p.held > 100);
}

/* Level with the others, on a line that puts a single reading up to two frames out: nobody
 * slows down. Four frames ahead: 3 ms a frame, until less than one ahead, and then no more.
 * Behind: never. */
static void with_others(void) {
    kr_pace p = {0};
    p.deadline = FRAME;
    uint32_t seed = 1;
    for (unsigned i = 0; i < 5000; i++) {
        seed = seed * 1664525u + 1013904223u;
        CHECK(!kr_pace_with(&p, ((seed >> 8) % 4001u) / 1000.0 - 2.0));
    }
    CHECK(p.held == 0 && p.deadline == FRAME && p.lead > -1 && p.lead < 1);

    kr_pace ahead = {0};
    ahead.deadline = FRAME;
    double by = 4.0;
    for (unsigned i = 0; i < 600; i++) by -= kr_pace_with(&ahead, by) * 3.0 * 60.0 / 1000.0;
    CHECK(by <= 1.0 && by > 0.0);
    CHECK(ahead.held >= 17 && ahead.held <= 22 && ahead.deadline == FRAME + ahead.held * KR_PACE_HOLD);
    uint64_t held = ahead.held;
    for (unsigned i = 0; i < 600; i++) CHECK(!kr_pace_with(&ahead, by));
    CHECK(ahead.held == held);

    kr_pace behind = {0};
    for (unsigned i = 0; i < 600; i++) CHECK(!kr_pace_with(&behind, -4.0));
    CHECK(behind.held == 0 && behind.lead < -3.9);
}

int main(void) {
    on_time();
    a_little_late();
    late();
    not_very_late();
    too_slow();
    too_slow_a_display();
    again();
    an_even_beat();
    with_others();
    puts("Pace tests passed");
    return 0;
}
