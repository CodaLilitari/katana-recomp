/* Private diagnostic software rendering API.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_RASTER_H
#define KR_RASTER_H

#include "kr_geometry.h"
#include "kr_sample.h"

typedef struct {
    kr_sampler sampler;
    double cull, background_q;
    uint32_t background, alpha_ref;
    const kr_triangle *plane; /* NULL selects the solid background value */
    unsigned xmin, ymin, xmax, ymax; /* inclusive framebuffer clip */
} kr_raster_state;

typedef struct {
    kr_geometry_stats geometry;
    unsigned culled, offscreen, touched, nonblack;
    uint64_t tested, covered, bad_q, depth_fail, alpha_fail;
    uint64_t sampled, missing, writes, sorted;
} kr_raster_stats;

/* Render one selected submission into a separate host ARGB buffer in
 * top-down order. capacity is in pixels. Ignore the output on failure.
 * The immutable scene and texture sources must remain valid throughout. */
int kr_rasterize(const kr_scene *scene, const kr_raster_state *state,
                 uint32_t *argb, size_t capacity, kr_raster_stats *stats, const char **error);

#endif
