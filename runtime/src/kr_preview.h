/* Private types for the opt-in tile-accelerator preview.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_PREVIEW_H
#define KR_PREVIEW_H

#include <stddef.h>
#include <stdint.h>

/* One complete TA parameter, in host word order. Count is 8 or 16.
 * list is the latched list number, independent of each PCW's list bits. */
typedef struct {
    uint32_t data[16];
    unsigned count, list;
} kr_parameter;

typedef struct {
    const kr_parameter *parameters;
    size_t count;
} kr_segment;

#define KR_NO_SEGMENT 255u
#define KR_MAX_SEGMENTS 8u

/* In array order, including multiple visits to a tile. segment[i] is
 * KR_NO_SEGMENT for an empty pointer. Tile coordinates start at zero. */
typedef struct {
    unsigned x, y, clear_z, flush, presort;
    uint8_t segment[5];
} kr_region;

typedef struct {
    unsigned width, height;   /* full grid in pixels */
    unsigned segment_count;
    kr_segment segments[KR_MAX_SEGMENTS];
    const kr_region *regions;
    size_t region_count;
} kr_scene;

typedef struct {
    double x, y, q, u, v;    /* screen position, reciprocal depth, ordinary UV */
    uint32_t base, offset;   /* 0xAARRGGBB before interpolation */
} kr_vertex;

typedef struct {
    kr_vertex v[3];          /* winding corrected, last vertex gives flat color */
    uint32_t pcw, isp, tsp, tcw;
    unsigned list;           /* 0 opaque, 2 translucent, 4 punch-through */
    unsigned xmin, ymin, xmax, ymax; /* inclusive user clip in tiles */
} kr_triangle;

#endif
