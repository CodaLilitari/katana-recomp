/* Timed drive status, and what the drive plays, against a synthetic disc.toc and audio
 * tracks from tools/test_runtime.py.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr/kr_mixer.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

void kr_runtime_init(void);
int kr_disc_open(const char *dir);
void kr_disc_cdda(const char *dir);
int kr_gdrom_call(kr_ctx *c);
const kr_fn_entry kr_fn_table[] = {{0, 0}}, kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 0, kr_continuation_count = 0;

#define PARAMS 0x8C001000u
#define STATUS 0x8C002000u
#define Q      0x8C003000u
#define SECOND KR_CPU_HZ

static uint32_t drive(kr_ctx *c, uint32_t fn, uint32_t a, uint32_t b) {
    c->r[4] = a;
    c->r[5] = b;
    c->r[6] = 0;
    c->r[7] = fn;
    assert(kr_gdrom_call(c));
    return c->r[0];
}

static uint32_t command(kr_ctx *c, uint32_t cmd, uint32_t a, uint32_t b, uint32_t d) {
    kr_write32(c, PARAMS, a);
    kr_write32(c, PARAMS + 4, b);
    kr_write32(c, PARAMS + 8, d);
    uint32_t id = drive(c, 0, cmd, PARAMS);
    assert(id);
    return drive(c, 1, id, STATUS);
}

static void expect_state(kr_ctx *c, uint32_t drive_state, uint8_t audio_state) {
    memset(kr_ram + (Q & 0xFFFFFFu), 0xFF, 16);
    assert(command(c, 34, 1, 14, Q) == 2);
    for (unsigned i = 0; i < 14; i++)
        assert(kr_read8(c, Q + i) == (i == 1 ? audio_state : 0));
    assert(kr_read16(c, Q + 14) == 0xFFFF);
    assert(drive(c, 4, STATUS, 0) == 0);
    assert(kr_read32(c, STATUS) == drive_state);
    assert(kr_read32(c, STATUS + 4) == 0x80u);
}

static void test_clock(kr_ctx *c) {
    expect_state(c, 1, 0);
    /* One 75th of a second, starting off the absolute sector grid. */
    kr_cycles = 31;
    assert(command(c, 20, 2, 2, 0) == 2);
    kr_cycles += SECOND / 75;
    expect_state(c, 3, 0x11);
    kr_cycles++;
    expect_state(c, 1, 0x13);
    assert(command(c, 23, 0, 0, 0) == 2);
    expect_state(c, 1, 0x13);

    /* A range with one repeat takes two seconds of playing time. */
    assert(command(c, 20, 2, 3, 1) == 2);
    kr_cycles += SECOND + 1;
    assert(command(c, 22, 0, 0, 0) == 2);
    kr_cycles += 17 * SECOND;
    assert(command(c, 22, 0, 0, 0) == 2);
    expect_state(c, 1, 0x12);
    assert(command(c, 23, 0, 0, 0) == 2);
    kr_cycles += SECOND - 2;
    expect_state(c, 3, 0x11);
    kr_cycles++;
    expect_state(c, 1, 0x13);
}

static void test_rejections(kr_ctx *c) {
    assert(command(c, 20, 4, 4, 0) == 2);
    kr_cycles += SECOND / 2;
    const uint32_t bad[][3] = {
        {0, 1, 0}, {1, 1, 0}, {3, 2, 0}, {2, 4, 0}, {4, 5, 0},
        {6, 6, 0}, {4, 4, 16}, {4, UINT32_MAX, 0}
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
        assert(command(c, 20, bad[i][0], bad[i][1], bad[i][2]) == UINT32_MAX);
    expect_state(c, 3, 0x11);
    /* A declined pause cannot interrupt the active track. */
    uint32_t id = drive(c, 0, 34, PARAMS);
    assert(id && drive(c, 0, 22, 0) == 0);
    assert(drive(c, 1, id, STATUS) == 2);
    expect_state(c, 3, 0x11);
    kr_cycles += SECOND / 2;
    assert(drive(c, 4, STATUS, 0) == 0 && kr_read32(c, STATUS) == 1);
    expect_state(c, 1, 0x13);
    assert(command(c, 20, 4, 4, 0) == 2);
    assert(command(c, 33, 0, 0, 0) == 2);
    expect_state(c, 1, 0);
}

static uint32_t start_pending(kr_ctx *c) {
    kr_write32(c, PARAMS, 4);
    kr_write32(c, PARAMS + 4, 4);
    kr_write32(c, PARAMS + 8, 0);
    uint32_t id = drive(c, 0, 20, PARAMS);
    assert(id);
    return id;
}

static void test_reopen(kr_ctx *c) {
    const char *bad[] = {"empty", "duplicate", "overlap", "crossing", "empty_track",
                         "large", "overflow", "invalid", "extra", "high_number",
                         "bad_path", "missing_file"};
    uint32_t id = start_pending(c);
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) assert(!kr_disc_open(bad[i]));
    assert(drive(c, 1, id, STATUS) == 2);
    expect_state(c, 3, 0x11);
    id = start_pending(c);
    assert(kr_disc_open("second"));
    assert(!drive(c, 1, id, STATUS));
    expect_state(c, 1, 0);
    assert(command(c, 20, 4, 4, 0) == UINT32_MAX);
    assert(command(c, 20, 7, 7, 0) == 2);
    assert(command(c, 17, 150, 1, Q) == 2);
    assert(kr_read32(c, Q) == 0x5A5A5A5A);
    assert(kr_disc_open("."));
    expect_state(c, 1, 0);
}

static void test_reset_and_long_intervals(kr_ctx *c) {
    const uint32_t reset[] = {3, 9};
    for (unsigned i = 0; i < 2; i++) {
        uint32_t id = start_pending(c);
        assert(drive(c, reset[i], 0, 0) == 0);
        assert(!drive(c, 1, id, STATUS));
        expect_state(c, 1, 0);
    }
    const uint32_t clear[] = {24, 27};
    for (unsigned i = 0; i < 2; i++) {
        assert(command(c, 20, 4, 4, 0) == 2);
        assert(command(c, clear[i], 0, 0, 0) == 2);
        expect_state(c, 1, 0);
    }
    assert(command(c, 20, 4, 4, 14) == 2);
    kr_cycles += 15 * SECOND;
    expect_state(c, 1, 0x13);
    assert(command(c, 20, 4, 4, 15) == 2);
    kr_cycles = UINT64_MAX - SECOND;
    expect_state(c, 3, 0x11);
    /* -1 (0xFFFFFFFF) is also indefinite repeat (as passed by Shinobi gdFsDaPlay). */
    kr_cycles = 0;
    assert(command(c, 20, 4, 4, UINT32_MAX) == 2);
    kr_cycles = 100 * SECOND;
    expect_state(c, 3, 0x11);
    assert(command(c, 20, 2, 3, 0) == 2);
    kr_cycles = UINT64_MAX;
    expect_state(c, 1, 0x13);
}

static void test_firmware_version(kr_ctx *c) {
    memset(kr_ram + (Q & 0xFFFFFFu), 0xA5, 32);
    assert(command(c, 40, Q, 0, 0) == 2);
    assert(strcmp((const char *)(kr_ram + (Q & 0xFFFFFFu)), "GDC Version 1.00 1998-09-25") == 0);
    assert(kr_read8(c, Q + 28) == 0xA5);
    assert(command(c, 40, 0x00100000u, 0, 0) == UINT32_MAX);
}

/* What the drive plays reaches the mixer, sample for sample. tools/test_runtime.py writes
 * track02.raw, track03.raw and music/track07.raw with the pattern below, and a track04.raw
 * of the wrong size. */
#define HEARD_MAX 100000u
static int16_t heard[2u * HEARD_MAX];
static unsigned heard_frames;

static void hear(const int16_t *frames, unsigned count, void *user) {
    (void)user;
    assert(heard_frames + count <= HEARD_MAX);
    memcpy(heard + 2u * heard_frames, frames, 4u * count);
    heard_frames += count;
}

static void listen(uint64_t cycles) {
    kr_cycles += cycles;
    kr_mixer_render(kr_audio_tick());
}

static void expect_track(unsigned at, unsigned track, unsigned frame, unsigned count) {
    assert(at + count <= heard_frames);
    for (unsigned i = 0; i < count; i++) {
        int left = (int)(((frame + i) * 37u + track * 1000u) % 30000u) - 15000;
        if (heard[2u * (at + i)] != left || heard[2u * (at + i) + 1u] != -left - 1) {
            fprintf(stderr, "frame %u: heard %d %d, expected track %u frame %u (%d %d)\n", at + i,
                    heard[2u * (at + i)], heard[2u * (at + i) + 1u], track, frame + i, left, -left - 1);
            assert(0);
        }
    }
}

static void expect_silence(unsigned at, unsigned count) {
    assert(at + count <= heard_frames);
    for (unsigned i = 2u * at; i < 2u * (at + count); i++) assert(heard[i] == 0);
}

static void start_listening(void) {
    static uint8_t memory[16];
    kr_cycles = 0;
    kr_mixer_reset(memory, sizeof memory);
    kr_mixer_set_sink(hear, NULL);
    kr_mixer_cd_send(15, 15);
    heard_frames = 0;
}

static void test_samples(kr_ctx *c) {
    /* Tracks 2 and 3 are one second together. Pause after a quarter of it. */
    /* Nothing asks for a mix between the commands: each one mixes what came before it. */
    start_listening();
    kr_cycles += SECOND / 100;                      /* 441 frames before the drive plays */
    assert(command(c, 20, 2, 3, 0) == 2);
    kr_cycles += SECOND / 4;                        /* 11,025 frames */
    assert(command(c, 22, 0, 0, 0) == 2);
    kr_cycles += SECOND;
    assert(command(c, 23, 0, 0, 0) == 2);
    listen(SECOND);
    assert(heard_frames == 441u + 11025u + 44100u + 44100u);
    expect_silence(0, 441);
    expect_track(441, 2, 0, 588);
    expect_track(441 + 588, 3, 0, 11025 - 588);
    expect_silence(441 + 11025, 44100);
    expect_track(441 + 11025 + 44100, 3, 11025 - 588, 44100 - 11025);
    expect_silence(441 + 11025 + 44100 + 33075, 11025);
    expect_state(c, 1, 0x13);

    /* Two repeats are three passes; fifteen never stop. */
    start_listening();
    assert(command(c, 20, 2, 2, 2) == 2);
    listen(SECOND / 10);
    assert(heard_frames == 4410);
    for (unsigned pass = 0; pass < 3; pass++) expect_track(588 * pass, 2, 0, 588);
    expect_silence(3 * 588, 4410 - 3 * 588);
    start_listening();
    assert(command(c, 20, 2, 2, 15) == 2);
    listen(SECOND / 10);
    for (unsigned pass = 0; pass < 7; pass++) expect_track(588 * pass, 2, 0, 588);
    expect_track(7 * 588, 2, 0, 4410 - 7 * 588);

    /* A stop cuts it off where it is; a track whose file is the wrong size is silent. */
    kr_cycles += SECOND / 100;
    assert(command(c, 33, 0, 0, 0) == 2);
    listen(SECOND / 100);
    expect_track(4410, 2, 294, 294);                /* 4410 frames are seven and a half passes */
    expect_track(4704, 2, 0, 147);
    expect_silence(4851, 441);
    start_listening();
    assert(command(c, 20, 4, 4, 0) == 2);
    listen(SECOND / 10);
    expect_silence(0, 4410);
    expect_state(c, 3, 0x11);

    /* The files can live somewhere other than beside disc.toc. */
    kr_disc_cdda("music");
    assert(kr_disc_open("second"));
    start_listening();
    assert(command(c, 20, 7, 7, 0) == 2);
    listen(SECOND / 2);
    expect_track(0, 7, 0, 22050);
    kr_disc_cdda(NULL);
    assert(kr_disc_open("second"));                 /* no files beside this one's disc.toc */
    start_listening();
    assert(command(c, 20, 7, 7, 0) == 2);
    listen(SECOND / 10);
    expect_silence(0, 4410);

    kr_mixer_set_sink(NULL, NULL);
    kr_cycles = 0;
    assert(kr_disc_open("."));
}

int main(void) {
    kr_ctx c = {0};
    kr_runtime_init();
    assert(kr_disc_open("."));
    test_samples(&c);
    test_clock(&c);
    test_rejections(&c);
    test_reopen(&c);
    test_reset_and_long_intervals(&c);
    test_firmware_version(&c);
    puts("CDDA transport tests passed");
    return 0;
}
