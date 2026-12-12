# Reading a texture point

The [C reader](../runtime/src/kr_texture.c) answers one question. Given
a texture descriptor, a snapshot of memory and integer coordinates, which
color does that texel encode? It reads the largest level and returns an
unfiltered ARGB value. It has no dependency on a particular game.

## A two-bank example

For an 8 by 8 twiddled RGB texture, the first four texels occupy eight bytes.
The V coordinate supplies the low address bit. In the runtime's 32-bit
VRAM backing, successive four-byte groups land in different banks.

| Coordinate (U, V) | Texture byte offset | Offset in the source buffer |
| --- | ---: | ---: |
| (0, 0) | 0 | `0x000000` |
| (0, 1) | 2 | `0x000002` |
| (1, 0) | 4 | `0x400000` |
| (1, 1) | 6 | `0x400002` |

This example reads the third entry. The two bytes make the little-endian
word `0x1AB3`. The ARGB4444 layout expands it to `0x11AABB33`.

```c
#include "kr/kr_texture.h"
#include <assert.h>

static uint8_t memory[8u << 20];

void check_point(void) {
    memory[0x400000] = 0xB3;
    memory[0x400001] = 0x1A;
    kr_texture_source src = {.vram = memory, .vram_size = sizeof memory};
    uint32_t argb;
    assert(kr_texture_argb(&src, 0, 2u << 27, 1, 0, &argb) == 1);
    assert(argb == 0x11AABB33u);
}
```

See [the header](../runtime/include/kr/kr_texture.h) for the interface.
The arguments after the source are a TSP instruction word, a texture
control word from the same volume, U, V and the output pointer.
Use a stable source buffer and supply its actual size. An unsupported
layout, out-of-range coordinate or unavailable sample returns zero and
leaves the output untouched. Success checks only the bytes used by this
point, including the complete four-byte pair for YUV422. It cannot certify an entire texture or its origin.

## Supported layouts

| Input | Reader behavior |
| --- | --- |
| ARGB1555, RGB565, ARGB4444 | Linear or twiddled. Encoding 7 uses the specified 1555 fallback. |
| 4-bit and 8-bit indexed color | Twiddled. Supply the palette as host integers and the entry count. The two low bits of `pal_ram_ctrl` select ARGB1555, RGB565, ARGB4444 or ARGB8888. |
| Vector quantization (VQ) | Square twiddled direct color. The base points to a 2 KiB codebook, followed by indices for 2 by 2 blocks. |
| Mipmapped textures | Largest level only. The U size sets both dimensions. VQ offsets apply to indices. The 4-bit palette table uses nibbles. |
| YUV422 | Both luma values share U and V. Linear data uses adjacent 16-bit words. Twiddled horizontal neighbors are two words apart. |
| Programmed stride | For a linear texture, use the low five bits of `text_control` times 32 texels. A valid row is strictly narrower than the U size in the TSP word. |

The reader rejects bump maps, compressed palette or YUV layouts and
non-square or linear VQ inputs. It requires the default memory bank
position, and VQ requires little-endian codebook and index data. See
[`TEXT_CONTROL`, p. 357](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=357)
for these fields and the stride range of 32 through 992 texels. It does not implement blending, texture
coordinate generation, wrap modes, filtering, depth tests or drawing. The [software preview](preview.md#from-the-fifo-to-the-image) uses this point reader beneath its UV and filtering code.

The color conversions use [System Architecture, pp. 138-150](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=138).
Short components in twiddled storage repeat high bits. Linear RGB
components pad with zeros. One-bit alpha always expands to all zeros
or all ones. The YUV equations are evaluated in units of 1/32, clamped
and truncated. Exact console rounding has not been measured.
See [pp. 207-213](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=207)
for size, stride, addressing and selector bits, and
[pp. 359-361](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=359)
for palette control and storage.

## Reproduce the checks

Run `python -B tools/test_runtime.py` with GCC or Clang.
[The point tests](../tests/test_texture.c) include known offsets, palette
banks, color expansion, the four positions of a VQ entry and truncated
buffers. A second check packs an 8-bit palette image by recursively
bisecting the longer side, then reads it back by interleaving coordinate
bits. It compares 4,161,600 samples across the 64 combinations of sizes
from 8 through 1024. The eight square cases use the documented mip offsets.

[The DMA test](../tests/test_dev_dma.c) sends split synthetic YUV420
blocks through the real [converter](yuv.md) and reads both horizontal
neighbors and the next row from the converted YUV422 buffer. For the
first pair, U is 0, V is 64, and the two Y values are 128 and 129. The
expected outputs are `0xFF28D800` and `0xFF29D900`.

## Probe live memory

The [descriptor trace](graphics-trace.md#texture-references) runs without
reading texture memory by default. Set `KR_TEX_PROBE=1` to add three
point reads per slot when the header is complete. The coordinates are
`(0, 0)`, `(width / 2, height / 2)` and `(width - 1, height - 1)`.
The dimensions come from `kr_texture_extent`. Linear stride and the
square mip rule apply before choosing the sample points.

The probe reads the same VRAM buffer as the runtime and consults
`TEXT_CONTROL`, `PAL_RAM_CTRL` and palette RAM at the addresses in the
[register map, p. 101](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=101).
It does not change guest memory or print texel values.

| Counter | Meaning |
| --- | --- |
| `sampled` | All three reads succeeded |
| `differing` | Sampled slots with at least two different ARGB results |
| `unsupported` | The descriptor cannot be handled by this reader |
| `unavailable` | At least one read failed for an otherwise supported layout |

Expect `sampled + unsupported + unavailable` to equal `slots`.
A uniform result at three points says nothing about the rest of a
texture. Memory may change between submission and rendering. The probe
does not establish that a texture upload finished, a coordinate was
used by a triangle or the displayed color is correct.

[The trace fixture](../tests/test_trace.c) changes a palette entry between
two identical headers, checks a second volume extending beyond VRAM,
and changes the stride register before reusing a descriptor.
