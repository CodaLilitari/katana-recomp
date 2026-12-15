/* The front end's view of video memory the game reads back (kr_host_watch_vram, frame_read).
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr_host.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

void kr_runtime_init(void);
uint8_t *kr_vram_ptr(void);
uint32_t kr_vram64_to_32(uint32_t off);

const kr_fn_entry kr_fn_table[] = {{0, 0}}, kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 0, kr_continuation_count = 0;

static struct { uint32_t lo, hi; } calls[8];
static unsigned call_count;

/* What a front end does: write the frame it drew into the range, here a pattern. */
static void frame_read(uint32_t lo, uint32_t hi) {
    assert(call_count < 8);
    calls[call_count].lo = lo;
    calls[call_count].hi = hi;
    call_count++;
    for (uint32_t o = lo; o < hi; o++) kr_vram_ptr()[o] = (uint8_t)(o * 7u + 1u);
}

static const kr_host host = {.frame_read = frame_read};

static int called(uint32_t lo, uint32_t hi) {
    for (unsigned i = 0; i < call_count; i++)
        if (calls[i].lo == lo && calls[i].hi == hi) return 1;
    return 0;
}

static void test_read_back(kr_ctx *c) {
    call_count = 0;
    kr_host_watch_vram(0x16A000u, 0x16A000u + 640u * 480u * 2u);
    assert(kr_read32(c, 0xA5100000u) == 0 && call_count == 0);           /* elsewhere: nothing */
    assert(kr_read32(c, 0xA5169FFCu) == 0 && call_count == 0);           /* the word before */
    uint32_t want = 0;
    for (unsigned k = 0; k < 4; k++) want |= (uint32_t)(uint8_t)((0x16A000u + k) * 7u + 1u) << (8 * k);
    assert(kr_read32(c, 0xA516A000u) == want && call_count == 1);        /* written before it is read */
    assert(called(0x16A000u, 0x16A000u + 640u * 480u * 2u));
    assert(kr_read16(c, 0xA516A100u) != 0 && call_count == 1);           /* once, until named again */
    /* The cached and uncached mirrors and the 8- and 16-bit reads all count. */
    kr_host_watch_vram(0x200000u, 0x200100u);
    assert(kr_read8(c, 0x852000FFu) == (uint8_t)(0x2000FFu * 7u + 1u) && call_count == 2);
    kr_host_watch_vram(0x200000u, 0x200100u);
    kr_read16(c, 0xA51FFFFEu);
    assert(call_count == 2);
    kr_read16(c, 0xA5200000u);
    assert(call_count == 3);
    /* The 64-bit path is the same memory seen another way. */
    kr_host_watch_vram(kr_vram64_to_32(0x300004u), kr_vram64_to_32(0x300004u) + 4u);
    kr_read32(c, 0xA4300000u);
    assert(call_count == 3);
    kr_read32(c, 0xA4300004u);
    assert(call_count == 4);
}

static void test_ranges(kr_ctx *c) {
    call_count = 0;
    /* A range overlapping one already named replaces it. */
    kr_host_watch_vram(0x10000u, 0x20000u);
    kr_host_watch_vram(0x18000u, 0x28000u);
    kr_read32(c, 0xA5010000u);
    assert(call_count == 0);
    kr_read32(c, 0xA5018000u);
    assert(call_count == 1 && called(0x18000u, 0x28000u));
    /* At most four: a fifth pushes out the oldest. */
    for (uint32_t i = 0; i < 5; i++) kr_host_watch_vram(0x400000u + i * 0x1000u, 0x400800u + i * 0x1000u);
    kr_read32(c, 0xA5400000u);
    assert(call_count == 1);
    for (uint32_t i = 1; i < 5; i++) kr_read32(c, 0xA5400000u + i * 0x1000u);
    assert(call_count == 5);
    /* A read across two adjacent ranges calls for both. */
    kr_host_watch_vram(0x500000u, 0x500002u);
    kr_host_watch_vram(0x500002u, 0x500004u);
    kr_read32(c, 0xA5500000u);
    assert(call_count == 7 && called(0x500000u, 0x500002u) && called(0x500002u, 0x500004u));
    kr_host_watch_vram(0x600000u, 0x600000u);                            /* empty: ignored */
    kr_read32(c, 0xA5600000u);
    assert(call_count == 7);
    /* Writes are not reads. */
    kr_host_watch_vram(0x700000u, 0x700010u);
    kr_write32(c, 0xA5700000u, 0x12345678u);
    assert(call_count == 7 && kr_read32(c, 0xA5700004u) && call_count == 8);
}

static void test_without_a_front_end(kr_ctx *c) {
    kr_host_attach(NULL);
    call_count = 0;
    kr_host_watch_vram(0x100000u, 0x100010u);
    memset(kr_vram_ptr() + 0x100000u, 0x5A, 16);
    assert(kr_read32(c, 0xA5100000u) == 0x5A5A5A5Au && call_count == 0);   /* the memory as it is */
}

int main(void) {
    static kr_ctx ctx;
    kr_runtime_init();
    kr_host_attach(&host);
    test_read_back(&ctx);
    test_ranges(&ctx);
    test_without_a_front_end(&ctx);
    puts("Frame read-back tests passed");
    return 0;
}
