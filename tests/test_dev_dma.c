/* Channel-2 DMA, YUV port and Maple descriptor list tests using the runtime's real memory
 * mappings.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr/kr_maple.h"
#include "kr/kr_texture.h"
#include "kr_host.h"

#include <assert.h>
#include <stdio.h>

void kr_runtime_init(void);
uint8_t *kr_vram_ptr(void);
void kr_ta_write(kr_ctx *c, uint32_t phys, const uint32_t data[8]);

const kr_fn_entry kr_fn_table[] = {{0, 0}}, kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 0, kr_continuation_count = 0;

#define SB_C2DSTAT   0x005F6800u
#define SB_C2DLEN    0x005F6804u
#define SB_C2DST     0x005F6808u
#define SB_ISTNRM    0x005F6900u
#define SB_MDSTAR    0x005F6C04u
#define SB_MDEN      0x005F6C14u
#define SB_MDST      0x005F6C18u
#define IST_MAPLE    (1u << 12)
#define DMAC_SAR2    0xFFA00020u
#define DMAC_DMATCR2 0xFFA00028u
#define DMAC_CHCR2   0xFFA0002Cu
#define IST_YUV      (1u << 6)
#define IST_CH2_DMA  (1u << 19)
#define YUV_BASE     0x005F8148u
#define YUV_CTRL     0x005F814Cu
#define YUV_COUNT    0x005F8150u
#define FIFO         0x10800000u
#define SRC          0x8C000000u
#define TEX          0xA4400000u

static void dma(kr_ctx *c, uint32_t src, uint32_t dst, uint32_t len, int completed) {
    kr_write32(c, SB_ISTNRM, 0xFFFFFFFFu);
    kr_write32(c, SB_C2DSTAT, dst);
    kr_write32(c, SB_C2DLEN, len);
    kr_write32(c, DMAC_SAR2, src);
    kr_write32(c, DMAC_DMATCR2, len / 32);
    kr_write32(c, DMAC_CHCR2, 0);
    kr_write32(c, SB_C2DST, 1);
    assert(kr_read32(c, SB_C2DST) == 0);
    assert(kr_read32(c, SB_C2DLEN) == 0);
    assert(kr_read32(c, DMAC_SAR2) == src + len);
    assert(kr_read32(c, DMAC_DMATCR2) == 0);
    assert((kr_read32(c, DMAC_CHCR2) & 2u) != 0);
    assert(kr_read32(c, SB_ISTNRM) == (IST_CH2_DMA | (completed ? IST_YUV : 0)));
}

static void test_invalid_length(kr_ctx *c) {
    const uint32_t invalid[] = {0, 1, 31, 33, 0x01000020, 0xFFFFFFE0, UINT32_MAX};
    for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        kr_write32(c, SB_ISTNRM, UINT32_MAX);
        kr_write32(c, SB_C2DSTAT, FIFO);
        kr_write32(c, SB_C2DLEN, invalid[i]);
        kr_write32(c, DMAC_SAR2, SRC);
        kr_write32(c, DMAC_CHCR2, 0);
        kr_write32(c, SB_C2DST, 1);
        assert(kr_read32(c, SB_C2DST) == 0);
        assert(kr_read32(c, DMAC_SAR2) == SRC);
        assert(kr_read32(c, SB_C2DLEN) == invalid[i]);
        assert(!(kr_read32(c, DMAC_CHCR2) & 2u));
        assert(!kr_read32(c, SB_ISTNRM));
    }
}

static void test_split_420(kr_ctx *c) {
    /* Two blocks per row and two rows. Six distinct 8x8 input planes. */
    kr_write32(c, YUV_BASE, 0x400000u);
    kr_write32(c, YUV_CTRL, 0x101u);
    for (unsigned i = 0; i < 384; i++) kr_ram[i] = (uint8_t)i;
    dma(c, SRC, FIFO, 32, 0);
    assert(kr_read32(c, YUV_COUNT) == 0);
    dma(c, SRC + 32, FIFO + 0x02000000u, 224, 0);
    assert(kr_read32(c, TEX) == 0x81408000u);
    assert(kr_read32(c, TEX + 4) == 0x83418201u);
    assert(kr_read32(c, TEX + 16) == 0xC144C004u);
    assert(kr_read32(c, TEX + 64) == 0x89408800u); /* same chroma for line 1 */
    assert(kr_read32(c, TEX + 8 * 64) == 0);
    dma(c, SRC + 256, FIFO, 128, 0);
    assert(kr_read32(c, TEX + 8 * 64) == 0x01600020u);
    assert(kr_read32(c, TEX + 15 * 64 + 28) == 0x7F7F7E3Fu);
    assert(kr_read32(c, YUV_COUNT) == 1);
    /* Read from the same physical memory via a 32-wide stride in a 64x32 U/V space.
     * First pair has U=0, V=64 and luma values 128 and 129. */
    kr_texture_source source = {.vram = kr_vram_ptr(), .vram_size = 8u << 20, .text_control = 1};
    uint32_t tcw = (3u << 27) | (3u << 25) | (0x400000u >> 3);
    uint32_t argb;
    assert(kr_texture_argb(&source, 0x1A, tcw, 0, 0, &argb) && argb == 0xFF28D800u);
    assert(kr_texture_argb(&source, 0x1A, tcw, 1, 0, &argb) && argb == 0xFF29D900u);
    assert(kr_texture_argb(&source, 0x1A, tcw, 0, 1, &argb) && argb == 0xFF30E000u);
    kr_write32(c, YUV_COUNT, 99);
    assert(kr_read32(c, YUV_COUNT) == 1);
    for (unsigned i = 1; i < 4; i++) {
        memset(kr_ram, i, 384);
        dma(c, SRC, FIFO, 384, i == 3);
        assert(kr_read32(c, YUV_COUNT) == i + 1);
    }
    assert(kr_read32(c, TEX + 32) == 0x01010101u);
    assert(kr_read32(c, TEX + 16 * 64) == 0x02020202u);
    assert(kr_read32(c, TEX + 16 * 64 + 32) == 0x03030303u);
    dma(c, SRC, FIFO, 384, 0);
    assert(kr_read32(c, TEX) == 0x03030303u);
    assert(kr_read32(c, YUV_COUNT) == 1);
}

static void test_422_tiles_and_reset(kr_ctx *c) {
    kr_write32(c, YUV_CTRL, 0x01010001u);
    kr_write32(c, YUV_BASE, 0x400000u);
    dma(c, SRC, FIFO, 32, 0);
    kr_write32(c, YUV_BASE, 0x400000u);  /* discard the partial block */
    assert(kr_read32(c, YUV_COUNT) == 0);
    for (unsigned i = 0; i < 8; i++) memset(kr_ram + i * 64, 0x10 + i, 64);
    kr_ram[8] = 0x88;
    dma(c, SRC, FIFO, 512, 0);
    assert(kr_read32(c, TEX) == 0x12111210u);
    assert(kr_read32(c, TEX + 32) == 0x12111288u);
    assert(kr_read32(c, TEX + 256) == 0x16151614u);
    assert(kr_read32(c, TEX + 508) == 0x17151714u);
    dma(c, SRC, FIFO, 512, 1);
    assert(kr_read32(c, TEX + 512) == 0x12111210u);
}

static void test_port_without_dma(kr_ctx *c) {
    uint32_t packet[8] = {0};
    kr_write32(c, SB_ISTNRM, 0xFFFFFFFFu);
    kr_write32(c, YUV_CTRL, 0);
    kr_write32(c, YUV_BASE, 0x007FFFF8u);
    for (unsigned n = 0; n < 12; n++) {
        memset(packet, 0xBB, sizeof packet);
        kr_ta_write(c, FIFO, packet);
    }
    assert(kr_read32(c, 0xA47FFFFCu) == 0xBBBBBBBBu);
    assert(kr_read32(c, 0xA4000000u) == 0xBBBBBBBBu);
    assert(kr_read32(c, SB_ISTNRM) == IST_YUV);
}

static void test_sound_response_line(kr_ctx *c) {
    const uint32_t ram = 0xA0800000u, reset = 0xA0702C00u;
    const uint32_t enable = 0xA07028B4u, pending = 0xA07028B8u, ack = 0xA07028BCu;
    const uint32_t external = 0xA05F6904u;
    c->sr = KR_SR_BL;
    kr_write32(c, reset, 1);
    assert(kr_read32(c, reset) == 1);
    kr_write32(c, ram + 0xC8, 0xB400);
    kr_write32(c, ram + 0xD0, 0xB200);
    kr_write32(c, ram + 0xE4, 0xBEC);
    kr_write32(c, ram + 0xE8, 0xC34);
    kr_write32(c, reset, 0);
    assert(kr_read32(c, ram + 0xEC) == 0x30040u);
    kr_write32(c, ram + 0xB200, 0x000C0090);
    kr_write32(c, ram + 0xB204, 0x80000);
    kr_write32(c, ram + 0xB208, 0x1000);
    kr_write32(c, ram + 0xB20C, 0x7803);
    kr_write32(c, ram + 0xB400, UINT32_MAX);
    kr_write32(c, ram + 0xB210, 0x00FF009C);
    kr_write32(c, ram + 0xB218, 1u << 12);
    kr_write32(c, ram + 0xB220, 0x000C0092);
    kr_write32(c, ram + 0xB224, 0x1000);
    kr_write32(c, ram + 0xB400, UINT32_MAX);
    kr_cycles += KR_CPU_HZ / 5;
    kr_event(c);
    assert(kr_read32(c, pending) == 0x20u && kr_read32(c, external) == 0);
    assert(kr_read32(c, ram + 0xE4) == 0xBED && kr_read8(c, ram + 0xBEC) == 12);
    kr_write32(c, enable, 0x20);
    assert(kr_read32(c, enable) == 0x20 && kr_read32(c, external) == 2);
    assert(kr_read32(c, SB_ISTNRM) & (1u << 30));
    kr_write32(c, external, 2);     /* only the source can clear the line */
    assert(kr_read32(c, external) == 2);
    kr_write32(c, ack, 0x20);
    assert(!kr_read32(c, external) && !kr_read32(c, pending));
    assert(!(kr_read32(c, SB_ISTNRM) & (1u << 30)));
    /* AICA DSP MPRO zero-init writes are silently accepted. */
    for (uint32_t a = 0xA0703400u; a < 0xA0703C00u; a += 4u)
        kr_write32(c, a, 0);
}

/* A list as Katana's peripheral library builds it once a memory unit is in port A: the
 * controller's condition, five NOP words (pattern 7, one word each), then requests to the
 * unit and to port B. Words after the last descriptor are not read. */
static void test_maple_list(kr_ctx *c) {
    static const uint32_t list[] = {
        0x00000001u, 0x8C002000u, 0x01002009u, 0x01000000u,   /* port A: Get Condition */
        0x00000700u, 0x00000700u, 0x00000700u, 0x00000700u, 0x00000700u,
        0x00000000u, 0x8C002100u, 0x00000101u,                /* 0x01: Device Info */
        0x80010000u, 0x8C002200u, 0x00006001u,                /* port B, last */
        0x00000000u, 0x8C002300u, 0x00002001u                 /* after the end */
    };
    for (unsigned pass = 0; pass < 2; pass++) {
        for (unsigned i = 0; i < sizeof list / sizeof list[0]; i++) kr_write32(c, 0x8C001000u + 4u * i, list[i]);
        for (uint32_t a = 0x8C002000u; a <= 0x8C002300u; a += 0x100u) kr_write32(c, a, 0xA5A5A5A5u);
        kr_write32(c, SB_ISTNRM, 0xFFFFFFFFu);
        kr_write32(c, SB_MDSTAR, 0x0C001000u);
        kr_write32(c, SB_MDEN, 1);
        kr_write32(c, SB_MDST, 1);
        assert(kr_read32(c, SB_MDST) == 0);
        assert(kr_read32(c, SB_ISTNRM) & IST_MAPLE);
        assert(kr_read32(c, 0x8C002000u) == (pass ? 0x03210008u : 0x03200008u));
        assert(kr_read32(c, 0x8C002004u) == 0x01000000u);
        assert(kr_read32(c, 0x8C002100u) == (pass ? 0x1C010005u : 0xFFFFFFFFu));
        assert(kr_read32(c, 0x8C002200u) == 0xFFFFFFFFu);
        assert(kr_read32(c, 0x8C002300u) == 0xA5A5A5A5u);
        if (!pass) {                       /* then with a memory unit in socket 1 */
            remove("dma-unit.bin");
            assert(kr_maple_memory(0, 1, "dma-unit.bin") == 0);
        }
    }
    assert(kr_maple_memory(0, 1, NULL) == 0);
    remove("dma-unit.bin");
}

/* The production console's system bus, unless a front end says something else. The game cannot change it. */
static void test_bus_revision(kr_ctx *c) {
    assert(kr_read32(c, 0xA05F689Cu) == 0x0Bu);
    kr_write32(c, 0xA05F689Cu, 1u);
    assert(kr_read32(c, 0xA05F689Cu) == KR_PRODUCTION_BUS);
    kr_dev_set_bus_revision(0);
    assert(kr_read32(c, 0xA05F689Cu) == 0);
    kr_dev_set_bus_revision(KR_PRODUCTION_BUS);
}

int main(void) {
    kr_ctx c = {0};
    kr_runtime_init();
    test_invalid_length(&c);
    dma(&c, SRC, 0x10000000u, 32, 0);
    test_split_420(&c);
    test_422_tiles_and_reset(&c);
    test_port_without_dma(&c);
    test_sound_response_line(&c);
    test_maple_list(&c);
    test_bus_revision(&c);
    puts("Channel-2 DMA, YUV conversion and Maple list tests passed");
    return 0;
}
