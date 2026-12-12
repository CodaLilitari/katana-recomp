/* Timed drive status against a synthetic disc.toc from tools/test_runtime.py.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#include <assert.h>
#include <stdio.h>

void kr_runtime_init(void);
int kr_disc_open(const char *dir);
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
    assert(command(c, 20, 2, 3, 0) == 2);
    kr_cycles = UINT64_MAX;
    expect_state(c, 1, 0x13);
}

int main(void) {
    kr_ctx c = {0};
    kr_runtime_init();
    assert(kr_disc_open("."));
    test_clock(&c);
    test_rejections(&c);
    test_reopen(&c);
    test_reset_and_long_intervals(&c);
    puts("CDDA transport tests passed");
    return 0;
}
