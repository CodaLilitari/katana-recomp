/* Focused RTC device tests; link with kr_dev.c, kr_maple.c and kr_aica.c. */
#include "kr/kr.h"

#include <assert.h>
#include <stdio.h>

/* The core's dirty-page marks (kr.h), which this test does not link. */
uint8_t kr_ram_pages[4096];
void kr_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_vram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_sound_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }

int kr_dev_read(kr_ctx *c, uint32_t a, uint32_t size, uint32_t *v);

/* Unused device dependencies, stubbed so kr_dev.c links without the full runtime. */
static uint8_t p4[16u << 20];
static uint32_t holly[0x1000];
static uint8_t vram[8u << 20];

uint8_t *kr_p4_ptr(uint32_t a) { return p4 + (a & 0x00FFFFFFu); }
uint32_t *kr_holly_ptr(uint32_t phys) { return &holly[(phys - 0x005F6800u) >> 2]; }
uint8_t *kr_vram_ptr(void) { return vram; }
uint32_t kr_vram64_to_32(uint32_t off) { return off; }
uint8_t *kr_ram;
int kr_port_off;
uint32_t kr_get_sr(const kr_ctx *c) {
    return c->sr | c->t | (c->s << 1) | (c->m << 9) | (c->q << 8);
}
void kr_set_sr(kr_ctx *c, uint32_t v) { c->sr = v; }
void kr_call(kr_ctx *c, uint32_t target) { (void)c; (void)target; }
uint32_t kr_read32_slow(kr_ctx *c, uint32_t a) { (void)c; (void)a; return 0; }
void kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v) { (void)c; (void)a; (void)v; }

static uint16_t rtc_half(kr_ctx *c, uint32_t a) {
    uint32_t v = 0xFFFFFFFFu;
    assert(kr_dev_read(c, a, 2, &v) == 1);
    assert(v <= 0xFFFFu);
    return (uint16_t)v;
}

static uint32_t rtc_seconds(kr_ctx *c) {
    return (uint32_t)rtc_half(c, 0xA0710000u) << 16 | rtc_half(c, 0xA0710004u);
}

static void test_fixed_epoch_and_mirrors(kr_ctx *c) {
    kr_cycles = 0;
    assert(rtc_half(c, 0x00710000u) == 0x5E0Bu);
    assert(rtc_half(c, 0x00710004u) == 0xE100u);
    assert(rtc_seconds(c) == 0x5E0BE100u);   /* 2000-01-01 00:00:00 UTC */
    assert(rtc_half(c, 0x80710000u) == rtc_half(c, 0xA0710000u));
}

static void test_virtual_time(kr_ctx *c) {
    kr_cycles = 100000000ull;                /* half a second: no increment yet */
    assert(rtc_seconds(c) == 0x5E0BE100u);
    kr_cycles = 200000000ull;
    assert(rtc_seconds(c) == 0x5E0BE101u);
    kr_cycles = 0;
    assert(rtc_seconds(c) == 0x5E0BE100u);   /* same virtual time, same result */
}

static void test_low_half_carry(kr_ctx *c) {
    kr_cycles = 7935ull * 200000000ull;
    assert(rtc_seconds(c) == 0x5E0BFFFFu);
    kr_cycles = 7936ull * 200000000ull;
    assert(rtc_seconds(c) == 0x5E0C0000u);
}

static void test_word_reads_and_other_widths(kr_ctx *c) {
    uint32_t v = 0x12345678u;
    kr_cycles = 0;
    assert(kr_dev_read(c, 0xA0710000u, 4, &v) == 1);
    assert(v == 0x5E0Bu);
    assert(kr_dev_read(c, 0xA0710004u, 4, &v) == 1);
    assert(v == 0xE100u);
    v = 0x12345678u;
    assert(kr_dev_read(c, 0xA0710000u, 1, &v) == 0);
    assert(v == 0x12345678u);
}

int main(void) {
    kr_ctx c = {0};
    test_fixed_epoch_and_mirrors(&c);
    test_virtual_time(&c);
    test_low_half_carry(&c);
    test_word_reads_and_other_widths(&c);
    puts("RTC device tests passed");
    return 0;
}
