/* Loads and stores by every address the console has for its memories, as generated code makes
 * them (KR_TEST_GENERATED: main RAM's cached addresses by one comparison, the rest in the slow
 * path; KR_TEST_NEAR: the cache's RAM and the store queues before it) and as other code does.
 * All have to reach the same bytes and mark the same pages.
 * No disc or firmware needed.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#if defined(KR_TEST_GENERATED) || defined(KR_TEST_NEAR)
#define KR_GENERATED_CODE 1
#endif
#include "kr/kr.h"
#ifdef KR_TEST_NEAR                      /* and as functions that work in the cache's RAM do */
#define kr_read32 kr_read32_near
#define kr_write32 kr_write32_near
#define kr_load_pair kr_load_pair_near
#define kr_store_pair kr_store_pair_near
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

void kr_runtime_init(void);
uint8_t *kr_vram_ptr(void);

static void one(kr_ctx *c) { c->r[0] += 1u; }
static void two(kr_ctx *c) { c->r[0] += 100u; }
/* The first two share a place in what kr_core.c keeps of the functions it found last. */
const kr_fn_entry kr_fn_table[] = {{0x8C010000u, one}, {0x8C010802u, two}, {0x8C011002u, one}, {0x8C012000u, two}};
const kr_fn_entry kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 4, kr_continuation_count = 0;

/* Main RAM is area 3, 16 MB four times over, through P0 (four times), P1, P2 and P3. */
static const uint32_t areas[] = {0x0C000000u, 0x2C000000u, 0x4C000000u, 0x6C000000u, 0x8C000000u, 0xAC000000u, 0xCC000000u};

static void test_ram(kr_ctx *c) {
    static const uint32_t places[] = {0, 0x1000u, 0x7FFFF8u, 0xFFFFF8u};
    uint32_t n = 0x01020304u;
    for (unsigned i = 0; i < sizeof areas / sizeof *areas; i++)
        for (uint32_t mirror = 0; mirror < 4u; mirror++)
            for (unsigned k = 0; k < sizeof places / sizeof *places; k++) {
                uint32_t a = areas[i] + (mirror << 24) + places[k], p1 = 0x8C000000u + places[k];
                uint8_t *at = kr_ram + places[k], *page = &kr_ram_pages[places[k] >> 12];
                n = n * 0x01000193u + 1u;
                *page = 0;
                kr_write32(c, a, n);
                assert(*page && !memcmp(at, &n, 4) && kr_read32(c, a) == n && kr_read32(c, p1) == n);
                *page = 0;
                kr_write16(c, a + 2u, 0xBEEFu);
                assert(*page && kr_read16(c, a + 2u) == 0xBEEFu && kr_read32(c, p1) == (0xBEEF0000u | (n & 0xFFFFu)));
                *page = 0;
                kr_write8(c, a + 1u, 0x5Au);
                assert(*page && kr_read8(c, a + 1u) == 0x5Au && at[1] == 0x5Au && at[0] == (uint8_t)n);
                c->fr[2] = ~n;
                c->fr[3] = n ^ 0xFFu;
                *page = 0;
                kr_store_pair(c, 2, a);
                kr_load_pair(c, 4, p1);
                assert(*page && c->fr[4] == ~n && c->fr[5] == (n ^ 0xFFu));
                kr_load_pair(c, 6, a);
                assert(c->fr[6] == ~n && c->fr[7] == (n ^ 0xFFu));
            }
}

/* What only looks like main RAM: beside it, and in the store queues' and on-chip areas. */
static void test_not_ram(kr_ctx *c) {
    memset(kr_ram, 0x11, 64);
    memset(kr_ram + (16u << 20) - 64u, 0x11, 64);
    memset(kr_ram_pages, 0, sizeof kr_ram_pages);
    static const uint32_t beside[] = {0x8BFFFFFCu, 0x90000000u, 0xEC000000u, 0xFC000000u, 0x0BFFFFFCu, 0x10000000u, 0x7C000000u};
    for (unsigned i = 0; i < sizeof beside / sizeof *beside; i++) {
        kr_write32(c, beside[i], 0xFFFFFFFFu);
        kr_write16(c, beside[i], 0xFFFFu);
        kr_write8(c, beside[i], 0xFFu);
    }
    for (unsigned i = 0; i < 64u; i++) assert(kr_ram[i] == 0x11 && kr_ram[(16u << 20) - 1u - i] == 0x11);
    for (unsigned i = 0; i < sizeof kr_ram_pages; i++) assert(!kr_ram_pages[i]);
}

static void test_others(kr_ctx *c) {
    /* Video memory by its 32-bit path and, word by word from alternate banks, its 64-bit one. */
    kr_write32(c, 0xA5000040u, 0x11112222u);
    kr_write32(c, 0xA5400040u, 0x33334444u);
    assert(kr_read32(c, 0xA4000080u) == 0x11112222u && kr_read32(c, 0xA4000084u) == 0x33334444u);
    kr_write16(c, 0xA4000082u, 0x5555u);
    assert(kr_read32(c, 0xA5000040u) == 0x55552222u && kr_read8(c, 0xA5000043u) == 0x55u);
    uint32_t word;
    memcpy(&word, kr_vram_ptr() + 0x40u, 4);
    assert(word == 0x55552222u);
    /* The store queues, and one of them sent to main RAM, which has to be marked. */
    for (uint32_t i = 0; i < 16u; i++) kr_write32(c, 0xE0000000u + 4u * i, 0xC0DE0000u + i);
    assert(c->sq[0] == 0xC0DE0000u && c->sq[15] == 0xC0DE000Fu && kr_read32(c, 0xE3FFFFE4u) == 0xC0DE0009u);
    kr_write32(c, 0xFF000038u, 0x0Cu);              /* QACR0: area 3 */
    memset(kr_ram_pages, 0, sizeof kr_ram_pages);
    kr_pref(c, 0xE0123440u);
    assert(kr_ram_pages[0x123] && kr_read32(c, 0x8C123440u) == 0xC0DE0000u && kr_read32(c, 0x8C12345Cu) == 0xC0DE0007u);
    /* On-chip registers and sound memory. */
    kr_write16(c, 0xFF800004u, 0x1234u);
    assert(kr_read16(c, 0xFF800004u) == 0x1234u);
    kr_write32(c, 0xA0810000u, 0x0BADF00Du);
    assert(kr_read32(c, 0xA0810000u) == 0x0BADF00Du && kr_read8(c, 0x80810001u) == 0xF0u);
}

/* Calls through a pointer: what was found last is kept, and an address that shares its place
 * with another has to find its own function all the same, however often they take turns. */
static void test_calls(kr_ctx *c) {
    static const struct { uint32_t to, adds; } calls[] = {
        {0x8C010000u, 1}, {0x8C010802u, 100}, {0x8C010000u, 1}, {0xAC010802u, 100}, {0x0C012000u, 100},
        {0x8C011002u, 1}, {0x8C012000u, 100}, {0x8C010000u, 1}, {0x8C011002u, 1}};
    for (unsigned round = 0; round < 3u; round++)
        for (unsigned i = 0; i < sizeof calls / sizeof *calls; i++) {
            uint32_t before = c->r[0];
            kr_call(c, calls[i].to);
            assert(c->r[0] == before + calls[i].adds);
        }
}

int main(void) {
    kr_ctx c = {0};
    kr_runtime_init();
    test_ram(&c);
    test_not_ram(&c);
    test_others(&c);
    test_calls(&c);
#if defined(KR_TEST_NEAR)
    puts("Memory tests passed, as generated code that works in the cache's RAM reaches it");
#elif defined(KR_TEST_GENERATED)
    puts("Memory tests passed, as generated code reaches it");
#else
    puts("Memory tests passed");
#endif
    return 0;
}
