/* Voices (kr_voice.h) by themselves: where they are, their marks, loops and pitches, and sound memory. test_aica.c has the
 * same reached through a sound driver's requests.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr/kr_mixer.h"
#include "kr/kr_voice.h"

#include <stdio.h>
#include <stdlib.h>

uint64_t kr_cycles;
uint8_t kr_ram_pages[4096];
void kr_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_vram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
static uint32_t wrote_at, wrote_bytes;
void kr_sound_ram_written(uint32_t offset, size_t bytes) { wrote_at = offset; wrote_bytes = (uint32_t)bytes; }

static uint8_t memory[KR_SOUND_MEMORY];

#define CHECK(what) do { if (!(what)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #what); exit(1); } } while (0)

/* Virtual time so many samples of 44.1 kHz after the beginning, and a little */
static void at(unsigned samples) { kr_cycles = ((uint64_t)samples * KR_CPU_HZ + KR_MIXER_RATE - 1) / KR_MIXER_RATE; }

static void once(void) {
    at(0);
    kr_voice_reset(memory);
    kr_voice_open(5, 0xA0800100u, 2000, KR_MIXER_PCM16, 0, 0);
    kr_voice_mark(5, 990);                          /* it does not play yet */
    at(100);
    CHECK(kr_voice_position(5) == 0 && kr_voice_come() == -1);
    kr_voice_start(5, 0, 0, 0);
    kr_voice_mark(5, 990);
    at(600);
    CHECK(kr_voice_position(5) == 500 && kr_voice_come() == -1);
    at(1089);
    CHECK(kr_voice_come() == -1);
    at(1090);
    CHECK(kr_voice_come() == 5 && kr_voice_come() == -1);
    struct kr_voice_now now;
    at(5000);
    kr_voice_look(5, &now);
    CHECK(now.position == 1000 && now.length == 1000 && now.loops == 0 && !now.playing);
}

static void round_and_round(void) {
    at(0);
    kr_voice_reset(memory);
    kr_voice_open(12, 0x40000, 4096, KR_MIXER_ADPCM_STREAM, -1, 0);             /* 8,192 samples at 22,050 Hz */
    kr_voice_start_again(12, 1);
    kr_voice_mark(12, 4096);
    at(2 * 4096);
    CHECK(kr_voice_come() == 12);
    kr_voice_mark(12, 8192);
    at(2 * 8192 - 2);
    CHECK(kr_voice_come() == -1 && kr_voice_position(12) == 8191);
    at(2 * 8192 + 20);
    CHECK(kr_voice_come() == 12 && kr_voice_position(12) == 10);
    struct kr_voice_now now;
    kr_voice_look(12, &now);
    CHECK(now.loops == 1 && now.playing);
    kr_voice_mark(12, 4096);
    kr_voice_stop(12);                              /* and nobody is told of it any more */
    at(4 * 8192);
    CHECK(kr_voice_come() == -1 && kr_voice_position(12) == 10);
    kr_voice_open(3, 0, 1000, KR_MIXER_PCM8, 0, 0);
    kr_voice_start(3, 1, 200, 300);
    at(4 * 8192 + 450);
    CHECK(kr_voice_position(3) == 250);
}

static void several(void) {
    at(0);
    kr_voice_reset(memory);
    for (unsigned voice = 60; voice < 64; voice++) {
        kr_voice_open(voice, 0, 100, KR_MIXER_PCM8, 0, 0);
        kr_voice_start(voice, 0, 0, 0);
        kr_voice_mark(voice, 160 - voice);
    }
    kr_voice_close(62);
    at(1000);
    CHECK(kr_voice_come() == 60 && kr_voice_come() == 61 && kr_voice_come() == 63 && kr_voice_come() == -1);
    kr_voice_open(64, 0, 100, KR_MIXER_PCM8, 0, 0); /* There is no such voice. */
    kr_voice_start(64, 0, 0, 0);
    CHECK(kr_voice_position(64) == 0);
}

static void pitches(void) {
    static const struct { uint32_t rate; int octave; unsigned fraction; } known[] = {
        {44100, 0, 0}, {22050, -1, 0}, {11025, -2, 0}, {88200, 1, 0}, {88199, 0, 1023}, {44101, 0, 1}, {33075, -1, 513},
        {8000, -3, 463}, {0, -5, 839}, {2506, -5, 839}, {48000, 0, 91}, {32000, -1, 463},
    };
    for (unsigned i = 0; i < sizeof known / sizeof *known; i++) {
        int octave;
        unsigned fraction;
        kr_voice_pitch_of(known[i].rate, &octave, &fraction);
        if (octave == known[i].octave && fraction == known[i].fraction) continue;
        fprintf(stderr, "%u a second: octave %d and %u, not %d and %u\n", known[i].rate, octave, fraction, known[i].octave, known[i].fraction);
        exit(1);
    }
    at(0);
    kr_voice_reset(memory);
    kr_voice_open(0, 0, 60000, KR_MIXER_PCM8, 0, 0);
    kr_voice_start(0, 0, 0, 0);
    at(1000);
    kr_voice_pitch(0, 1, 0);
    at(2000);
    kr_voice_pitch(0, -1, 512);
    at(4000);
    CHECK(kr_voice_position(0) == 1000 + 2000 + 1500);
    kr_voice_pitch_heard(0, 3, 7);                  /* The game does not hear that. */
    kr_voice_pitch_heard(64, 3, 7);
    at(6000);
    CHECK(kr_voice_position(0) == 1000 + 2000 + 3000);
}

static void sound_memory(void) {
    kr_voice_reset(memory);
    CHECK(kr_voice_view(0x1000, 4) == memory + 0x1000 && kr_voice_view(0xA0801000u, 4) == memory + 0x1000);
    CHECK(!kr_voice_view(KR_SOUND_MEMORY - 4u, 8) && !kr_voice_view(0x8C010000u, 4) && !kr_voice_edit(0xFF000000u, 4));
    wrote_bytes = 0;
    CHECK(kr_voice_edit(0x80802000u, 64) == memory + 0x2000 && wrote_at == 0x2000 && wrote_bytes == 64);
}

int main(void) {
    once();
    round_and_round();
    several();
    pitches();
    sound_memory();
    puts("Voice tests passed");
    return 0;
}
