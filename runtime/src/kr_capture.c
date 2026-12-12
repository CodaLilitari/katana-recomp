/* Connect the diagnostic rasterizer to a trace build. System Architecture
 * pp. 100-101, 345-349, 353, 361-366. Read VRAM during STARTRENDER, before
 * later texture or palette uploads. Keep the result out of guest memory.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_capture.h"
#ifdef KR_TRACE

#include "kr/kr.h"
#include "kr_raster.h"
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

uint32_t *kr_holly_ptr(uint32_t phys);
uint8_t *kr_vram_ptr(void);

kr_recorder *kr_capture;
static struct {
    uint32_t target, alpha_ref, half_offset;
    int rgb;
    uint64_t cycle;
    unsigned width, height, segments, regions;
    uint32_t *pixels;
    kr_raster_stats stats;
    const char *error;
} preview;

int kr_capture_configure(uint32_t request, int rgb) {
    if (!request) return !rgb;
    kr_capture = kr_recorder_create();
    if (!kr_capture) return 0;
    preview.target = request;
    preview.rgb = rgb;
    preview.error = "not_reached";
    /* These defaults affect the preview only. A guest write of zero
     * overrides either one, unlike using zero as a sentinel. */
    preview.alpha_ref = 255;
    preview.half_offset = 7;
    return 1;
}

static uint32_t *reg32(uint32_t offset) {
    return kr_holly_ptr(0x005F8000u + offset);
}

void kr_capture_write(uint32_t address, uint32_t value) {
    if (address == 0x005F811Cu) preview.alpha_ref = value & 255u;
    if (address == 0x005F8080u) preview.half_offset = value & 7u;
}

static double finite_float(uint32_t bits) {
    return (bits & 0x7F800000u) == 0x7F800000u ? 0 : kr_bits_f(bits);
}

static void capture(void) {
    uint8_t *vram = kr_vram_ptr();
    const kr_scene *scene = kr_scene_select(kr_capture, vram, 8u << 20,
        *reg32(0x2C), *reg32(0x7C), *reg32(0x98), &preview.error);
    if (!scene) return;
    /* The recorder can exercise the full bit fields in isolation. On
     * hardware the legal maximum tile indices are 39 and 14 (p. 363). */
    if (scene->width > 1280 || scene->height > 480) {
        preview.error = "tile_grid";
        return;
    }

    kr_triangle plane;
    uint32_t tag = *reg32(0x8C);
    if (tag && !kr_decode_background(vram, 8u << 20, *reg32(0x20), tag, &plane)) {
        preview.error = "background_tag";
        return;
    }
    uint32_t x = *reg32(0x68), y = *reg32(0x6C);
    kr_raster_state state = {
        .sampler = {
            .texture = {vram, 8u << 20, reg32(0x1000), 1024, *reg32(0xE4), *reg32(0x108)},
            .half_offset = preview.half_offset,
            .fog_ram = *reg32(0xB0), .fog_vert = *reg32(0xB4), .fog_density = *reg32(0xB8),
            .clamp_min = *reg32(0xC0), .clamp_max = *reg32(0xBC)
        },
        .cull = finite_float(*reg32(0x78) & 0x7FFFFFFFu),
        .background_q = finite_float(*reg32(0x88) & 0xFFFFFFF0u),
        .background = 0xFF000000u, .plane = tag ? &plane : NULL, .alpha_ref = preview.alpha_ref,
        .xmin = x & 2047u, .xmax = (x >> 16) & 2047u,
        .ymin = y & 1023u, .ymax = (y >> 16) & 1023u
    };
    memcpy(state.sampler.fog_table, reg32(0x200), sizeof state.sampler.fog_table);

    preview.width = scene->width;
    preview.height = scene->height;
    preview.segments = scene->segment_count;
    preview.regions = (unsigned)scene->region_count;
    size_t count = (size_t)scene->width * scene->height;
    preview.pixels = malloc(count * sizeof *preview.pixels);
    if (!preview.pixels) {
        preview.error = "allocation";
        return;
    }
    if (!kr_rasterize(scene, &state, preview.pixels, count, &preview.stats, &preview.error)) {
        free(preview.pixels);
        preview.pixels = NULL;
    }
}

void kr_capture_render(uint64_t request, int incomplete) {
    if (request != preview.target) return;
    preview.cycle = kr_cycles;
    /* Only invalidate the in-flight scene. A prior completed submission
     * in another buffer can still be the one selected for this request. */
    if (incomplete) kr_scene_submit(kr_capture, NULL, 0, 0);
    capture();
    kr_recorder_free(kr_capture);
    kr_capture = NULL;
}

/* The ordinary trace reports counters and an FNV-1a fingerprint of RGB
 * bytes only. An explicit opt-in sends an image to stdout at a clean stop.
 * The runtime never opens an output path on the user's behalf. */
static int output(void) {
    uint64_t hash = UINT64_C(14695981039346656037);
    if (preview.rgb) {
#ifdef _WIN32
        if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 0;
#elif defined(SIGPIPE)
        /* Final output, immediately before exit. Report a closed pipe
         * through the same status as a failed file write. */
        if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) return 0;
#endif
        if (fprintf(stdout, "P6\n%u %u\n255\n", preview.width, preview.height) < 0) return 0;
    }
    for (unsigned y = 0; y < preview.height; y++) {
        uint8_t row[3 * 2048];
        for (unsigned x = 0; x < preview.width; x++) {
            uint32_t c = preview.pixels[y * preview.width + x];
            row[x*3] = (uint8_t)(c >> 16);
            row[x*3+1] = (uint8_t)(c >> 8);
            row[x*3+2] = (uint8_t)c;
        }
        for (unsigned i = 0; i < preview.width * 3; i++)
            hash = (hash ^ row[i]) * UINT64_C(1099511628211);
        if (preview.rgb && fwrite(row, 3, preview.width, stdout) != preview.width) return 0;
    }
    if (preview.rgb && fflush(stdout)) return 0;

    const kr_raster_stats *s = &preview.stats;
    const kr_geometry_stats *g = &s->geometry;
    fprintf(stderr, "katana-recomp: preview request=%u cycle=%" PRIu64
            " width=%u height=%u segments=%u regions=%u triangles=%u sprites=%u"
            " modifiers=%u invalid=%u dropped=%u dual=%u culled=%u offscreen=%u"
            " tested=%" PRIu64 " covered=%" PRIu64 " bad_q=%" PRIu64
            " depth_fail=%" PRIu64 " alpha_fail=%" PRIu64 " sampled=%" PRIu64
            " missing=%" PRIu64 " writes=%" PRIu64 " sorted=%" PRIu64
            " touched=%u nonblack=%u rgb_fnv64=%016" PRIx64 "\n",
            preview.target, preview.cycle, preview.width, preview.height,
            preview.segments, preview.regions, g->triangles, g->sprites, g->modifiers,
            g->invalid, g->dropped, g->dual, s->culled, s->offscreen, s->tested,
            s->covered, s->bad_q, s->depth_fail, s->alpha_fail, s->sampled,
            s->missing, s->writes, s->sorted, s->touched, s->nonblack, hash);
    return 1;
}

int kr_capture_report(void) {
    if (!preview.target) return 1;
    kr_recorder_free(kr_capture);
    kr_capture = NULL;
    if (!preview.error && !output()) preview.error = "output";
    free(preview.pixels);
    preview.pixels = NULL;
    if (preview.error)
        fprintf(stderr, "katana-recomp: preview request=%u error=%s\n", preview.target, preview.error);
    return !preview.error;
}

#endif
