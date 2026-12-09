"""The Dreamcast's address map, for classifying addresses that code loads.

Sources: the SH-4 hardware manual (P4 control register areas and the store
queues) and the public Dreamcast hardware documentation (dreamcast.wiki's
memory map; KallistiOS' BSD-licensed hardware headers as a cross-check of the
register blocks). Ranges are deliberately coarse: they name a block, not a
register.
"""

from __future__ import annotations

# P4 (0xE0000000-0xFFFFFFFF) is addressed directly, not through the 29-bit physical map.
P4_REGIONS = [
    (0xE0000000, 0xE3FFFFFF, "sq", "SH-4 store queues"),
    (0xF0000000, 0xF7FFFFFF, "cache-array", "SH-4 cache and TLB arrays"),
    (0xFF000000, 0xFF0000FF, "ccn", "SH-4 CCN: MMU, cache control, exception registers, QACR"),
    (0xFF200000, 0xFF2000FF, "ubc", "SH-4 user break controller"),
    (0xFF800000, 0xFF8000FF, "bsc", "SH-4 bus state controller"),
    (0xFF900000, 0xFF9FFFFF, "sdmr", "SH-4 SDRAM mode registers"),
    (0xFFA00000, 0xFFA000FF, "dmac", "SH-4 DMA controller"),
    (0xFFC00000, 0xFFC000FF, "cpg", "SH-4 clock pulse generator"),
    (0xFFC80000, 0xFFC800FF, "rtc", "SH-4 real-time clock"),
    (0xFFD00000, 0xFFD000FF, "intc", "SH-4 interrupt controller"),
    (0xFFD80000, 0xFFD800FF, "tmu", "SH-4 timer unit"),
    (0xFFE00000, 0xFFE000FF, "sci", "SH-4 serial (SCI)"),
    (0xFFE80000, 0xFFE800FF, "scif", "SH-4 serial (SCIF)"),
    (0xFF000000, 0xFFFFFFFF, "sh4-other", "SH-4 on-chip, other"),
]

# 29-bit physical map, reached through P0-P3 (addr & 0x1FFFFFFF).
PHYS_REGIONS = [
    (0x00000000, 0x001FFFFF, "bootrom", "boot ROM (BIOS)"),
    (0x00200000, 0x0021FFFF, "flash", "flash ROM"),
    (0x005F6800, 0x005F69FF, "holly-sb", "Holly system bus: DMA and interrupt control"),
    (0x005F6C00, 0x005F6CFF, "maple", "Maple bus interface"),
    (0x005F7000, 0x005F70FF, "gdrom", "GD-ROM drive interface"),
    (0x005F7400, 0x005F74FF, "g1", "G1 bus control (GD-ROM DMA)"),
    (0x005F7800, 0x005F78FF, "g2", "G2 bus control (AICA and modem DMA)"),
    (0x005F7C00, 0x005F7CFF, "pvr-dma", "PowerVR DMA control"),
    (0x005F8000, 0x005F9FFF, "pvr", "PowerVR2 core registers"),
    (0x00600000, 0x006007FF, "modem", "modem"),
    (0x00700000, 0x00707FFF, "aica", "AICA sound registers"),
    (0x00710000, 0x0071000B, "aica-rtc", "AICA real-time clock"),
    (0x00800000, 0x009FFFFF, "aica-ram", "AICA sound RAM"),
    (0x01000000, 0x01FFFFFF, "g2-ext", "G2 expansion"),
    (0x04000000, 0x04FFFFFF, "vram64", "video RAM, 64-bit path"),
    (0x06000000, 0x06FFFFFF, "vram64", "video RAM, 64-bit path (mirror)"),
    (0x05000000, 0x05FFFFFF, "vram32", "video RAM, 32-bit path"),
    (0x07000000, 0x07FFFFFF, "vram32", "video RAM, 32-bit path (mirror)"),
    (0x10000000, 0x107FFFFF, "ta-poly", "tile accelerator FIFO: polygons"),
    (0x10800000, 0x10FFFFFF, "ta-yuv", "tile accelerator FIFO: YUV converter"),
    (0x11000000, 0x13FFFFFF, "ta-tex", "tile accelerator FIFO: direct texture path"),
    (0x14000000, 0x17FFFFFF, "g2-area5", "G2 expansion (area 5)"),
]

BIOS_VECTORS = (0x8C0000B0, 0x8C0000FF)   # system calls through vectors in low RAM


CCN_REGISTERS = {
    0xFF000004: "PTEL", 0xFF000008: "TTB", 0xFF00000C: "TEA", 0xFF000010: "MMUCR",
    0xFF000014: "BASRA", 0xFF000018: "BASRB", 0xFF00001C: "CCR", 0xFF000020: "TRA",
    0xFF000024: "EXPEVT", 0xFF000028: "INTEVT", 0xFF000034: "PTEA", 0xFF000038: "QACR0",
    0xFF00003C: "QACR1",
}


def classify(value: int) -> tuple[str, str] | None:
    """Classify a 32-bit constant as a hardware address, or None.

    Constants in code are often masks or floats that happen to fall in a hardware
    range, so the rules are strict: physical blocks count only through P1/P2
    (0x80000000-0xBFFFFFFF, how Katana code addresses hardware), never through P3,
    where negative floats live (-8.0 is 0xC1000000); P0 counts only for the tile
    accelerator FIFOs; P4 counts only for named register blocks, and the CCN
    block only for its actual registers (0xFF000000 itself is usually a mask).
    Main RAM is not hardware, except the BIOS call vectors.
    """
    if BIOS_VECTORS[0] <= value <= BIOS_VECTORS[1] or \
            BIOS_VECTORS[0] | 0x20000000 <= value <= BIOS_VECTORS[1] | 0x20000000:
        return "bios-vector", "BIOS system-call vectors"
    if value >= 0xE0000000:
        if value >= 0xFF000000 and value < 0xFF000100:
            reg = CCN_REGISTERS.get(value & ~3)
            return ("ccn", f"SH-4 CCN ({reg})") if reg else None
        for lo, hi, key, name in P4_REGIONS:
            if key in ("ccn", "sh4-other"):
                continue
            if lo <= value <= hi:
                return key, name
        return None
    area = value >> 29
    phys = value & 0x1FFFFFFF
    if area == 0:
        if 0x10000000 <= value <= 0x13FFFFFF:
            for lo, hi, key, name in PHYS_REGIONS:
                if key.startswith("ta-") and lo <= value <= hi:
                    return key, name
        return None
    if area not in (4, 5):      # P1 cached, P2 uncached
        return None
    if value in (0x80000000, 0xA0000000):
        return None             # sign-bit and segment masks
    for lo, hi, key, name in PHYS_REGIONS:
        if lo <= phys <= hi:
            return key, name
    return None
