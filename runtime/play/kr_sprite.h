/* Sprites above scale 1: the pixels a sprite covers at the console's resolution (kr_gl.c).
 *
 * Games draw text and other flat art as sprites, often at fractional positions and sizes.
 * At the console's resolution a pixel shows a sprite only when its centre lies inside it, so
 * a sprite's edge can fall between centres, and a sliver less than a pixel wide can cover no
 * centre at all and draw nothing. Drawn at a higher resolution the same sprite covers more:
 * a thin line where a sliver is, and half-pixel fringes at fractional edges.
 * kr_sprite_snap moves a sprite triangle's corners to the scale-1 pixel edges around the
 * centres it covers, so that at any scale it covers what it covers at scale 1, with its
 * depth and texture coordinates evaluated from its own planes at the moved corners.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_SPRITE_H
#define KR_SPRITE_H

typedef struct {
    double x, y;            /* in the tile accelerator's pixels, as the vertices give them */
    double q;               /* 1/w */
    double u, v;
} kr_sprite_corner;

/* Is the triangle half of a rectangle that lies flat on the screen, its left upper corner on a
 * whole pixel? Games lay out pictures, letters and dark boxes like this, as sprites or as
 * ordinary polygons, and those want the same. What moves freely is hardly ever on one, and
 * would only move in larger steps. */
int kr_sprite_is_laid_out(const kr_sprite_corner in[3]);

/* bias: what the renderer adds to positions before drawing, 0 or 0.5 (the half-pixel
 * offset). textured: u and v are evaluated as well; otherwise they are copied. A corner
 * that does not move is copied as it is. Returns 0, writing nothing, when the triangle has
 * no area, or a moved corner would have no valid depth. */
int kr_sprite_snap(const kr_sprite_corner in[3], double bias, int textured, kr_sprite_corner out[3]);

#endif
