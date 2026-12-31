/* Sprites above scale 1 keep the pixels they cover at scale 1 (runtime/play/kr_sprite.c). */
#include "kr_sprite.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int same(const kr_sprite_corner *a, const kr_sprite_corner *b) {
    return !memcmp(a, b, 3 * sizeof *a);
}

static int near(double a, double b, double tolerance) {
    return fabs(a - b) <= tolerance;
}

/* One triangle of an axis-aligned sprite from (x0, y0) to (x1, y1), q constant, the texture
 * from (u0, v0) to (u1, v1): its top-left, top-right and bottom-right corners. */
static void sprite(kr_sprite_corner c[3], double x0, double y0, double x1, double y1, double q,
                   double u0, double v0, double u1, double v1) {
    c[0] = (kr_sprite_corner){x0, y0, q, u0, v0};
    c[1] = (kr_sprite_corner){x1, y0, q, u1, v0};
    c[2] = (kr_sprite_corner){x1, y1, q, u1, v1};
}

/* Whether pixel centre p (along one axis) lies in [low, high), as the rasteriser counts it. */
static int covers(double low, double high, double p) {
    return p >= low && p < high;
}

static void test_whole_pixels_stay(void) {
    kr_sprite_corner in[3], out[3];
    sprite(in, 106, 125, 212, 225, 7, 0, 0, 1, 1);
    memset(out, 0xA5, sizeof out);
    assert(kr_sprite_snap(in, 0.0, 1, out) && same(in, out));      /* bit for bit */
    sprite(in, 10.5, 20.5, 30.5, 40.5, 1, 0.25, 0.5, 0.75, 1);       /* half-pixel offset off: edges on .5 */
    assert(kr_sprite_snap(in, 0.5, 1, out) && same(in, out));
    sprite(in, 4, 8, 12, 16, 3.0, 0.1, 0.7, 0.3, 0.9);               /* q * u / q is not u in floating point */
    assert((3.0 * 0.1) / 3.0 != 0.1);
    assert(kr_sprite_snap(in, 0.0, 1, out) && same(in, out));
}

static void test_sliver(void) {
    /* Between two letters of Demolition's menu text: 0.4 pixels and no texels wide. It
     * covers no pixel centre at 640 x 480, and must cover none at any scale. */
    kr_sprite_corner in[3], out[3];
    sprite(in, 299.6, 308.0, 300.0, 337.6, 5120.099609, 0, 0, 0, 30.0 / 256);
    assert(kr_sprite_snap(in, 0.0, 1, out));
    assert(out[0].x == 300 && out[1].x == 300 && out[2].x == 300);  /* no width */
    assert(out[0].y == 308 && out[2].y == 338);
    for (unsigned k = 0; k < 3; k++) assert(out[k].u == 0 && out[k].q == in[k].q);
}

static void test_a_letter(void) {
    /* The 'e' of "Tatooine": nine texels drawn 8.6 pixels wide, thirty drawn 29.6 high. It
     * covers pixels 258 to 266 and rows 308 to 337, so its corners move to 267 and 338, and
     * the texture runs on at the same rate. */
    kr_sprite_corner in[3], out[3];
    sprite(in, 258.0, 308.0, 266.6, 337.6, 5120.099609, 94.0 / 256, 90.0 / 256, 103.0 / 256, 120.0 / 256);
    assert(kr_sprite_snap(in, 0.0, 1, out));
    assert(out[0].x == 258 && out[0].y == 308 && out[1].x == 267 && out[1].y == 308 && out[2].x == 267 && out[2].y == 338);
    assert(!memcmp(&out[0], &in[0], sizeof out[0]));                /* the corner that did not move */
    assert(near(out[1].u * 256, 94 + 9 * 9 / 8.6, 1e-9) && near(out[1].v * 256, 90, 1e-9));
    assert(near(out[2].u * 256, 94 + 9 * 9 / 8.6, 1e-9) && near(out[2].v * 256, 90 + 30 * 30 / 29.6, 1e-9));
    for (unsigned k = 0; k < 3; k++) assert(out[k].q == in[k].q || near(out[k].q, in[k].q, 1e-9));
    /* Untextured: the coordinates are carried, not evaluated. */
    assert(kr_sprite_snap(in, 0.0, 0, out));
    assert(out[1].x == 267 && out[1].u == in[1].u && out[2].v == in[2].v);
}

static void test_coverage(void) {
    /* For edges anywhere on a fine grid, and either bias: a pixel centre is inside the moved
     * sprite exactly when it is inside the sprite as given. */
    for (int bias2 = 0; bias2 < 2; bias2++) {
        double bias = bias2 * 0.5;
        for (int a = 0; a < 40; a++)
            for (int w = 1; w < 40; w++) {
                double x0 = 100 + a * 0.05, x1 = x0 + w * 0.05;
                kr_sprite_corner in[3], out[3];
                sprite(in, x0, 50, x1, 60, 2, 0, 0, 1, 1);
                assert(kr_sprite_snap(in, bias, 1, out));
                assert(out[0].x <= out[1].x);
                for (int k = 95; k < 110; k++) {
                    double centre = k + 0.5 - bias;
                    assert(covers(x0, x1, centre) == covers(out[0].x, out[1].x, centre));
                }
                /* and the moved edges are pixel edges */
                assert(out[0].x + bias == floor(out[0].x + bias) && out[1].x + bias == floor(out[1].x + bias));
            }
    }
}

static void test_planes(void) {
    /* A sprite whose depth changes across it: the moved triangle gives the same depth and
     * texture coordinates as the original wherever both are evaluated. */
    kr_sprite_corner in[3] = {{10.3, 20.7, 2.0, 0.1, 0.2}, {50.6, 21.2, 4.0, 0.9, 0.25}, {49.9, 60.4, 3.0, 0.85, 0.95}};
    kr_sprite_corner out[3];
    assert(kr_sprite_snap(in, 0.0, 1, out));
    double px = 35.25, py = 40.5;
    double value[2][3];
    for (int t = 0; t < 2; t++) {
        const kr_sprite_corner *c = t ? out : in;
        double area = (c[1].x - c[0].x) * (c[2].y - c[0].y) - (c[1].y - c[0].y) * (c[2].x - c[0].x);
        double wb = ((px - c[0].x) * (c[2].y - c[0].y) - (py - c[0].y) * (c[2].x - c[0].x)) / area;
        double wc = ((c[1].x - c[0].x) * (py - c[0].y) - (c[1].y - c[0].y) * (px - c[0].x)) / area;
        double w[3] = {1 - wb - wc, wb, wc};
        double q = w[0] * c[0].q + w[1] * c[1].q + w[2] * c[2].q;
        value[t][0] = q;
        value[t][1] = (w[0] * c[0].q * c[0].u + w[1] * c[1].q * c[1].u + w[2] * c[2].q * c[2].u) / q;
        value[t][2] = (w[0] * c[0].q * c[0].v + w[1] * c[1].q * c[1].v + w[2] * c[2].q * c[2].v) / q;
    }
    for (int i = 0; i < 3; i++) assert(near(value[0][i], value[1][i], 1e-9));
    assert(out[0].x == 10 && out[0].y == 21 && out[1].x == 51 && out[1].y == 21 && out[2].x == 50 && out[2].y == 60);
}

static void test_laid_out(void) {
    /* The left part of a picture on Demolition's loading page, 512 texels wide, which its right part follows at 512 */
    kr_sprite_corner in[3], out[3];
    sprite(in, 0, 0, 511.6, 223.6, 5120.0, 0, 0, 1, 0.875);
    for (int turn = 0; turn < 3; turn++) {                          /* from whichever corner it is told */
        assert(kr_sprite_is_laid_out(in));
        kr_sprite_corner first = in[0];
        in[0] = in[1], in[1] = in[2], in[2] = first;
    }
    kr_sprite_corner other[3] = {in[0], in[2], in[1]};              /* and in whichever direction */
    assert(kr_sprite_is_laid_out(other));
    assert(kr_sprite_snap(in, 0.0, 1, out));
    assert(out[1].x == 512 && out[2].x == 512 && out[2].y == 224 && out[0].x == 0);

    sprite(in, 0.25, 0, 511.6, 223.6, 5120.0, 0, 0, 1, 1);          /* what moves freely */
    assert(!kr_sprite_is_laid_out(in));
    sprite(in, 0, 7.5, 511.6, 223.6, 5120.0, 0, 0, 1, 1);
    assert(!kr_sprite_is_laid_out(in));
    sprite(in, 3, 7, 20.6, 30.6, 2.0, 0, 0, 1, 1);
    for (int k = 1; k < 3; k++) {                                   /* leans back a little */
        in[k].q = 2.0000001;
        assert(!kr_sprite_is_laid_out(in));
        in[k].q = 2.0;
    }
    kr_sprite_corner slanted[3] = {{3, 7, 2, 0, 0}, {20.6, 7, 2, 1, 0}, {20.5, 30.6, 2, 1, 1}};
    assert(!kr_sprite_is_laid_out(slanted));
    kr_sprite_corner flat[3] = {{3, 7, 2, 0, 0}, {20, 7, 2, 1, 0}, {40, 7, 2, 1, 1}};
    assert(!kr_sprite_is_laid_out(flat) || !kr_sprite_snap(flat, 0.0, 1, out));
    sprite(in, 3, 7, 20.6, 30.6, NAN, 0, 0, 1, 1);
    assert(!kr_sprite_is_laid_out(in));
}

static void test_refused(void) {
    kr_sprite_corner in[3], out[3], untouched[3];
    memset(out, 0x5A, sizeof out);
    memcpy(untouched, out, sizeof out);
    sprite(in, 10, 10, 10, 20, 1, 0, 0, 1, 1);                       /* no area */
    assert(!kr_sprite_snap(in, 0.0, 1, out) && !memcmp(out, untouched, sizeof out));
    sprite(in, 10, 10, 20, 20, NAN, 0, 0, 1, 1);
    in[0].x = NAN;
    assert(!kr_sprite_snap(in, 0.0, 1, out) && !memcmp(out, untouched, sizeof out));
    /* Depth that would fall to zero or below at a moved corner. */
    kr_sprite_corner steep[3] = {{10.2, 10.2, 1e-9, 0, 0}, {20.2, 10.2, 5.0, 1, 0}, {20.2, 20.2, 5.0, 1, 1}};
    assert(!kr_sprite_snap(steep, 0.0, 1, out) && !memcmp(out, untouched, sizeof out));
}

int main(void) {
    test_whole_pixels_stay();
    test_sliver();
    test_a_letter();
    test_coverage();
    test_planes();
    test_laid_out();
    test_refused();
    puts("Sprite coverage tests passed");
    return 0;
}
