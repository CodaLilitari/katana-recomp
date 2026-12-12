/* Private polygon decoder for the TA preview.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_GEOMETRY_H
#define KR_GEOMETRY_H

#include "kr_preview.h"

typedef struct {
    unsigned triangles; /* successful callbacks, including sprite triangles */
    unsigned sprites;   /* sprite records emitted as two triangles */
    unsigned modifiers; /* modifier vertex records skipped */
    unsigned invalid;   /* malformed parameters, including singular sprites */
    unsigned dropped;   /* short or unterminated polygon strips */
    unsigned dual;      /* two-volume headers decoded using area 0 */
} kr_geometry_stats;

/* Add three projected terms without losing a small contribution when
 * the larger two cancel, including extrapolation outside the triangle. */
double kr_plane_sum(double x, double y, double z);

/* tri is valid only during the call. Return 1 to continue or 0 to abort. */
typedef int (*kr_emit_triangle)(void *opaque, const kr_triangle *tri);

/* Read a single-volume background plane from the 32-bit VRAM aperture.
 * For a nonzero ISP_BACKGND_T return 1 on a valid packed-color record.
 * Zero is reserved for callers that supply a software clear color. */
int kr_decode_background(const uint8_t *vram, size_t size, uint32_t base,
                         uint32_t tag, kr_triangle *out);

/* Decode an immutable segment, resetting stats on entry. Invalid parameters
 * are counted and skipped. Returns 0 for invalid arguments or an aborted
 * callback. A segment with no triangles is still a successful decode. */
int kr_decode_segment(const kr_segment *segment, kr_emit_triangle emit, void *opaque,
                      kr_geometry_stats *stats);

#endif
