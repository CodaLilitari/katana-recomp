/* Synthetic TA scene checks. Use known geometry, colors and depth planes.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr_raster.h"

#include <assert.h>
#include <float.h>
#include <stdio.h>
#include <string.h>

const kr_fn_entry kr_fn_table[] = {{0, 0}}, kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 0, kr_continuation_count = 0;

#define WHITE   0xFFFFFFFFu
#define BLACK   0xFF000000u
#define RED     0xFFFF0000u
#define GREEN   0xFF00FF00u
#define BLUE    0xFF0000FFu
#define WRITE   0x20900000u /* replace, no fog, enable alpha */
#define ALWAYS  0xE0000000u
#define GREATER 0x80000000u
#define NO_Z    0x04000000u
#define EOS     0xF0000000u
#define VERTEX  0xE0000000u
#define GROUP   0x00800000u

static kr_raster_state state;
static kr_parameter data[2][512];
static kr_region regions[2];
static kr_scene scene;
static kr_raster_stats stats;
static unsigned part;
static uint32_t image[2048];
static const char *error;

static void reset(void) {
    part = 0;
    regions[0] = (kr_region){.clear_z = 1, .flush = 1, .presort = 1};
    regions[1] = regions[0];
    scene = (kr_scene){.width = 32, .height = 32, .segments = {{data[0], 0}, {data[1], 0}},
                       .segment_count = 1, .regions = regions, .region_count = 1};
    state = (kr_raster_state){.background = BLACK, .alpha_ref = 128, .xmax = 63, .ymax = 31};
    state.sampler.half_offset = 7;
}

static void push(kr_parameter p) {
    size_t n = scene.segments[part].count++;
    assert(n < 512);
    data[part][n] = p;
}

static void header(unsigned list, uint32_t flags, uint32_t isp, uint32_t tsp, uint32_t tcw) {
    push((kr_parameter){.data = {0x80000000u | GROUP | flags, isp, tsp, tcw},
                        .count = 8, .list = list});
}

static uint32_t bits(float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    return v;
}

static void vertex(uint32_t pcw, float x, float y, float q, uint32_t base) {
    push((kr_parameter){.data = {pcw, bits(x), bits(y), bits(q), bits(x/32), bits(y/32), base},
                        .count = 8});
}

static void quad(float left, float right, uint32_t col) {
    vertex(VERTEX, 0, 0, left, col);
    vertex(VERTEX, 32, 0, right, col);
    vertex(VERTEX, 0, 32, left, col);
    vertex(EOS, 32, 32, right, col);
}

static int render(void) {
    return kr_rasterize(&scene, &state, image, 2048, &stats, &error);
}

static void check(void) {
    assert(render() && !error);
    assert(stats.covered == stats.writes + stats.depth_fail + stats.bad_q +
           stats.missing + stats.alpha_fail);
    assert(stats.touched <= scene.width * scene.height && stats.touched <= stats.writes);
    assert(!stats.geometry.invalid);
}

static void coverage(void) {
    reset();
    header(0, 0, ALWAYS | (2u << 27), WRITE, 0);
    vertex(VERTEX, 0, 0, 1, BLUE);
    vertex(VERTEX, 32, 0, 1, BLUE);
    vertex(VERTEX, 0, 32, 1, RED);
    vertex(EOS, 32, 32, 1, GREEN);
    check();
    assert(stats.geometry.triangles == 2 && stats.touched == 1024 && stats.writes == 1024);
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++)
            assert(image[32*y+x] == (x+y < 31 ? RED : GREEN));
    state.sampler.half_offset = 0;
    check();
    assert(stats.writes == 1024 && image[31] == RED && image[63] == GREEN);
    state.xmin = 10; state.xmax = 12;
    state.ymin = 15; state.ymax = 16;
    check();
    assert(stats.touched == 6 && image[0] == BLACK && image[15*32+10] == RED);
    state.cull = 1025;
    check();
    assert(stats.culled == 2 && stats.writes == 0 && stats.nonblack == 0);

    reset();
    header(0, 0, ALWAYS, WRITE, 0);
    vertex(VERTEX, -FLT_MAX, -FLT_MAX, 1, WHITE);
    vertex(VERTEX, FLT_MAX, -FLT_MAX, 1, WHITE);
    vertex(EOS, 0, FLT_MAX, 1, WHITE);
    check();
    assert(stats.touched == 1024 && stats.nonblack == 1024);
    quad(0, 0, WHITE);
    check();
    assert(stats.bad_q == 1024);

    reset();
    header(0, 0, ALWAYS, WRITE, 0);
    vertex(VERTEX, 0x1p60f, 0x1p60f, 1, BLUE);
    vertex(VERTEX, 0, 32, 1, BLUE);
    vertex(EOS, 32, 0, 1, RED);
    check();
    assert(stats.touched == 528 && !stats.culled && image[31*32+31] == RED);
}

static void perspective(void) {
    /* When the third vertex is extremely close to the camera its weight
     * must still be exactly zero along the opposite edge. */
    reset();
    header(0, 2, ALWAYS, WRITE, 0);
    vertex(VERTEX, 0.5f, 0.5f, 1, RED);
    vertex(VERTEX, 32.5f, 0.5f, 1, RED);
    vertex(EOS, 0.5f, 32.5f, 0x1p60f, BLUE);
    check();
    assert(stats.touched == 528 && !stats.bad_q);
    for (unsigned i = 0; i < 32; ++i) assert(image[i] == RED);
    assert(image[32] == BLUE);

    reset();
    header(0, 2, ALWAYS, WRITE, 0);
    vertex(VERTEX, 0, 0, 1, RED);
    vertex(VERTEX, 2, 0, 2, GREEN);
    vertex(EOS, 0, 2, 4, BLUE);
    check();
    /* (0.5,0.5) has screen weights 1/2,1/4,1/4. Multiply by 1,2,4
     * and renormalize for the projected color weights 1/4,1/4,1/2. */
    assert(stats.touched == 1 && image[0] == 0xFF404080u);

    reset();
    uint8_t tex[64] = {0};
    uint32_t pal[2] = {RED, BLUE};
    state.sampler.texture = (kr_texture_source){tex, sizeof tex, pal, 2, 0, 3};
    header(0, 8, ALWAYS, WRITE, 6u << 27);
    vertex(VERTEX, 0, 0, 1, WHITE);
    vertex(VERTEX, 2, 0, 4, WHITE);
    vertex(EOS, 0, 2, 1, WHITE);
    data[0][2].data[4] = bits(0.5f);
    for (unsigned i = 1; i <= 3; ++i) data[0][i].data[5] = 0;
    /* u = (1/4 * 4 * 0.5) / (3/4 + 1) = 2/7, so pick texel (2,0).
     * Linear interpolation in screen space would select (1,0). */
    tex[4] = 1;
    check();
    assert(stats.sampled == 1 && image[0] == BLUE);
    state.sampler.texture.vram_size = 4;
    check();
    assert(stats.missing == 1 && !stats.writes && image[0] == BLACK);
}

static void depth_and_punch(void) {
    /* A half-pixel change in the FPU moves the first depth test across
     * the background. The TSP offset must not affect that test. */
    reset();
    state.background_q = 1.015625;
    header(0, 0, GREATER, WRITE, 0);
    quad(1, 3, RED);
    for (unsigned half = 0; half < 4; ++half) {
        state.sampler.half_offset = half;
        check();
        assert(stats.depth_fail == ((half & 1) ? 0 : 32));
    }

    reset();
    header(0, 0, GREATER, WRITE, 0);
    quad(1, 1, RED);
    header(4, 0, 0, WRITE, 0);  /* depth mode overridden */
    quad(3, 3, 0x7F00FF00u);
    header(2, 0, GREATER, WRITE, 0);
    quad(2, 2, BLUE);
    check();
    assert(stats.alpha_fail == 1024 && stats.depth_fail == 0 && image[0] == BLUE);
    state.alpha_ref = 127;
    check();
    assert(!stats.alpha_fail && stats.depth_fail == 1024 && image[0] == GREEN);
    data[0][5].data[1] = NO_Z;
    check();
    assert(!stats.alpha_fail && !stats.depth_fail && image[0] == BLUE);
    data[0][5].data[1] = 0;
    regions[0].segment[4] = KR_NO_SEGMENT;
    check();
    assert(image[0] == BLUE && stats.writes == 2048);
}

static void blending(void) {
    reset();
    /* Later constant-q blue intersects earlier red. Opaque replacement
     * blend factors make the nearer result unambiguous. */
    header(2, 0, ALWAYS | NO_Z, WRITE, 0);
    quad(1, 3, RED);
    quad(2, 2, BLUE);
    check();
    assert(!stats.sorted && image[0] == BLUE && image[31] == BLUE);
    regions[0].presort = 0;
    check();
    assert(stats.sorted == 2048);
    for (unsigned i = 0; i < 1024; ++i)
        assert(image[i] == (i % 32 < 16 ? BLUE : RED));
    quad(2, 2, GREEN);
    check();
    assert(image[0] == GREEN && image[31] == RED);

    reset();
    header(0, 0, ALWAYS, WRITE, 0);
    quad(1, 1, BLUE);
    header(2, 0, ALWAYS, WRITE | (1u << 24), 0);
    quad(1, 1, 0x80FF0000u);
    header(2, 0, ALWAYS, 0x96900000u, 0); /* secondary source over primary */
    quad(1, 1, GREEN);
    check();
    assert((image[0] & 0xFFFFFFu) == 0x80007Fu);
}

static void regions_and_limits(void) {
    reset();
    scene.segment_count = 2;
    scene.region_count = 2;
    regions[0].flush = 0;
    regions[1].clear_z = 0;
    regions[1].segment[0] = 1;
    header(0, 0, GREATER, WRITE, 0);
    quad(2, 2, RED);
    part = 1;
    header(0, 0, GREATER, WRITE, 0);
    quad(1, 1, GREEN);
    check();
    assert(stats.depth_fail == 1024 && image[3] == RED);
    regions[1].clear_z = 1;
    check();
    assert(!stats.depth_fail && image[3] == GREEN);

    regions[1].flush = 0;
    assert(!render() && !strcmp(error, "unflushed_tile"));
    regions[1].flush = 1;
    regions[1].x = 1;
    assert(!render() && !strcmp(error, "tile_bounds"));
    scene.width = 64;
    assert(!render() && !strcmp(error, "tile_order"));
    regions[0].flush = 1;
    regions[1].segment[0] = 2;
    assert(!render() && !strcmp(error, "invalid_segment"));
    assert(!kr_rasterize(&scene, &state, image, 2047, &stats, &error));
    assert(!kr_rasterize(&scene, &state, image, 2048, &stats, NULL));

    reset();
    regions[0].presort = 0;
    header(2, 0, ALWAYS, WRITE, 0);
    for (unsigned i = 0; i < 64; i++) quad(1, 1, RED);
    check();
    assert(stats.sorted == 65536);
    quad(1, 1, RED);
    assert(!render() && !strcmp(error, "fragment_limit"));
}

static void user_clip(void) {
    reset();
    scene.width = 64;
    scene.region_count = 2;
    regions[0].x = 1;
    push((kr_parameter){.data = {0x20000000u,0,0,0,1,0,1,0}, .count = 8});
    header(0, 2u << 16, ALWAYS, WRITE, 0);
    vertex(VERTEX, 0, 0, 1, GREEN);
    vertex(VERTEX, 64, 0, 1, GREEN);
    vertex(VERTEX, 0, 32, 1, GREEN);
    vertex(EOS, 64, 32, 1, GREEN);
    check();
    assert(stats.writes == 1024 && image[0] == BLACK && image[32] == GREEN);
    data[0][1].data[0] &= ~GROUP;
    data[0][1].data[0] |= 1u << 16;
    check();
    assert(stats.writes == 1024 && image[0] == GREEN && image[32] == BLACK);
}

static void background_plane(void) {
    reset();
    kr_triangle plane = {.pcw = 2, .tsp = WRITE, .v = {
        {.q = 1, .base = BLACK}, {.x = 32, .q = 1, .base = RED},
        {.y = 32, .q = 1, .base = GREEN}}};
    state.plane = &plane;
    state.background_q = 0.25;
    header(0, 0, GREATER, WRITE, 0);
    quad(0.125f, 0.125f, BLUE);
    check();
    assert(stats.touched == 0 && stats.depth_fail == 1024);
    assert(image[0] == 0xff040400 && image[1023] == 0xfffbfb00);
    /* Past the third edge, the plane still fills the tile. */
    plane.pcw = 0;
    check();
    assert(!stats.writes && image[1023] == GREEN);
    plane.pcw = 8;
    plane.tcw = 6u << 27;
    assert(!render() && !strcmp(error, "background_sample"));
    uint8_t tex[64] = {0};
    uint32_t pal[2] = {GREEN, RED};
    state.sampler.texture = (kr_texture_source){tex, sizeof tex, pal, 2, 0, 3};
    tex[4] = 1;
    plane.v[1].u = 1;
    check();
    assert(image[0] == GREEN && image[9] == RED);
    assert(stats.sampled == 0 && stats.covered == 1024);
    plane.v[1].x = 0;
    assert(!render() && !strcmp(error, "background_area"));

    /* At the upper edge, large opposing contributions cancel. The
     * small positive depth of the second vertex must survive. */
    reset();
    plane = (kr_triangle){.tsp = WRITE, .v = {
        {.x = 0.5, .y = 31.5, .q = 1}, {.x = 0.5, .y = 0.5, .q = 0x1p-60},
        {.x = 31.5, .y = 31.5, .q = 1, .base = BLUE}}};
    state.plane = &plane;
    check();
    assert(image[31] == BLUE && !stats.writes && stats.nonblack == 1024);
}

int main(void) {
    background_plane();
    coverage();
    perspective();
    depth_and_punch();
    blending();
    regions_and_limits();
    user_clip();
    puts("Software tile raster tests passed");
    return 0;
}
