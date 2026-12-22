/* SH7750 operand cache RAM-mode data accesses. No disc or firmware needed.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#if defined(KR_TEST_GENERATED) || defined(KR_TEST_NEAR)      /* built again as generated code reaches memory */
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

void kr_runtime_init(void);

const kr_fn_entry kr_fn_table[] = {{0, 0}}, kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 0, kr_continuation_count = 0;

#define CCR  0xFF00001Cu
#define OCE  0x01u
#define ORA  0x20u
#define OIX  0x80u
#define BASE 0x7C000000u

static void test_disabled(kr_ctx *c) {
    const uint32_t modes[] = {0, OCE, ORA, OCE | OIX};
    for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        kr_write32(c, CCR, modes[i]);
        kr_write32(c, BASE, 0xAAAAAAAAu);
        assert(kr_read32(c, BASE) == 0);
    }
}

static void test_normal(kr_ctx *c) {
    kr_write32(c, CCR, OCE | ORA);
    assert(kr_read32(c, BASE) == 0);
    kr_write32(c, BASE + 0x1000, 0x12345678u);
    kr_write32(c, BASE + 0x2000, 0x89ABCDEFu);
    assert(kr_read32(c, BASE) == 0x12345678u);
    assert(kr_read32(c, BASE + 0x4000) == 0x12345678u);
    assert(kr_read32(c, BASE + 0x3000) == 0x89ABCDEFu);
    assert(kr_read32(c, BASE + 0x02006000) == 0x89ABCDEFu);

    kr_write8(c, BASE + 0x1FFF, 0x12);
    kr_write16(c, BASE + 0x2FFE, 0xABCD);
    assert(kr_read8(c, BASE + 0xFFF) == 0x12);
    assert(kr_read16(c, 0x7FFFFFFEu) == 0xABCD);
    kr_write32(c, 0x7FFFFFFEu, 0);  /* invalid, crosses a bank boundary */
    assert(kr_read16(c, BASE + 0x2FFE) == 0xABCD);

    /* Paired floating-point moves split into two longword transfers. */
    c->fr[4] = 0x01020304u;
    c->fr[5] = 0x40400000u;
    kr_store_pair(c, 4, BASE + 0x2FF8);
    kr_load_pair(c, 6, BASE + 0x3FF8);
    assert(c->fr[6] == c->fr[4] && c->fr[7] == c->fr[5]);
    /* The lower-numbered register goes with the lower address (SH7750 hardware manual,
     * 6.6.2: a pair of singles, not a little-endian double). A round trip alone cannot
     * tell the two orders apart; loading a matrix for FTRV can. */
    assert(kr_read32(c, BASE + 0x2FF8) == 0x01020304u);
    assert(kr_read32(c, BASE + 0x2FFC) == 0x40400000u);
    kr_write32(c, BASE + 0x2FF0, 0x11111111u);
    kr_write32(c, BASE + 0x2FF4, 0x22222222u);
    kr_load_pair(c, 9, BASE + 0x2FF0);            /* XD8: the other bank */
    assert(c->xf[8] == 0x11111111u && c->xf[9] == 0x22222222u);

    /* A physical low-bit match in another virtual area is not RAM mode. */
    kr_write32(c, 0x1C000000u, 1);
    assert(kr_read32(c, BASE) == 0x12345678u);
}

static void test_index_mode(kr_ctx *c) {
    kr_write32(c, CCR, OCE | ORA | OIX);
    kr_write32(c, BASE + 0x2000, 1);
    kr_write32(c, 0x7E000000u, 2);
    assert(kr_read32(c, BASE) == 1);
    assert(kr_read32(c, 0x7DFFF000u) == 1);
    assert(kr_read32(c, 0x7E002000u) == 2);
    assert(kr_read32(c, 0x7FFFF000u) == 2);
}

int main(void) {
    kr_ctx c = {0};
    kr_runtime_init();
    test_disabled(&c);
    test_normal(&c);
    test_index_mode(&c);
    puts("Operand cache RAM tests passed");
    return 0;
}
