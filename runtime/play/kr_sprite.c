/* Sprites above scale 1: the pixels a sprite covers at the console's resolution (kr_sprite.h).
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_sprite.h"

#include <math.h>

/* Pixel k's centre is at k + 0.5 - bias in vertex coordinates. An edge at x is passed by the
 * centres from pixel ceil(x + bias - 0.5) on, an edge exactly on a centre counting as passed,
 * as the rasteriser counts the left and top edges. So the edge moves to that pixel's own
 * edge, ceil(x + bias - 0.5) - bias. */
static double snap(double x, double bias) {
    return ceil(x + bias - 0.5) - bias;
}

int kr_sprite_is_laid_out(const kr_sprite_corner in[3]) {
    if (in[0].q != in[1].q || in[0].q != in[2].q) return 0;
    double left = fmin(in[0].x, fmin(in[1].x, in[2].x)), top = fmin(in[0].y, fmin(in[1].y, in[2].y));
    if (left != floor(left) || top != floor(top)) return 0;
    for (unsigned k = 0; k < 3; k++) {              /* One corner is above or below a second one, and beside the third. */
        const kr_sprite_corner *a = &in[k], *b = &in[(k + 1) % 3], *c = &in[(k + 2) % 3];
        if ((a->x == b->x && a->y == c->y) || (a->x == c->x && a->y == b->y)) return 1;
    }
    return 0;
}

int kr_sprite_snap(const kr_sprite_corner in[3], double bias, int textured, kr_sprite_corner out[3]) {
    const kr_sprite_corner *a = &in[0], *b = &in[1], *c = &in[2];
    double area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
    if (!isfinite(area) || area == 0) return 0;
    kr_sprite_corner moved[3];
    for (unsigned k = 0; k < 3; k++) {
        double x = snap(in[k].x, bias), y = snap(in[k].y, bias);
        moved[k] = in[k];
        if (x == in[k].x && y == in[k].y) continue;
        /* q, u*q and v*q are planes in screen space (the reference's sprite set-up evaluates
         * the fourth corner from them the same way). */
        double wb = ((x - a->x) * (c->y - a->y) - (y - a->y) * (c->x - a->x)) / area;
        double wc = ((b->x - a->x) * (y - a->y) - (b->y - a->y) * (x - a->x)) / area;
        double wa = 1 - wb - wc;
        double q = wa * a->q + wb * b->q + wc * c->q;
        if (!(q > 0) || !isfinite(q)) return 0;
        moved[k].x = x;
        moved[k].y = y;
        moved[k].q = q;
        if (textured) {
            moved[k].u = (wa * a->q * a->u + wb * b->q * b->u + wc * c->q * c->u) / q;
            moved[k].v = (wa * a->q * a->v + wb * b->q * b->v + wc * c->q * c->v) / q;
            if (!isfinite(moved[k].u) || !isfinite(moved[k].v)) return 0;
        }
    }
    for (unsigned k = 0; k < 3; k++) out[k] = moved[k];
    return 1;
}
