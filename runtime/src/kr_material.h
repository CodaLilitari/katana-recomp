/* Private material operations for the tile-accelerator preview.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_MATERIAL_H
#define KR_MATERIAL_H

#include <stdint.h>

/* The caller selects list-specific depth modes and handles depth writes.
 * Positive determinants are clockwise in screen coordinates (Y down). */
int kr_depth_test(uint32_t isp, double incoming, double stored);
int kr_culled(uint32_t isp, double determinant, double threshold);

/* All colors are 0xAARRGGBB. The caller applies fog, selects accumulation
 * buffers and forces passing punch-through pixels opaque. */
uint32_t kr_shade(uint32_t pcw, uint32_t tsp, uint32_t base, uint32_t offset, uint32_t texel);
uint32_t kr_blend(uint32_t tsp, uint32_t source, uint32_t destination);
int kr_punch(uint32_t color, uint32_t alpha_ref);

#endif
