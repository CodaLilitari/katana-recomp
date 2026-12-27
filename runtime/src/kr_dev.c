/* katana-recomp runtime: virtual time, interrupts and the few device behaviours that
 * library start-up depends on.
 *
 * This is the register-level fallback layer (architecture.md, layer 3), kept minimal:
 * vertical blank from virtual time, Holly's interrupt status and masks, the SH-4 timer
 * unit, channel-2 DMA, the tile accelerator's input paths, a minimal Maple controller,
 * and render-done after STARTRENDER. Library replacements take over as
 * they arrive.
 *
 * Time is virtual: kr_cycles counts SH-4 cycles as estimated by the generated code
 * (a fixed cost per function entry, the length of a loop per back edge) and by polled
 * device reads. Nothing here looks at the host clock, so a run is deterministic.
 *
 * Interrupts are delivered at safe points only: function entries, loop back edges,
 * and sleep. MMIO reads advance the clock but have no resumable PC. Defer
 * interrupt delivery until generated code can unwind to a registered safe point.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr/kr_aica.h"
#include "kr/kr_console.h"
#include "kr/kr_maple.h"
#include "kr/kr_state.h"
#include "kr/kr_texture.h"
#include "kr_capture.h"
#include "kr_host.h"

#include <stdio.h>
#include <string.h>

#define AICA_MCIEB 0x007028B4u
#define AICA_MCIPD 0x007028B8u
#define AICA_MCIRE 0x007028BCu
#define AICA_ARM_CONTROL 0x00702C00u
#define AICA_DSP_MPRO_START 0x00703400u
#define AICA_DSP_MPRO_END 0x00703C00u
/* Holly system-bus registers (physical addresses) */
#define SB_C2DSTAT 0x005F6800u
#define SB_C2DLEN 0x005F6804u
#define SB_C2DST 0x005F6808u
#define SB_LMMODE0 0x005F6884u
#define SB_LMMODE1 0x005F6888u
#define SB_SBREV 0x005F689Cu
#define SB_ISTNRM 0x005F6900u
#define SB_ISTEXT 0x005F6904u
#define SB_ISTERR 0x005F6908u
#define SB_IML2NRM 0x005F6910u
#define SB_IML4NRM 0x005F6920u
#define SB_IML6NRM 0x005F6930u
#define SB_MDSTAR 0x005F6C04u
#define SB_MDTSEL 0x005F6C10u
#define SB_MDEN 0x005F6C14u
#define SB_MDST 0x005F6C18u
#define PVR_ID 0x005F8000u
#define PVR_REVISION 0x005F8004u
#define PVR_STARTRENDER 0x005F8014u
#define PVR_SPG_STATUS 0x005F810Cu
#define TA_YUV_TEX_BASE 0x005F8148u
#define TA_YUV_TEX_CTRL 0x005F814Cu
#define TA_YUV_TEX_CNT  0x005F8150u
#define PVR_TA_OL_BASE 0x005F8124u
#define PVR_TA_GLOB_TILE_CLIP 0x005F813Cu
#define PVR_TA_ALLOC_CTRL 0x005F8140u
#define PVR_TA_LIST_INIT 0x005F8144u
#define PVR_TA_LIST_CONT 0x005F8160u
#define RTC_HIGH 0x00710000u
#define RTC_LOW 0x00710004u

/* SH-4 on-chip registers */
#define INTEVT 0xFF000028u
#define IPRA 0xFFD00004u
#define TMU_TSTR 0xFFD80004u
#define DMAC_SAR2 0xFFA00020u
#define DMAC_DMATCR2 0xFFA00028u
#define DMAC_CHCR2 0xFFA0002Cu

/* Holly ISTNRM bits */
enum {
    IST_RENDER_VIDEO = 0, IST_RENDER_ISP = 1, IST_RENDER_TSP = 2,
    IST_VBLANK_IN = 3, IST_VBLANK_OUT = 4, IST_YUV = 6,
    IST_TA_OPAQUE = 7, IST_TA_OPAQUE_MOD = 8, IST_TA_TRANS = 9, IST_TA_TRANS_MOD = 10,
    IST_MAPLE_DMA = 12, IST_CH2_DMA = 19, IST_TA_PUNCH = 21,
};

void kr_holly_raise(uint32_t bit);
#include "kr_present.inc"

static uint32_t p4_32(uint32_t a) { uint32_t v; memcpy(&v, kr_p4_ptr(a), 4); return v; }
static void p4_set32(uint32_t a, uint32_t v) { memcpy(kr_p4_ptr(a), &v, 4); }
static uint16_t p4_16(uint32_t a) { uint16_t v; memcpy(&v, kr_p4_ptr(a), 2); return v; }
static void p4_set16(uint32_t a, uint16_t v) { memcpy(kr_p4_ptr(a), &v, 2); }

void kr_holly_raise(uint32_t bit) {
    set_reg(SB_ISTNRM, reg(SB_ISTNRM) | (1u << bit));
    kr_next_event = kr_cycles;   /* check for delivery at the next safe point */
}

/* ---- SH-4 timer unit --------------------------------------------------------------------------- */

static uint64_t tmu_last;
static uint64_t tmu_frac[3];

static void tmu_update(void) {
    uint64_t elapsed = kr_cycles - tmu_last;
    tmu_last = kr_cycles;
    uint8_t tstr = *kr_p4_ptr(TMU_TSTR);
    for (int ch = 0; ch < 3; ch++) {
        if (!(tstr & (1u << ch))) continue;
        uint32_t base = 0xFFD80008u + 12u * (uint32_t)ch;   /* TCOR, TCNT, TCR */
        uint16_t tcr = p4_16(base + 8);
        /* peripheral clock = CPU/4; TPSC selects /4, /16, /64, /256 or /1024 of it */
        static const unsigned shift[8] = {2, 4, 6, 8, 10, 10, 10, 10};
        unsigned k = 2u + shift[tcr & 7u];
        tmu_frac[ch] += elapsed;
        uint64_t ticks = tmu_frac[ch] >> k;
        tmu_frac[ch] -= ticks << k;
        if (!ticks) continue;
        uint32_t tcnt = p4_32(base + 4), tcor = p4_32(base);
        while (ticks) {
            if (ticks <= tcnt) { tcnt -= (uint32_t)ticks; break; }
            ticks -= (uint64_t)tcnt + 1;
            tcnt = tcor;
            tcr |= 0x0100u;                 /* UNF */
            if (tcor == 0xFFFFFFFFu) ticks %= 0x100000000ull;
            else if (ticks > (uint64_t)tcor + 1) ticks %= (uint64_t)tcor + 1;
        }
        p4_set32(base + 4, tcnt);
        p4_set16(base + 8, tcr);
    }
}

/* ---- interrupt delivery ------------------------------------------------------------------------ */

static int holly_level(void) {
    uint32_t st = reg(SB_ISTNRM) & 0x3FFFFFu, ext = reg(SB_ISTEXT), err = reg(SB_ISTERR);
    static const uint32_t base[3] = {SB_IML6NRM, SB_IML4NRM, SB_IML2NRM};
    static const int level[3] = {6, 4, 2};
    for (int i = 0; i < 3; i++)
        if ((st & reg(base[i])) || (ext & reg(base[i] + 4)) || (err & reg(base[i] + 8))) return level[i];
    return 0;
}

static void take_interrupt(kr_ctx *c, uint32_t intevt, uint32_t pc) {
    uint32_t sr = kr_get_sr(c);
    c->ssr = sr;
    c->spc = pc;
    c->sgr = c->r[15];
    p4_set32(INTEVT, intevt);
    kr_set_sr(c, sr | KR_SR_MD | KR_SR_BL | KR_SR_RB);
#ifdef KR_TRACE
    if (kr_boundary_on) kr_boundary_interrupt(pc, c->r[15]);
#endif
    in_irq++;
    kr_safe_point_held++;
    kr_call(c, c->vbr + 0x600u);
    kr_safe_point_held--;
    in_irq--;
}

/* Holly external bit 1 follows the enabled AICA interrupt, including
 * while the CPU masks delivery. Only the source acknowledges the line. */
static void sync_sound_irq(void) {
    uint32_t old = reg(SB_ISTEXT);
    uint32_t bits = (old & ~2u) | (kr_aica_irq() ? 2u : 0u);
    if (bits != old) {
        set_reg(SB_ISTEXT, bits);
        kr_next_event = kr_cycles;
    }
}

static void deliver(kr_ctx *c, uint32_t pc) {
    if (in_irq || (c->sr & KR_SR_BL)) return;
    uint32_t imask = (c->sr & KR_SR_IMASK) >> 4;
    while (to_tell && imask < GRAPHICS_LEVEL) tell_native(c);
    int lvl = holly_level();
    if (lvl && (uint32_t)lvl > imask) {
        take_interrupt(c, lvl == 6 ? 0x320u : lvl == 4 ? 0x360u : 0x3A0u, pc);
        return;
    }
    uint16_t ipra = p4_16(IPRA);
    for (int ch = 0; ch < 3; ch++) {
        uint16_t tcr = p4_16(0xFFD80010u + 12u * (uint32_t)ch);
        uint32_t prio = (ipra >> (12 - 4 * ch)) & 0xFu;
        if ((tcr & 0x0120u) == 0x0120u && prio > imask) {   /* UNF and UNIE */
            take_interrupt(c, 0x400u + 0x20u * (uint32_t)ch, pc);
            return;
        }
    }
}

static void maple_dma(kr_ctx *c);

void kr_event_at(kr_ctx *c, uint32_t pc) {
#ifdef KR_TRACE
    kr_trace_check_timeout();
#endif
    tmu_update();
    if (!in_irq) kr_aica_poll();  /* let the handler drain an acknowledged ring */
    sync_sound_irq();
    if (kr_cycles >= next_vblank_in) {
#ifdef KR_FRAME_CLOCK
        kr_spent = 0;
#endif
        next_vblank_in += CYCLES_PER_FRAME;
        if (host && host->vblank) kr_on_host_stack(host_vblank, c);     /* host input for this frame, then pacing */
        kr_safe_point_due = 1;                       /* the first chance after this, if wanted */
        if (is_native()) to_tell |= KR_AT_BLANK;
        else kr_holly_raise(IST_VBLANK_IN);
        if ((reg(SB_MDEN) & 1u) && (reg(SB_MDTSEL) & 1u)) maple_dma(c);   /* vblank-triggered Maple */
    }
    if (kr_cycles >= next_vblank_out) { next_vblank_out += CYCLES_PER_FRAME; kr_holly_raise(IST_VBLANK_OUT); }
    if (render_done_at && kr_cycles >= render_done_at) {
        render_done_at = 0;
        if (is_native()) to_tell |= KR_PICTURE_DRAWN;
        else kr_holly_raise(IST_RENDER_VIDEO), kr_holly_raise(IST_RENDER_ISP), kr_holly_raise(IST_RENDER_TSP);
    }
    uint64_t next = next_vblank_in < next_vblank_out ? next_vblank_in : next_vblank_out;
    if (render_done_at && render_done_at < next) next = render_done_at;
    if (next > kr_cycles + CYCLES_PER_LINE) next = kr_cycles + CYCLES_PER_LINE;   /* keep timers fresh */
    kr_next_event = next;
    deliver(c, pc);
    kr_safe_point_offer(c, pc);
}

void kr_event(kr_ctx *c) {
    kr_event_at(c, 0);
}


void kr_sleep(kr_ctx *c, uint32_t pc) {
    if (kr_next_event > kr_cycles) kr_cycles = kr_next_event;
    kr_event_at(c, pc);
}

/* The FIFO itself. The translator replaces this; the default only tracks framing. */
__attribute__((weak)) void kr_ta_fifo(kr_ctx *c, const uint32_t data[8]) { kr_ta_track(c, data); }

/* The YUV converter accepts 32-byte writes from either input path. See
 * docs/yuv.md for macroblock layout, 64-bit texture addresses and events. */
static struct {
    uint8_t data[512];
    uint32_t bytes, block;
} yuv;

static void yuv_write(const uint32_t data[8]) {
    uint32_t ctrl = reg(TA_YUV_TEX_CTRL);
    int input422 = (ctrl & (1u << 24)) != 0;
    int tiles = (ctrl & (1u << 16)) != 0;
    uint32_t columns = (ctrl & 63u) + 1u, rows = ((ctrl >> 8) & 63u) + 1u;
    uint32_t size = input422 ? 512u : 384u;

    memcpy(yuv.data + yuv.bytes, data, 32);
    yuv.bytes += 32;
    if (yuv.bytes != 256 && yuv.bytes < size) return;

    /* Each half has two 8x8 luma planes. For 420 the two halves share one
     * pair of chroma planes, while 422 supplies new U and V for each half. */
    uint32_t half = yuv.bytes == 256 ? 0 : 1;
    const uint8_t *u = yuv.data + (input422 ? half * 256 : 0);
    const uint8_t *v = u + 64;
    const uint8_t *luma = u + 128 + (input422 ? 0 : half * 128);
    uint32_t base = reg(TA_YUV_TEX_BASE);
    uint32_t stride = tiles ? 32u : columns * 32u;
    uint32_t start = tiles ? yuv.block * 512u :
                     (yuv.block / columns) * 16u * stride + (yuv.block % columns) * 32u;
    uint8_t *vram = kr_vram_ptr();
    for (uint32_t y = 0; y < 8; y++) {
        uint32_t line = base + start + (half * 8 + y) * stride;
        for (uint32_t x = 0; x < 16; x += 2) {
            uint32_t chroma = (input422 ? y : half * 4 + y / 2) * 8 + x / 2;
            uint32_t lum = (x / 8) * 64 + y * 8 + (x & 7u);
            uint32_t off = kr_vram64_to_32((line + 2 * x) & 0x007FFFFCu);
            uint8_t pair[] = {u[chroma], luma[lum], v[chroma], luma[lum + 1]};
            memcpy(vram + off, pair, sizeof pair);
            kr_vram_written(off, sizeof pair);
        }
    }
    if (!half) return;
    yuv.bytes = 0;
    set_reg(TA_YUV_TEX_CNT, ++yuv.block);
    if (yuv.block == columns * rows) {
        yuv.block = 0;
        COUNT_EVENT(yuv_textures);
        kr_holly_raise(IST_YUV);
    }
}

/* Every 32-byte block sent to area 4 (by store queue or channel-2 DMA) arrives here. */
#ifdef KR_TRACE
/* Which device an address belongs to, for the boundary profile. KR_DEV_COUNT: none. */
static unsigned ta_class(uint32_t phys) {
    uint32_t sub = phys & 0x01FFFFFFu;
    return sub < 0x00800000u ? KR_DEV_TA_POLY : sub < 0x01000000u ? KR_DEV_TA_YUV : KR_DEV_TA_TEX;
}

static int in_tmu(uint32_t a);

static unsigned device_class(uint32_t a) {
    if (a == 0xFF000038u || a == 0xFF00003Cu) return KR_DEV_SQ_CONTROL;   /* QACR0, QACR1 */
    if (a == 0xFF00001Cu) return KR_DEV_CACHE_CONTROL;                    /* CCR */
    if (a >= 0xFF000000u) return in_tmu(a) ? KR_DEV_TIMER : KR_DEV_SH4;
    if (a >= 0xE0000000u) return KR_DEV_COUNT;                       /* store queues */
    if (a >= 0x7C000000u && a < 0x80000000u) return KR_DEV_COUNT;    /* operand-cache RAM */
    uint32_t p = a & 0x1FFFFFFFu;
    if (p < 0x00200000u) return KR_DEV_OTHER;                        /* boot ROM */
    if (p < 0x00220000u) return KR_DEV_FLASH;
    if (p >= 0x005F6C00u && p < 0x005F7000u) return KR_DEV_MAPLE;
    if (p >= 0x005F7000u && p < 0x005F7800u) return KR_DEV_GDROM_REG;
    if (p >= 0x005F6800u && p < 0x005F8000u) return KR_DEV_HOLLY;    /* system bus, G2, PVR DMA control */
    if (p >= 0x005F8000u && p < 0x005FA000u) return KR_DEV_PVR;
    if (p >= 0x00700000u && p < 0x00710000u) return KR_DEV_SOUND_REG;
    if (p >= 0x00710000u && p < 0x00710010u) return KR_DEV_CLOCK;
    if (p >= 0x00800000u && p < 0x00A00000u) return KR_DEV_SOUND_RAM;
    if (p >= 0x04000000u && p < 0x06000000u) return KR_DEV_VRAM;
    if (p >= 0x10000000u && p < 0x14000000u) return ta_class(p);
    return KR_DEV_OTHER;
}
#endif

void kr_ta_write(kr_ctx *c, uint32_t phys, const uint32_t data[8]) {
    /* 0x10000000 and its mirror 0x12000000: polygon FIFO (8 MB), YUV converter (8 MB), then
     * the direct texture path (16 MB), whose bus width SB_LMMODE0 / SB_LMMODE1 select */
    phys &= 0x1FFFFFFFu;
    uint32_t sub = phys & 0x01FFFFFFu;
    if (sub < 0x00800000u) { COUNT_EVENT(ta_blocks); kr_ta_fifo(c, data); return; }
    if (sub < 0x01000000u) { yuv_write(data); return; }
    int bus32 = (phys & 0x02000000u) ? (reg(SB_LMMODE1) & 1u) : (reg(SB_LMMODE0) & 1u);
    uint8_t *vram = kr_vram_ptr();
    uint32_t off = phys & 0x007FFFE0u;
    for (int i = 0; i < 8; i++) {
        uint32_t o = off + 4u * (uint32_t)i, at = bus32 ? (o & 0x007FFFFCu) : kr_vram64_to_32(o);
        memcpy(vram + at, &data[i], 4);
        kr_vram_written(at, 4);
    }
}

/* ---- DMA ----------------------------------------------------------------------------------------- */

static void ch2_dma(kr_ctx *c) {
    uint32_t dst = reg(SB_C2DSTAT), len = reg(SB_C2DLEN);
    uint32_t src = p4_32(DMAC_SAR2);
    /* Channel 2 supports 1..0x80000 blocks (System Architecture, p. 52).
     * An invalid start transfers nothing and raises no completion event. */
    if (!len || (len & 31u) || len > (16u << 20)) {
        set_reg(SB_C2DST, 0);
        return;
    }
    for (uint32_t off = 0; off < len; off += 32) {
        uint32_t chunk[8];
        for (int i = 0; i < 8; i++) chunk[i] = kr_read32(c, src + off + 4u * (uint32_t)i);
        uint32_t d = (dst & 0x1FFFFFFFu);
#ifdef KR_TRACE
        if (kr_boundary_on && d >= 0x10000000u && d < 0x14000000u) kr_boundary_add(ta_class(d), 1);
#endif
        if (d >= 0x10000000u && d < 0x14000000u) kr_ta_write(c, (d & 0x01000000u) ? d + off : d, chunk);
        else for (int i = 0; i < 8; i++) kr_write32(c, dst + off + 4u * (uint32_t)i, chunk[i]);
    }
    if (reg(SB_C2DSTAT) & 0x01000000u) set_reg(SB_C2DSTAT, dst + len);   /* texture path advances */
    p4_set32(DMAC_SAR2, src + len);
    p4_set32(DMAC_DMATCR2, 0);
    p4_set32(DMAC_CHCR2, p4_32(DMAC_CHCR2) | 2u);   /* TE: transfer end */
    set_reg(SB_C2DST, 0);
    set_reg(SB_C2DLEN, 0);
    kr_holly_raise(IST_CH2_DMA);
}

/* Maple: walk the descriptor list; the helper answers each frame. Descriptor: control
 * word (bit 31 last, bits 17-16 port, bits 10-8 pattern, bits 7-0 frame length in words),
 * receive address, then the frame (header word + length words). Pattern 7 is a NOP, one
 * word on its own: Katana's peripheral library puts five ahead of a request to a memory
 * unit (docs/maple.md#the-descriptor-list). */
static void maple_dma(kr_ctx *c) {
    uint32_t desc = reg(SB_MDSTAR);
    for (int guard = 0; guard < 64; guard++) {
        uint32_t w0 = kr_read32(c, desc);
        if ((w0 >> 8 & 7u) == 7u) {
            desc += 4u;
        } else {
            kr_maple_frame(c, desc);
            desc += 12u + 4u * (w0 & 0xFFu);
        }
        if (w0 & 0x80000000u) break;
    }
    set_reg(SB_MDST, 0);
    kr_holly_raise(IST_MAPLE_DMA);
}

/* ---- register reads and writes with behaviour --------------------------------------------- */

static int in_tmu(uint32_t a) { return a >= 0xFFD80000u && a < 0xFFD80030u; }

static uint32_t bus_revision = KR_PRODUCTION_BUS;
void kr_dev_set_bus_revision(uint32_t revision) { bus_revision = revision; }

/* Returns 1 and sets *v if the read is handled here; 0 falls through to plain storage. */
int kr_dev_read(kr_ctx *c, uint32_t a, uint32_t size, uint32_t *v) {
    (void)c;
#ifdef KR_TRACE
    if (kr_boundary_on) kr_boundary_add(device_class(a), 1);
#endif
    if (in_tmu(a)) {                                  /* bring the counters up to date */
        KR_SPEND_AT(16u, 0u);
        tmu_update();
        return 0;
    }
    if (a >= 0xE0000000u) return 0;
    uint32_t p = a & 0x1FFFFFFFu;
    if (p == AICA_MCIEB) { *v = kr_aica_enabled(); return 1; }
    if (p == AICA_MCIPD) { *v = kr_aica_pending(); return 1; }
    if (p == AICA_ARM_CONTROL) {
        *v = kr_aica_control_read();
        return 1;
    }
    if (p >= 0x00800000u && p < 0x00A00000u) {
        kr_aica_before_read(p - 0x00800000u, size);
        return 0;
    }
    if ((size == 2 || size == 4) && (p == RTC_HIGH || p == RTC_LOW)) {
        uint32_t seconds = kr_clock();
        *v = p == RTC_HIGH ? seconds >> 16 : seconds & 0xFFFFu;
        return 1;                                      /* 16-bit registers, zero-extended on 32-bit reads */
    }
    if (size != 4) return 0;
    switch (p) {
    case PVR_ID:                                     /* read-only chip identification: Kamui2 */
        *v = 0x17FD11DBu;                            /* refuses to start on anything but the */
        return 1;                                    /* production part, revision 1.1 */
    case PVR_REVISION:
        *v = 0x00000011u;
        return 1;
    case PVR_SPG_STATUS: {
#ifdef KR_FRAME_CLOCK
        KR_LEAP();                                   /* Whoever looks at this waits for it. */
#else
        kr_cycles += 200;                            /* a polling loop lets time pass */
#endif
        uint32_t line = (uint32_t)((kr_cycles % CYCLES_PER_FRAME) / CYCLES_PER_LINE);
        *v = line | (line >= VBLANK_LINE ? 1u << 11 : 0) |
             (line >= VBLANK_LINE && line < VBLANK_LINE + 3 ? 1u << 13 : 0);
        return 1;
    }
    case PVR_TA_LIST_INIT:
    case PVR_TA_LIST_CONT:                           /* System Architecture p. 366 */
        *v = reg(p) & 0x7FFFFFFFu;                   /* initialisation completes at once */
        return 1;
    case SB_SBREV:                                   /* read-only */
        *v = bus_revision;
        return 1;
    case SB_ISTNRM:
        KR_SPEND_AT(50u, 0u);
        *v = (reg(p) & 0x3FFFFFu) | (reg(SB_ISTEXT) ? 1u << 30 : 0) | (reg(SB_ISTERR) ? 1u << 31 : 0);
        return 1;
    case SB_C2DST:
    case SB_MDST:
        KR_SPEND_AT(50u, 0u);
        return 0;
    }
    return 0;
}

/* Returns 1 if the write is fully handled here, 0 to fall through to plain storage. */
int kr_dev_write(kr_ctx *c, uint32_t a, uint32_t size, uint32_t v) {
#ifdef KR_TRACE
    if (kr_boundary_on) kr_boundary_add(device_class(a), 1);
#endif
    if (in_tmu(a)) { tmu_update(); return 0; }
    if (a >= 0xE0000000u) return 0;
    uint32_t p = a & 0x1FFFFFFFu;
    if (p == AICA_ARM_CONTROL || p == AICA_MCIEB || p == AICA_MCIRE) {
        if (p == AICA_ARM_CONTROL) kr_aica_control_write(v);
        else if (p == AICA_MCIEB) kr_aica_enable(v);
        else kr_aica_ack(v);
        sync_sound_irq();
        return 1;
    }
    /* AICA DSP microprogram RAM (MPRO, 128 x 128-bit words): acSystemInit and
     * acSystemShutdown zero this range on startup/teardown; DSP is unmodelled. */
    if (p >= AICA_DSP_MPRO_START && p < AICA_DSP_MPRO_END) return 1;
    if (p >= 0x00800000u && p < 0x00A00000u &&
        kr_aica_write(p - 0x00800000u, size, v)) return 1;
    if (size != 4) return 0;
    if (p == 0x005F811Cu || p == 0x005F8080u) tell_renderers(p, v);
    switch (p) {
    case TA_YUV_TEX_BASE:
        set_reg(p, v & 0x00FFFFF8u);
        set_reg(TA_YUV_TEX_CNT, 0);
        yuv.bytes = yuv.block = 0;
        return 1;
    case TA_YUV_TEX_CNT:                              /* read-only */
        return 1;
    case SB_ISTNRM:                                  /* write 1 to clear */
    case SB_ISTERR:
        set_reg(p, reg(p) & ~v);
        return 1;
    case SB_ISTEXT:                                  /* read-only */
        return 1;
    case SB_C2DST:
        set_reg(p, v);
        if (v & 1u) ch2_dma(c);
        return 1;
    case SB_MDST:
        set_reg(p, v);
        if ((v & 1u) && (reg(SB_MDEN) & 1u)) maple_dma(c);
        return 1;
    case PVR_STARTRENDER:
        kr_dev_render();
        return 1;
    case PVR_TA_LIST_INIT:
    case PVR_TA_LIST_CONT:
        set_reg(p, v);
        if (v & 0x80000000u) {
            kr_ta_reset();
#ifdef KR_TRACE
            if (kr_capture)
                kr_scene_begin(kr_capture, p == PVR_TA_LIST_CONT, reg(PVR_TA_OL_BASE),
                               reg(PVR_TA_GLOB_TILE_CLIP), reg(PVR_TA_ALLOC_CTRL));
#endif
            if (host && host->ta_begin)
                host->ta_begin(p == PVR_TA_LIST_CONT, reg(PVR_TA_OL_BASE),
                               reg(PVR_TA_GLOB_TILE_CLIP), reg(PVR_TA_ALLOC_CTRL));
        }
        return 1;
    }
    if (p >= SB_IML2NRM && p <= SB_IML6NRM + 8) {   /* interrupt masks changed: re-check delivery */
        set_reg(p, v);
        kr_next_event = kr_cycles;
        return 1;
    }
    return 0;
}

/* The devices' part of a save state (kr_state.h). */
void kr_dev_register_state(void) {
    register_clock();
    kr_state_block("timer-last", &tmu_last, sizeof tmu_last, KR_STATE_GAME);
    kr_state_block("timer-fraction", tmu_frac, sizeof tmu_frac, KR_STATE_GAME);
    kr_state_block("ta", &ta, sizeof ta, KR_STATE_GAME);
    kr_state_block("yuv", &yuv, sizeof yuv, KR_STATE_GAME);
    register_presentation();
}
