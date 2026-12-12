# Tile accelerator YUV input

The register fallback in `runtime/src/kr_dev.c` accepts 32-byte packets at the YUV port and its mirror. Store queues and channel-2 DMA both reach `kr_ta_write`. No video decoder or renderer is involved in this step.

## Transfer and conversion

- Writing `TA_YUV_TEX_BASE` at `0x005F8148` resets the partial input and the block count. The destination uses the 64-bit texture-memory path. The runtime maps each aligned four-byte pair into its 32-bit VRAM backing.
- In `TA_YUV_TEX_CTRL` at `0x005F814C`, bits 5–0 and 13–8 encode the width and height in 16×16 blocks minus one. Bit 16 selects consecutive 16×16 textures instead of a single raster. Bit 24 selects 422 input.
- A 420 block is 384 bytes. Two 64-byte chroma planes precede four 8×8 luma tiles in reading order. Each chroma row supplies two output lines. A 422 block is 512 bytes, split into two halves, each with its own U, V, left luma and right luma planes.
- The converter writes eight scanlines at a time, with bytes ordered U, Y0, V, Y1 per pair of pixels. `TA_YUV_TEX_CNT` at `0x005F8150` counts complete blocks. The next texture starts at the programmed base. The current model leaves the final count readable until a base write or the next full block.
- Channel-2 completion (normal interrupt bit 19) is independent of YUV completion (bit 6). A DMA can end mid-block. The converter signals only after storing all configured blocks. Bit 18 belongs to G2 DMA channel 3.

These are synchronous, functional writes. Bus timing, arbitration and control changes during a transfer are outside this model.

## Sources and checks

The [Dreamcast/Dev.Box System Architecture manual](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf) describes channel-2 DMA in §2.6.4.2 (pp. 55–56), texture packing in §3.6.1.2 (p. 138), the converter and input order in §3.8.1 (pp. 214–216) and the registers on pp. 364–366. The [KallistiOS event reference](https://kos-docs.dreamcast.wiki/asic_8h.html) lists the event numbers.

Run `python tools/test_runtime.py`. The synthetic `tests/test_dev_dma.c` checks pixel values across both VRAM banks, split DMA through the mirror, both input formats, tile and row strides, base resets, VRAM wrap, converter-only writes and distinct interrupt flags.
