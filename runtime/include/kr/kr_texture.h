/* Bounded read-only texture inspection.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_TEXTURE_H
#define KR_TEXTURE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *vram;      /* Runtime storage, in 32-bit aperture order. */
    size_t vram_size;         /* Bytes, normally 8 MiB. */
    const uint32_t *palette;  /* Optional, one host integer per palette entry. */
    size_t palette_entries;
    uint32_t text_control, pal_ram_ctrl;
} kr_texture_source;

/* Dimensions of the largest readable level. Returns 0 for unsupported
 * encodings. Does not check VRAM or palette contents. */
int kr_texture_extent(uint32_t tsp, uint32_t tcw, uint32_t text_control,
                      unsigned *width, unsigned *height);

/* Read one integer texel at the largest level into 0xAARRGGBB. The TSP
 * instruction and texture control words belong to the same volume.
 * Returns 1 on success. Returns 0 without writing for unsupported layouts,
 * invalid coordinates or missing bytes. No wrap, clamp, filtering or blend. */
int kr_texture_argb(const kr_texture_source *src, uint32_t tsp, uint32_t tcw,
                    unsigned u, unsigned v, uint32_t *argb);

#ifdef __cplusplus
}
#endif
#endif
