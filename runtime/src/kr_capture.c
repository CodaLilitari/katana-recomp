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
typedef struct {
    uint32_t target;
    uint64_t cycle;
    unsigned width, height, segments, regions;
    uint32_t *pixels;
    kr_raster_stats stats;
    const char *error;
} preview_frame;

static struct {
    preview_frame frames[KR_MAX_PREVIEWS];
    unsigned count, next;
    uint32_t alpha_ref, half_offset;
    int rgb;
    FILE *pictures;
    uint32_t textures_from, textures_to;            /* on the 64-bit path */
    uint32_t shown;                                 /* the picture of which every word is written */
} batch;

/* These defaults affect the preview only. A guest write of zero
 * overrides either one, unlike using zero as a sentinel. */
static int start(void) {
    if (kr_capture) return 1;
    batch.alpha_ref = 255;
    batch.half_offset = 7;
    return (kr_capture = kr_recorder_create()) != NULL;
}

int kr_capture_configure(const uint32_t *requests, unsigned count, int rgb) {
    if (!count) return !rgb;
    if (count > KR_MAX_PREVIEWS || !requests) return 0;
    if (!start()) return 0;
    batch.count = count;
    batch.rgb = rgb;
    for (unsigned i = 0; i < count; ++i) {
        batch.frames[i].target = requests[i];
        batch.frames[i].error = "not_reached";
    }
    return 1;
}

static uint32_t *reg32(uint32_t offset) {
    return kr_holly_ptr(0x005F8000u + offset);
}

void kr_capture_write(uint32_t address, uint32_t value) {
    if (address == 0x005F811Cu) batch.alpha_ref = value & 255u;
    if (address == 0x005F8080u) batch.half_offset = value & 7u;
}

static double finite_float(uint32_t bits) {
    return (bits & 0x7F800000u) == 0x7F800000u ? 0 : kr_bits_f(bits);
}

static void capture(preview_frame *frame, int incomplete) {
    uint8_t *vram = kr_vram_ptr();
    const kr_scene *scene = kr_scene_select(kr_capture, vram, 8u << 20,
        *reg32(0x2C), *reg32(0x7C), *reg32(0x98), incomplete, &frame->error);
    if (!scene) return;
    /* The recorder can exercise the full bit fields in isolation. On
     * hardware the legal maximum tile indices are 39 and 14 (p. 363). */
    if (scene->width > 1280 || scene->height > 480) {
        frame->error = "tile_grid";
        return;
    }

    kr_triangle plane;
    uint32_t tag = *reg32(0x8C);
    if (tag && !kr_decode_background(vram, 8u << 20, *reg32(0x20), tag, &plane)) {
        frame->error = "background_tag";
        return;
    }
    uint32_t x = *reg32(0x68), y = *reg32(0x6C);
    kr_raster_state state = {
        .sampler = {
            .texture = {vram, 8u << 20, reg32(0x1000), 1024, *reg32(0xE4), *reg32(0x108)},
            .half_offset = batch.half_offset,
            .fog_ram = *reg32(0xB0), .fog_vert = *reg32(0xB4), .fog_density = *reg32(0xB8),
            .clamp_min = *reg32(0xC0), .clamp_max = *reg32(0xBC)
        },
        .cull = finite_float(*reg32(0x78) & 0x7FFFFFFFu),
        .background_q = finite_float(*reg32(0x88) & 0xFFFFFFF0u),
        .background = 0xFF000000u, .plane = tag ? &plane : NULL, .alpha_ref = batch.alpha_ref,
        .xmin = x & 2047u, .xmax = (x >> 16) & 2047u,
        .ymin = y & 1023u, .ymax = (y >> 16) & 1023u
    };
    memcpy(state.sampler.fog_table, reg32(0x200), sizeof state.sampler.fog_table);

    frame->width = scene->width;
    frame->height = scene->height;
    frame->segments = scene->segment_count;
    frame->regions = (unsigned)scene->region_count;
    size_t count = (size_t)scene->width * scene->height;
    frame->pixels = malloc(count * sizeof *frame->pixels);
    if (!frame->pixels) {
        frame->error = "allocation";
        return;
    }
    if (!kr_rasterize(scene, &state, frame->pixels, count, &frame->stats, &frame->error)) {
        free(frame->pixels);
        frame->pixels = NULL;
    }
}

/* ---- every picture as a line ------------------------------------------------------------------------ */

static uint64_t digest(uint64_t h, const void *data, size_t bytes) {
    const uint8_t *p = data;
    for (size_t i = 0; i < bytes; ++i) h = (h ^ p[i]) * UINT64_C(1099511628211);
    return h;
}
#define NOTHING_YET UINT64_C(14695981039346656037)

/* Which of a parameter's words mean something, a bit for each (System Architecture, section 3.7.5). A game leaves whatever there was in
 * the others. */
static unsigned words_that_count(const kr_parameter *p) {
    uint32_t pcw = p->data[0];
    int textured = (pcw & 8u) != 0;
    unsigned colours = pcw >> 4 & 3u;
    switch (pcw >> 29) {
    case 0: return 0x01u;                           /* the end of a list */
    case 1: return 0xF1u;                           /* in which tiles it shows */
    case 4:
        if (p->list == 1 || p->list == 3) return 0x03u;
        if (p->count == 16) return 0xFFFFu;
        return 0x07u | (textured ? 0x08u : 0) | (colours == 2 || pcw & 0x40u ? 0xF0u : 0);
    case 5: return 0x17u | (textured ? 0x28u : 0);
    default: return 0xFFFFu;
    }
}

/* What was sent, in how many passes, and for each if it begins with new depths and if it is sorted. Which lists have a place
 * in the region array while nothing was sent for them is not looked at: nothing comes of it. */
static uint64_t digest_of_lists(const kr_scene *s) {
    uint32_t words[4] = {s->width, s->height, s->segment_count, 0};
    uint64_t h = digest(NOTHING_YET, words, sizeof words);
    for (size_t i = 0; i < s->region_count; ++i) {
        const kr_region *r = &s->regions[i];
        if (r->x || r->y) continue;
        for (unsigned list = 5; list--;)
            if (r->segment[list] != KR_NO_SEGMENT) words[3] = r->segment[list];
        words[0] = r->clear_z, words[1] = r->presort, words[2] = r->flush;
        h = digest(h, words, sizeof words);
    }
    for (unsigned i = 0; i < s->segment_count; ++i)
        for (size_t k = 0; k < s->segments[i].count; ++k) {
            const kr_parameter *p = &s->segments[i].parameters[k];
            unsigned count = words_that_count(p);
            for (unsigned word = 0; word < p->count; ++word)
                if (count >> word & 1u) h = digest(h, &p->data[word], 4);
            h = digest(h, &p->list, sizeof p->list);
        }
    return h;
}

static const uint16_t offsets[] = {0x4C, 0x60, 0x68, 0x6C, 0x78, 0xB0, 0xB4, 0xB8, 0xBC, 0xC0, 0xE4, 0x108};
static uint64_t digest_of_look(void) {
    enum { DITHERED = 8 };                          /* which no renderer here looks at */
    uint32_t words[] = {batch.alpha_ref, batch.half_offset, *reg32(0x88) & 0xFFFFFFF0u, *reg32(0x48) & ~(uint32_t)DITHERED};
    uint64_t h = digest(NOTHING_YET, words, sizeof words);
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) h = digest(h, reg32(offsets[i]), 4);
    kr_triangle plane;
    if (*reg32(0x8C) && kr_decode_background(kr_vram_ptr(), 8u << 20, *reg32(0x20), *reg32(0x8C), &plane)) {
        for (unsigned i = 0; i < 3; ++i) {
            const kr_vertex *v = &plane.v[i];
            double place[] = {v->x, v->y, v->q, v->u, v->v};
            h = digest(digest(digest(h, place, sizeof place), &v->base, 4), &v->offset, 4);
        }
        uint32_t header[] = {plane.isp, plane.tsp, plane.tcw};
        h = digest(h, header, sizeof header);
    }
    return digest(h, reg32(0x200), 512);
}

/* What textures there are is only looked at now and then, as it takes some milliseconds. Every other word of the 64-bit path is in
 * the lower half of the memory, and the rest in the upper one. */
enum { TEXTURES_EACH = 60 };
int kr_capture_no_textures;
static uint64_t digest_of_textures(uint64_t request) {
    if (request % TEXTURES_EACH || kr_capture_no_textures) return 0;
    uint64_t h = NOTHING_YET, word;
    for (unsigned half = 0; half < 2; ++half) {
        const uint8_t *vram = kr_vram_ptr() + half * (4u << 20);
        for (uint32_t at = batch.textures_from / 2u; at < batch.textures_to / 2u; at += sizeof word) {
            memcpy(&word, vram + at, sizeof word);
            h = (h ^ word) * UINT64_C(1099511628211);
            h ^= h >> 32;
        }
    }
    return h;
}

/* What the two digests are made from */
static void show_picture(const kr_scene *s) {
    fprintf(batch.pictures, "look: alpha %x half %x depth %08x format %x", batch.alpha_ref, batch.half_offset, *reg32(0x88), *reg32(0x48));
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) fprintf(batch.pictures, " %x=%08x", offsets[i], *reg32(offsets[i]));
    kr_triangle plane;
    if (*reg32(0x8C) && kr_decode_background(kr_vram_ptr(), 8u << 20, *reg32(0x20), *reg32(0x8C), &plane))
        for (unsigned i = 0; i < 3; ++i)
            fprintf(batch.pictures, " (%g %g %g %08x)", plane.v[i].x, plane.v[i].y, plane.v[i].q, plane.v[i].base);
    fputc('\n', batch.pictures);
    for (unsigned i = 0; s && i < s->segment_count; ++i)
        for (size_t k = 0; k < s->segments[i].count; ++k) {
            const kr_parameter *p = &s->segments[i].parameters[k];
            fprintf(batch.pictures, "pass %u list %u:", i, p->list);
            for (unsigned word = 0; word < p->count; ++word) fprintf(batch.pictures, " %08x", p->data[word]);
            fputc('\n', batch.pictures);
        }
}

int kr_capture_pictures(const char *file, const char *textures, uint32_t shown) {
    if (!file || !*file) return 1;
    batch.shown = shown;
    batch.textures_to = 8u << 20;
    if (textures && *textures) {
        char *end;
        batch.textures_from = (uint32_t)strtoul(textures, &end, 16);
        if (*end != '-') return 0;
        batch.textures_to = (uint32_t)strtoul(end + 1, &end, 16);
        if (*end || (batch.textures_from | batch.textures_to) % 16u || batch.textures_to > 8u << 20) return 0;
    }
    return start() && (batch.pictures = fopen(file, "w")) != NULL;
}

static void note_picture(uint64_t request, int incomplete) {
    const char *error;
    const kr_scene *s = kr_scene_select(kr_capture, kr_vram_ptr(), 8u << 20, *reg32(0x2C), *reg32(0x7C), *reg32(0x98),
                                        incomplete, &error);
    fprintf(batch.pictures, "%" PRIu64 " %" PRIu64 " %016" PRIx64 " %016" PRIx64 " %016" PRIx64 " %016" PRIx64 "%s%s\n", request, kr_cycles,
            s ? digest_of_lists(s) : 0, digest_of_look(), digest(NOTHING_YET, reg32(0x1000), 4096), digest_of_textures(request),
            s ? "" : " ", s ? "" : error);
    if (request == batch.shown) show_picture(s);
}

void kr_capture_render(uint64_t request, int incomplete) {
    if (batch.pictures) note_picture(request, incomplete);
    if (batch.next == batch.count) return;
    preview_frame *frame = &batch.frames[batch.next];
    if (request != frame->target) return;
    frame->cycle = kr_cycles;
    capture(frame, incomplete);
    ++batch.next;
    if ((frame->error || batch.next == batch.count) && !batch.pictures) {
        kr_recorder_free(kr_capture);
        kr_capture = NULL;
    }
}

/* The ordinary trace reports counters and an FNV-1a fingerprint of RGB
 * bytes only. An explicit opt-in sends P6 images to stdout at a clean stop.
 * The runtime never opens an output path on the user's behalf. */
static int output(const preview_frame *frame) {
    uint64_t hash = UINT64_C(14695981039346656037);
    if (batch.rgb) {
#ifdef _WIN32
        if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 0;
#elif defined(SIGPIPE)
        /* Final output, immediately before exit. Report a closed pipe
         * through the same status as a failed file write. */
        if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) return 0;
#endif
        if (fprintf(stdout, "P6\n%u %u\n255\n", frame->width, frame->height) < 0) return 0;
    }
    for (unsigned y = 0; y < frame->height; y++) {
        uint8_t row[3 * 2048];
        for (unsigned x = 0; x < frame->width; x++) {
            uint32_t c = frame->pixels[y * frame->width + x];
            row[x*3] = (uint8_t)(c >> 16);
            row[x*3+1] = (uint8_t)(c >> 8);
            row[x*3+2] = (uint8_t)c;
        }
        for (unsigned i = 0; i < frame->width * 3; i++)
            hash = (hash ^ row[i]) * UINT64_C(1099511628211);
        if (batch.rgb && fwrite(row, 3, frame->width, stdout) != frame->width) return 0;
    }
    if (batch.rgb && fflush(stdout)) return 0;

    const kr_raster_stats *s = &frame->stats;
    const kr_geometry_stats *g = &s->geometry;
    fprintf(stderr, "katana-recomp: preview request=%u cycle=%" PRIu64
            " width=%u height=%u segments=%u regions=%u triangles=%u sprites=%u"
            " modifiers=%u invalid=%u dropped=%u dual=%u culled=%u offscreen=%u"
            " tested=%" PRIu64 " covered=%" PRIu64 " bad_q=%" PRIu64
            " depth_fail=%" PRIu64 " alpha_fail=%" PRIu64 " sampled=%" PRIu64
            " missing=%" PRIu64 " writes=%" PRIu64 " sorted=%" PRIu64
            " touched=%u nonblack=%u rgb_fnv64=%016" PRIx64 "\n",
            frame->target, frame->cycle, frame->width, frame->height,
            frame->segments, frame->regions, g->triangles, g->sprites, g->modifiers,
            g->invalid, g->dropped, g->dual, s->culled, s->offscreen, s->tested,
            s->covered, s->bad_q, s->depth_fail, s->alpha_fail, s->sampled,
            s->missing, s->writes, s->sorted, s->touched, s->nonblack, hash);
    return 1;
}

int kr_capture_report(void) {
    kr_recorder_free(kr_capture);
    kr_capture = NULL;
    int written = !batch.pictures || !fclose(batch.pictures);
    if (!written) fprintf(stderr, "katana-recomp: cannot write what KR_PICTURES names\n");
    batch.pictures = NULL;
    /* Check every selection before writing any RGB. In particular, reaching
     * the first request is not enough to make a truncated trace successful. */
    preview_frame *failed = NULL;
    for (unsigned i = 0; i < batch.count; ++i) {
        if (batch.frames[i].error) {
            failed = &batch.frames[i];
            break;
        }
    }
    for (unsigned i = 0; i < batch.count; ++i) {
        preview_frame *frame = &batch.frames[i];
        if (!failed && !output(frame)) {
            frame->error = "output";
            failed = frame;
        }
        free(frame->pixels);
        frame->pixels = NULL;
    }
    if (failed)
        fprintf(stderr, "katana-recomp: preview request=%u error=%s\n", failed->target, failed->error);
    return !failed && written;
}

#endif
