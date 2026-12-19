/* The native sound mixer: formats, level, pan, send, pitch, loops, release, the clock and
 * the disc input.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_mixer.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM (64u << 10)

static uint8_t ram[RAM];
static int16_t out[2 * 4096];
static unsigned frames;
static uint64_t now;

static void sink(const int16_t *data, unsigned count, void *user) {
    assert(user == ram && frames + count <= 4096);
    memcpy(out + 2u * frames, data, 4u * count);
    frames += count;
}

static void start(void) {
    memset(ram, 0, sizeof ram);
    kr_mixer_reset(ram, RAM);
    kr_mixer_set_sink(sink, ram);
    frames = 0;
    now = 0;
}

static void run(unsigned count) {
    frames = 0;
    now += count;
    kr_mixer_render(now);
    assert(frames == count);
}

static void put16(uint32_t at, int value) {
    ram[at] = (uint8_t)(value & 0xFF);
    ram[at + 1] = (uint8_t)((value >> 8) & 0xFF);
}

static void near(int actual, int expected) {
    if (abs(actual - expected) > 1) {
        fprintf(stderr, "expected %d, got %d\n", expected, actual);
        abort();
    }
}

static void pcm16_plays_once_at_full_level(void) {
    start();
    for (int i = 0; i < 8; i++) put16(0x100 + 2 * i, 1000 * (i + 1));
    kr_mixer_open(3, 0x100, 16, KR_MIXER_PCM16, 0);
    assert(!kr_mixer_playing(3));                   /* opened, not started */
    run(4);
    for (unsigned i = 0; i < 8; i++) assert(out[i] == 0);
    kr_mixer_key_on(3, 0);
    run(10);
    for (int i = 0; i < 8; i++) {
        assert(out[2 * i] == 1000 * (i + 1) && out[2 * i + 1] == 1000 * (i + 1));
    }
    assert(out[16] == 0 && out[18] == 0);
    assert(!kr_mixer_playing(3) && kr_mixer_position(3) == 8);
}

static void level_pan_and_send(void) {
    start();
    for (int i = 0; i < 64; i++) put16(2 * i, 16384);
    kr_mixer_open(0, 0, 128, KR_MIXER_PCM16, 0);
    kr_mixer_key_on(0, 1);
    run(1);
    assert(out[0] == 16384 && out[1] == 16384);
    kr_mixer_level(0, 16);                          /* 16 steps of 0.375 dB: 6 dB down */
    run(1);
    near(out[0], 8211);
    near(out[1], 8211);
    kr_mixer_level(0, 255);                         /* 95.6 dB down: nothing left of 16 bits */
    run(1);
    assert(out[0] == 0);
    kr_mixer_level(0, 0);
    kr_mixer_pan(0, 0x1F);                          /* right off: all the way left */
    run(1);
    assert(out[0] == 16384 && out[1] == 0);
    kr_mixer_pan(0, 0x0F);                          /* left off: all the way right */
    run(1);
    assert(out[0] == 0 && out[1] == 16384);
    kr_mixer_pan(0, 0x11);                          /* right down one step of 3 dB */
    run(1);
    assert(out[0] == 16384);
    near(out[1], 11599);
    kr_mixer_pan(0, 0x00);                          /* the other centre */
    kr_mixer_send(0, 14);
    run(1);
    near(out[0], 11599);
    near(out[1], 11599);
    kr_mixer_send(0, 0);
    run(1);
    assert(out[0] == 0 && out[1] == 0);
}

static void settings_wait_for_the_key(void) {
    start();
    for (int i = 0; i < 64; i++) put16(2 * i, 8000);
    for (int i = 0; i < 64; i++) put16(0x200 + 2 * i, -4000);
    kr_mixer_open(1, 0, 128, KR_MIXER_PCM16, 0);
    kr_mixer_level(1, 16);
    kr_mixer_key_on(1, 1);
    run(1);
    near(out[0], 4009);
    kr_mixer_open(1, 0x200, 128, KR_MIXER_PCM16, 0);    /* a new sample for the same voice */
    run(1);
    near(out[0], 4009);                             /* the old one still sounds, at its level */
    kr_mixer_key_on(1, 1);
    run(1);
    assert(out[0] == -4000);                        /* the new one, with the level opening reset */
    kr_mixer_close(1);
    run(1);
    assert(out[0] == -4000);
}

static void pitch_and_interpolation(void) {
    start();
    put16(0, 0);
    put16(2, 4000);
    put16(4, 8000);
    put16(6, 8000);
    kr_mixer_open(2, 0, 8, KR_MIXER_PCM16, 0xF << 11);  /* an octave down: 22,050 Hz */
    kr_mixer_key_on(2, 0);
    run(8);
    const int expected[8] = {0, 2000, 4000, 6000, 8000, 8000, 8000, 4000};
    for (int i = 0; i < 8; i++) assert(out[2 * i] == expected[i]);   /* the last sample fades into silence */
    assert(!kr_mixer_playing(2));
    run(1);
    assert(out[0] == 0);

    start();
    for (int i = 0; i < 8; i++) put16(2 * i, 1000 * i);
    kr_mixer_open(2, 0, 16, KR_MIXER_PCM16, 1 << 11);   /* an octave up */
    kr_mixer_key_on(2, 0);
    run(2);
    assert(out[0] == 0 && out[2] == 2000);
    kr_mixer_pitch(2, 0, 512);                          /* half as fast again as the original */
    run(2);
    assert(out[0] == 4000 && out[2] == 5500 && kr_mixer_position(2) == 7);
}

static void loops(void) {
    start();
    const int8_t wave[4] = {10, 20, 30, 40};
    memcpy(ram + 0x40, wave, 4);
    kr_mixer_open(5, 0x40, 4, KR_MIXER_PCM8, 0);
    kr_mixer_loop_points(5, 1, 3);
    kr_mixer_key_on(5, 1);
    run(7);
    const int expected[7] = {10, 20, 30, 20, 30, 20, 30};
    for (int i = 0; i < 7; i++) assert(out[2 * i] == expected[i] * 256);
    assert(kr_mixer_playing(5) && kr_mixer_position(5) == 1);    /* the sample the next tick plays */
    kr_mixer_key_on(5, 0);                           /* the same points without the loop: stop at the end */
    run(4);
    assert(out[0] == 2560 && out[2] == 5120 && out[4] == 7680 && out[6] == 0);
    assert(!kr_mixer_playing(5) && kr_mixer_position(5) == 3);
    kr_mixer_loop_points(5, 3, 3);                   /* refused: not a range */
    kr_mixer_loop_points(5, 0, 9);                   /* refused: past the sample */
    kr_mixer_key_on(5, 1);
    run(4);
    assert(out[0] == 2560 && out[2] == 5120 && out[4] == 7680 && out[6] == 5120);
}

/* By the manual's formula, from D = 127: +7 gives 238 (D 304), -7 gives -332 (D 729),
 * +0 gives -241 (D 654), +4 gives 494 (D 784). The low half of a byte comes first. */
static void adpcm(void) {
    start();
    ram[0x80] = 0xF7;
    ram[0x81] = 0x40;
    kr_mixer_open(7, 0x80, 2, KR_MIXER_ADPCM, 0);
    kr_mixer_key_on(7, 1);
    run(8);
    const int once[4] = {238, -332, -241, 494};
    for (int i = 0; i < 8; i++) assert(out[2 * i] == once[i % 4]);   /* a loop starts from the same state */

    kr_mixer_open(7, 0x80, 2, KR_MIXER_ADPCM_STREAM, 0);
    kr_mixer_key_on(7, 1);
    run(6);
    for (int i = 0; i < 4; i++) assert(out[2 * i] == once[i]);
    assert(out[8] == 494 + ((15 * 784) >> 3));       /* a stream carries on from where it was */
    assert(out[10] == out[8] - ((15 * ((784 * 614) >> 8)) >> 3));

    ram[0x90] = 0x77;                                /* the step width stops at 24,576 */
    memset(ram + 0x91, 0x77, 15);
    kr_mixer_open(7, 0x90, 16, KR_MIXER_ADPCM, 0);
    kr_mixer_key_on(7, 0);
    run(32);
    assert(out[62] == 32767);                        /* and the sample at 16 bits */
}

static void release_and_clock(void) {
    start();
    for (int i = 0; i < 512; i++) put16(2 * i, 20000);
    kr_mixer_open(9, 0, 1024, KR_MIXER_PCM16, 0);
    kr_mixer_key_on(9, 1);
    run(2);
    kr_mixer_key_off(9);
    run(200);
    assert(out[0] == 20000 && out[2 * 80] > 9000 && out[2 * 80] < 11000);
    assert(out[2 * 158] > 0 && out[2 * 158] < 300 && out[2 * 159] == 0);
    assert(!kr_mixer_playing(9));
    for (unsigned i = 1; i < 159; i++) assert(out[2 * i] <= out[2 * i - 2]);

    frames = 0;
    kr_mixer_render(now);                            /* nothing new to mix */
    kr_mixer_render(now - 5);                        /* the clock does not run backwards */
    assert(frames == 0);
    run(1500);                                       /* more than one internal block */

    kr_mixer_set_sink(NULL, NULL);                   /* off: no voices, no output, no cost */
    assert(!kr_mixer_active());
    kr_mixer_open(9, 0, 1024, KR_MIXER_PCM16, 0);
    kr_mixer_key_on(9, 1);
    frames = 0;
    kr_mixer_render(now + 100);
    assert(frames == 0 && !kr_mixer_playing(9));
}

static void refuses_what_is_out_of_range(void) {
    start();
    kr_mixer_open(64, 0, 16, KR_MIXER_PCM16, 0);     /* no such voice */
    kr_mixer_key_on(64, 0);
    kr_mixer_open(1, RAM - 8, 16, KR_MIXER_PCM16, 0);    /* runs past sound memory */
    kr_mixer_key_on(1, 0);
    kr_mixer_open(2, UINT32_MAX, 16, KR_MIXER_PCM16, 0);
    kr_mixer_key_on(2, 0);
    kr_mixer_open(3, 0, 16, 4, 0);                   /* no such format */
    kr_mixer_key_on(3, 0);
    kr_mixer_open(4, 0, 0, KR_MIXER_PCM16, 0);       /* empty */
    kr_mixer_key_on(4, 0);
    for (unsigned i = 0; i <= 64; i++) assert(!kr_mixer_playing(i));
    run(16);
    for (unsigned i = 0; i < 32; i++) assert(out[i] == 0);

    for (int i = 0; i < 64; i++) put16(2 * i, 30000);    /* many loud voices do not wrap round */
    for (unsigned v = 0; v < 8; v++) {
        kr_mixer_open(v, 0, 128, KR_MIXER_PCM16, 0);
        kr_mixer_key_on(v, 1);
    }
    run(1);
    assert(out[0] == 32767 && out[1] == 32767);
}

static unsigned disc_left, disc_asked;

static unsigned disc(int16_t *dst, unsigned count, void *user) {
    assert(user == ram);
    disc_asked += count;
    unsigned n = count < disc_left ? count : disc_left;
    for (unsigned i = 0; i < n; i++) {
        dst[2u * i] = 10000;
        dst[2u * i + 1u] = -20000;
    }
    disc_left -= n;
    return n;
}

static void disc_input(void) {
    start();
    kr_mixer_cd(disc, ram);
    disc_left = 1000;
    disc_asked = 0;
    run(4);                                         /* sends start off: the disc turns unheard */
    assert(disc_asked == 4 && disc_left == 996);
    for (unsigned i = 0; i < 8; i++) assert(out[i] == 0);

    kr_mixer_cd_send(15, 15);                       /* full, left to the left and right to the right */
    run(4);
    for (unsigned i = 0; i < 4; i++) assert(out[2 * i] == 10000 && out[2 * i + 1] == -20000);

    kr_mixer_cd_send(12, 9);                        /* -9 dB and -18 dB: 11627 and 4125 in Q15 */
    run(2);
    assert(out[0] == 3548 && out[1] == -2518);      /* an arithmetic shift rounds down */

    kr_mixer_cd_send(15, 15);
    kr_mixer_cd_pan(0x0F, 0x1F);                    /* crossed over */
    run(2);
    assert(out[0] == -20000 && out[1] == 10000);
    kr_mixer_cd_pan(0x10, 0x00);                    /* both in the middle */
    run(2);
    assert(out[0] == -10000 && out[1] == -10000);
    kr_mixer_cd_pan(0x13, 0x1F);                    /* left: its right side 9 dB down. Right: all to the left */
    run(2);
    assert(out[0] == -10000 && out[1] == 3548);

    /* It is summed with the voices and clipped with them. */
    kr_mixer_cd_pan(0x1F, 0x0F);
    for (int i = 0; i < 4; i++) put16(0x200 + 2 * i, 30000);
    kr_mixer_open(1, 0x200, 8, KR_MIXER_PCM16, 0);
    kr_mixer_key_on(1, 1);
    run(3);
    for (unsigned i = 0; i < 3; i++) assert(out[2 * i] == 32767 && out[2 * i + 1] == 10000);
    kr_mixer_close(1);
    kr_mixer_key_off(1);
    run(200);                                       /* past the release */

    /* A source that runs dry leaves silence, and is still asked. */
    disc_left = 3;
    disc_asked = 0;
    run(5);
    assert(disc_asked == 5 && disc_left == 0);
    for (unsigned i = 0; i < 3; i++) assert(out[2 * i] == 10000 && out[2 * i + 1] == -20000);
    for (unsigned i = 6; i < 10; i++) assert(out[i] == 0);

    /* A reset turns the sends off and keeps the source. */
    start();
    disc_left = 10;
    disc_asked = 0;
    run(1);
    assert(disc_asked == 1 && out[0] == 0 && out[1] == 0);
    kr_mixer_cd(NULL, NULL);
    run(1);
    assert(disc_asked == 1);
}

/* The optional ramp: a level, pan or send change arrives in a straight line over N samples. */
static void ramps(void) {
    start();
    for (int i = 0; i < 4; i++) put16(0x300 + 2 * i, 10000);
    kr_mixer_open(2, 0x300, 8, KR_MIXER_PCM16, 0);
    kr_mixer_set_ramp(4);
    kr_mixer_send(2, 14);                           /* before the start: no ramp, a start begins at its gain */
    kr_mixer_key_on(2, 1);
    run(2);
    assert(out[0] == 7079 && out[1] == 7079 && out[2] == 7079);     /* 23198 / 32768 of 10000 */
    kr_mixer_send(2, 15);                           /* 23198 to 32768 in four samples */
    run(5);
    int up[5] = {7809, 8539, 9270, 10000, 10000};   /* gains 25591, 27983, 30376, 32768: steps round towards the target */
    for (unsigned i = 0; i < 5; i++) assert(out[2 * i] == up[i] && out[2 * i + 1] == up[i]);
    kr_mixer_send(2, 15);                           /* the same setting again changes nothing */
    run(1);
    assert(out[0] == 10000);

    /* A change in the middle of a ramp starts from what is heard, not from the old target. */
    kr_mixer_send(2, 14);                           /* 32768 towards 23198 */
    run(2);
    assert(out[0] == 9269 && out[2] == 8539);       /* gains 30375 and 27983 */
    kr_mixer_send(2, 14);                           /* sent again mid-ramp, as a game does every frame */
    kr_mixer_send(2, 15);                           /* back up: from 27983 to 32768 */
    run(4);
    int back[4] = {8905, 9270, 9635, 10000};        /* gains 29180, 30376, 31572, 32768 */
    for (unsigned i = 0; i < 4; i++) assert(out[2 * i] == back[i]);

    /* Pan moves each side by itself: hard left takes the right side to nothing in four samples. */
    kr_mixer_pan(2, 0x1F);
    run(5);
    int right[5] = {7500, 5000, 2500, 0, 0};
    for (unsigned i = 0; i < 5; i++) assert(out[2 * i] == 10000 && out[2 * i + 1] == right[i]);

    /* A new start while a ramp is running begins at its own gain. */
    kr_mixer_pan(2, 0x10);
    run(1);
    assert(out[1] == 2500);
    kr_mixer_key_on(2, 1);
    run(1);
    assert(out[0] == 10000 && out[1] == 10000);

    /* Off again: at once. And a reset keeps the setting but forgets every ramp. */
    kr_mixer_set_ramp(0);
    kr_mixer_send(2, 14);
    run(1);
    assert(out[0] == 7079);
    kr_mixer_set_ramp(1000000);                     /* held to a tenth of a second: 4,410 samples */
    kr_mixer_send(2, 15);
    run(4000);
    assert(out[0] == 7080 && out[2 * 3999] < 10000);
    run(410);
    assert(out[2 * 408] == 9999 && out[2 * 409] == 10000);
    kr_mixer_set_ramp(0);
}

/* Test stereo saturation, detaching the callback and reset across block boundaries. */
static unsigned calls, seen;
static void mix_more(int32_t *sum, unsigned n, void *user) {
    assert(user == &seen);
    ++calls;
    for (unsigned i = 0; i < n; ++i) {
        assert(sum[2*i]==40000 && sum[2*i+1]==10000);
        sum[2*i] -= 10000;
        sum[2*i+1] += ((seen++ & 1) ? -50000 : 25000);
    }
}
static void preclip(void) {
    start();
    kr_mixer_cd(disc, ram);
    disc_left=2000;
    kr_mixer_cd_send(15,15);
    for (unsigned i = 0; i < 16; ++i) put16(i * 2, 30000);
    kr_mixer_open(1,0,32,KR_MIXER_PCM16,0);
    kr_mixer_key_on(1,1);
    kr_mixer_set_preclip(mix_more,&seen);
    run(1025);
    assert(calls==3 && seen==1025);
    for (unsigned i = 0; i < frames; ++i) {
        assert(out[2*i]==30000 && out[2*i+1]==((i&1)?-32768:32767));
    }
    kr_mixer_render(now);
    assert(seen==1025);
    kr_mixer_set_preclip(NULL,NULL);
    run(1);
    assert(seen==1025 && out[0]==32767 && out[1]==10000);
    kr_mixer_set_preclip(mix_more,&seen);
    kr_mixer_set_sink(NULL,NULL);
    kr_mixer_render(now+3);
    assert(seen==1025);
    kr_mixer_cd(NULL,NULL);
    start();
    run(5);
    assert(seen==1025 && out[0]==0 && out[1]==0);
}

int main(void) {
    preclip();
    disc_input();
    ramps();
    pcm16_plays_once_at_full_level();
    level_pan_and_send();
    settings_wait_for_the_key();
    pitch_and_interpolation();
    loops();
    adpcm();
    release_and_clock();
    refuses_what_is_out_of_range();
    puts("Mixer tests passed");
    return 0;
}
