/* Software preview texture filtering and color operations.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_SAMPLE_H
#define KR_SAMPLE_H

#include "kr/kr_texture.h"

typedef struct {
    kr_texture_source texture;
    uint32_t half_offset;
    uint32_t fog_ram, fog_vert, fog_density, clamp_min, clamp_max;
    uint32_t fog_table[128];
} kr_sampler;

/* Projected, normalized UV at the largest mip level. No output on failure. */
int kr_sample(const kr_sampler *s, uint32_t tsp, uint32_t tcw, double u, double v,
              uint32_t *argb);

/* Apply optional clamp and fog to a shaded fragment, prior to accumulation. */
uint32_t kr_fog(const kr_sampler *s, uint32_t tsp, uint32_t shaded, uint32_t offset, double q);

#endif
