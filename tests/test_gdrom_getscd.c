/* Focused GD-ROM CMD_GETSCD tests; link with runtime/src/kr_disc.c. */
#include "kr/kr.h"

#include <assert.h>
#include <stdio.h>

/* The core's dirty-page marks (kr.h), which this test does not link. */
uint8_t kr_ram_pages[4096];
void kr_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_vram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_sound_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }

int kr_gdrom_call(kr_ctx *c);

enum { CMD_GETSCD = 34, COMPLETED = 2, FAILED = -1 };
enum { PARAMS = 0x0C001000u, BUF = 0x0C002000u, STATUS = 0x0C003000u };

/* Synthetic guest RAM; unused non-RAM accesses are stubbed for linking. */
static uint8_t ram[16u << 20];
uint8_t *kr_ram = ram;
uint64_t kr_cycles;

uint8_t kr_read8_slow(kr_ctx *c, uint32_t a) {
    (void)c; (void)a; assert(0 && "unexpected slow read8"); return 0;
}
uint16_t kr_read16_slow(kr_ctx *c, uint32_t a) {
    (void)c; (void)a; assert(0 && "unexpected slow read16"); return 0;
}
uint32_t kr_read32_slow(kr_ctx *c, uint32_t a) {
    (void)c; (void)a; assert(0 && "unexpected slow read32"); return 0;
}
void kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v) {
    (void)c; (void)a; (void)v; assert(0 && "unexpected slow write8");
}
void kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v) {
    (void)c; (void)a; (void)v; assert(0 && "unexpected slow write16");
}
void kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v) {
    (void)c; (void)a; (void)v; assert(0 && "unexpected slow write32");
}

static void fill_buffer(kr_ctx *c) {
    for (uint32_t i = 0; i < 32; i++) kr_write8(c, BUF + i, 0xA5u);
}

static int32_t send_getscd(kr_ctx *c, uint32_t selector, uint32_t length, uint32_t buf) {
    memset(c, 0, sizeof *c);
    kr_write32(c, PARAMS + 0, selector);
    kr_write32(c, PARAMS + 4, length);
    kr_write32(c, PARAMS + 8, buf);
    kr_write32(c, PARAMS + 12, 0);
    for (uint32_t i = 0; i < 4; i++) kr_write32(c, STATUS + 4 * i, 0xFFFFFFFFu);

    c->r[4] = CMD_GETSCD;
    c->r[5] = PARAMS;
    c->r[6] = 0;
    c->r[7] = 0;                            /* send command */
    assert(kr_gdrom_call(c) == 1);
    uint32_t id = c->r[0];
    assert(id != 0);

    c->r[4] = id;
    c->r[5] = STATUS;
    c->r[7] = 1;                            /* check command */
    assert(kr_gdrom_call(c) == 1);
    return (int32_t)c->r[0];
}

static void assert_status_zero(kr_ctx *c) {
    for (uint32_t i = 0; i < 4; i++) assert(kr_read32(c, STATUS + 4 * i) == 0);
}

static void assert_buffer_unchanged(kr_ctx *c, uint32_t first) {
    for (uint32_t i = first; i < 32; i++) assert(kr_read8(c, BUF + i) == 0xA5u);
}

static void test_selector1_zeroes_exactly_14_bytes(kr_ctx *c) {
    fill_buffer(c);
    assert(send_getscd(c, 1, 32, BUF) == COMPLETED);
    for (uint32_t i = 0; i < 14; i++) assert(kr_read8(c, BUF + i) == 0);
    assert(kr_read8(c, BUF + 14) == 0xA5u);
    assert_buffer_unchanged(c, 14);
    assert_status_zero(c);
}

static void test_selector0_is_rejected(kr_ctx *c) {
    fill_buffer(c);
    assert(send_getscd(c, 0, 32, BUF) == FAILED);
    assert_buffer_unchanged(c, 0);
    assert_status_zero(c);
}

static void test_short_buffer_is_rejected(kr_ctx *c) {
    fill_buffer(c);
    assert(send_getscd(c, 1, 13, BUF) == FAILED);
    assert_buffer_unchanged(c, 0);
    assert_status_zero(c);
}

static uint32_t drive(kr_ctx *c, uint32_t call, uint32_t r4, uint32_t r5) {
    c->r[4] = r4;
    c->r[5] = r5;
    c->r[6] = 0;
    c->r[7] = call;
    assert(kr_gdrom_call(c) == 1);
    return c->r[0];
}

static void test_request_ownership(kr_ctx *c) {
    fill_buffer(c);
    kr_write32(c, PARAMS, 1);
    kr_write32(c, PARAMS + 4, 14);
    kr_write32(c, PARAMS + 8, BUF);
    uint32_t first = drive(c, 0, 24, 0);   /* init command */
    assert(first);
    assert(drive(c, 2, 0, 0) == 0);        /* server tick does not collect it */
    assert(drive(c, 1, 0, STATUS) == 0);
    assert(drive(c, 1, first + 1, STATUS) == 0);
    assert(drive(c, 8, first + 1, 0) != 0);
    for (int i = 0; i < 32; i++) assert(drive(c, 0, CMD_GETSCD, PARAMS) == 0);
    assert_buffer_unchanged(c, 0);
    assert(drive(c, 1, first, STATUS) == COMPLETED);
    kr_write32(c, STATUS, 0x12345678u);
    assert(drive(c, 1, first, STATUS) == 0);
    assert(kr_read32(c, STATUS) == 0x12345678u);
    uint32_t next = drive(c, 0, CMD_GETSCD, PARAMS);
    assert(next && next != first);
    assert(drive(c, 1, next, 0) == COMPLETED);
    assert(kr_read32(c, BUF) == 0);

    const unsigned release[] = {3, 8, 9};  /* initialise, abort, reset */
    for (unsigned n = 0; n < 3; n++) {
        uint32_t id = drive(c, 0, 24, 0);
        assert(id);
        assert(drive(c, release[n], id, 0) == 0);
        assert(drive(c, 1, id, STATUS) == 0);
    }
}

int main(void) {
    kr_ctx c = {0};
    test_request_ownership(&c);
    test_selector1_zeroes_exactly_14_bytes(&c);
    test_selector0_is_rejected(&c);
    test_short_buffer_is_rejected(&c);
    /* The final 14 bytes fit exactly. A reply must not wrap or touch MMIO. */
    uint32_t last = 0xACFFFFF2u;
    memset(ram + sizeof ram - 14, 0xA5, 14);
    assert(send_getscd(&c, 1, 14, last + 1) == FAILED);
    assert(send_getscd(&c, 1, 14, 0xA05F6900u) == FAILED);
    for (unsigned i = 0; i < 14; i++) assert(kr_read8(&c, last + i) == 0xA5);
    assert(send_getscd(&c, 1, 14, last) == COMPLETED);
    for (unsigned i = 0; i < 14; i++) assert(kr_read8(&c, last + i) == 0);
    puts("GD-ROM GETSCD tests passed");
    return 0;
}
