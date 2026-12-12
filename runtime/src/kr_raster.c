/* Bounded software preview of a TA submission. No guest framebuffer
 * writes. For conventions, limits and omissions see docs/preview.md.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_raster.h"
#include "kr_material.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* These budgets limit host work, not guest memory or timings. */
#define MAX_TRIANGLES 131072u
#define MAX_VISITS (64u << 20)
#define MAX_TESTS (32u << 20)
#define MAX_FRAGMENTS 65536u
#define TILE 32u
#define PIXELS (TILE * TILE)

typedef struct {
    double dx, dy, constant;
    int inclusive;
} edge;

typedef struct {
    kr_triangle tri;
    edge side[3];
    double area;
    unsigned x0, x1, y0, y1;
    unsigned next;  /* one-based index, zero ends the chain */
} primitive;

typedef struct {
    unsigned first, last;
} chain;

typedef struct {
    double q;
    uint32_t color, tsp;
    unsigned pixel, order, write_z;
} fragment;

typedef struct {
    double depth[PIXELS];
    uint32_t primary[PIXELS], secondary[PIXELS];
    unsigned char touched[PIXELS];
    fragment *layers;
    unsigned count, capacity;
} tile;

typedef struct {
    const kr_scene *scene;
    const kr_raster_state *state;
    kr_raster_stats *stats;
    const char *error;
    primitive *items;
    unsigned count, capacity, segment, visits;
    chain lists[KR_MAX_SEGMENTS][5];
    tile t;
} painter;

/* With Y increasing downward, positive area is clockwise. Write each
 * edge as a line equation so reversing a shared edge negates its terms.
 * Top and left edges own ties. */
static edge make_edge(const kr_vertex *a, const kr_vertex *b) {
    double x = a->y - b->y, y = b->x - a->x;
    edge e = {x, y, a->x * b->y - a->y * b->x, x > 0 || (x == 0 && y > 0)};
    return e;
}

static double value(edge e, double x, double y) {
    return e.dx * x + e.dy * y + e.constant;
}

static int outside(edge e, double d) {
    return d < 0 || (d == 0 && !e.inclusive);
}

static unsigned bound(double d, unsigned limit) {
    /* Clamp before conversion for very large finite projected positions. */
    if (d <= 0) return 0;
    if (d >= limit) return limit;
    return (unsigned)d;
}

static int fail(painter *p, const char *why) {
    p->error = why;
    return 0;
}

/* For the determinant, subtract a nearby point. Subtracting a distant
 * projected vertex from two small coordinates can erase their difference. */
static double signed_area(const kr_vertex *v) {
    unsigned pivot = 0;
    for (unsigned i = 1; i < 3; ++i)
        if (fabs(v[i].x) + fabs(v[i].y) < fabs(v[pivot].x) + fabs(v[pivot].y)) pivot = i;
    const kr_vertex *a = v + pivot, *b = v + (pivot + 1) % 3, *c = v + (pivot + 2) % 3;
    return (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
}

static int collect(void *context, const kr_triangle *tri) {
    painter *p = context;
    const kr_vertex *a = &tri->v[0], *b = &tri->v[1], *c = &tri->v[2];
    double area = signed_area(tri->v);
    if (kr_culled(tri->isp, area, p->state->cull)) {
        p->stats->culled++;
        return 1;
    }
    double xmin = fmin(a->x, fmin(b->x, c->x)), xmax = fmax(a->x, fmax(b->x, c->x));
    double ymin = fmin(a->y, fmin(b->y, c->y)), ymax = fmax(a->y, fmax(b->y, c->y));
    unsigned w = p->scene->width, h = p->scene->height;
    if (xmax < 0 || ymax < 0 || xmin >= w || ymin >= h) {
        p->stats->offscreen++;
        return 1;
    }
    if (tri->list != 0 && tri->list != 2 && tri->list != 4) return fail(p, "invalid_list");
    if (p->count == p->capacity) {
        if (p->count == MAX_TRIANGLES) return fail(p, "triangle_limit");
        unsigned n = p->capacity ? p->capacity * 2 : 256;
        primitive *items = realloc(p->items, n * sizeof *items);
        if (!items) return fail(p, "allocation");
        p->items = items;
        p->capacity = n;
    }

    /* Normalize orientation without changing the flat shading vertex. */
    primitive *item = p->items + p->count++;
    item->tri = *tri;
    if (area < 0) {
        item->tri.v[0] = *b;
        item->tri.v[1] = *a;
    }
    const kr_vertex *v = item->tri.v;
    item->side[0] = make_edge(v + 1, v + 2);
    item->side[1] = make_edge(v + 2, v);
    item->side[2] = make_edge(v, v + 1);
    item->area = fabs(area);
    item->x0 = bound(xmin, w - 1);
    item->x1 = bound(xmax, w - 1);
    item->y0 = bound(ymin, h - 1);
    item->y1 = bound(ymax, h - 1);
    chain *list = &p->lists[p->segment][tri->list];
    if (list->last) p->items[list->last - 1].next = p->count;
    else list->first = p->count;
    list->last = p->count;
    item->next = 0;
    return 1;
}

/* Perspective-correct colors and UVs. Preserve constant attributes and
 * exact depth ties. Keep all three weights to avoid cancellation at
 * edges where one depth is much larger than the other two. */
static double interpolate(double a, double b, double c, double wa, double wb, double wc) {
    if (a == c && b == c) return c;
    if (wa < 0 || wb < 0 || wc < 0)
        return kr_plane_sum(a * wa, b * wb, c * wc);
    return a * wa + b * wb + c * wc;
}

static uint32_t color(uint32_t a, uint32_t b, uint32_t c, double wa, double wb, double wc) {
    if (a == c && b == c) return c;
    uint32_t result = 0;
    for (unsigned i = 0; i < 32; i += 8) {
        double d = interpolate((a >> i) & 255u, (b >> i) & 255u, (c >> i) & 255u, wa, wb, wc);
        unsigned channel = !(d > 0) ? 0 : d >= 255 ? 255 : (unsigned)(d + 0.5);
        result |= channel << i;
    }
    return result;
}

static void accumulate(tile *t, const fragment *f) {
    unsigned j = f->pixel;
    uint32_t source = (f->tsp & (1u << 25)) ? t->secondary[j] : f->color;
    if (f->tsp & (1u << 24)) {
        t->secondary[j] = kr_blend(f->tsp, source, t->secondary[j]);
    } else {
        t->primary[j] = kr_blend(f->tsp, source, t->primary[j]);
        t->touched[j] = 1;
    }
    if (f->write_z) t->depth[j] = f->q;
}

static int compare(const void *left, const void *right) {
    const fragment *a = left, *b = right;
    if (a->pixel != b->pixel) return a->pixel < b->pixel ? -1 : 1;
    if (a->q != b->q) return a->q < b->q ? -1 : 1;
    /* qsort is not stable. Resolve equal depth by arrival order. */
    return (a->order > b->order) - (a->order < b->order);
}

static int defer(painter *p, fragment f) {
    tile *t = &p->t;
    if (t->count == t->capacity) {
        if (t->capacity == MAX_FRAGMENTS) return fail(p, "fragment_limit");
        unsigned n = t->capacity ? 2 * t->capacity : PIXELS;
        fragment *layers = realloc(t->layers, n * sizeof *layers);
        if (!layers) return fail(p, "allocation");
        t->layers = layers;
        t->capacity = n;
    }
    f.order = t->count;
    t->layers[t->count++] = f;
    p->stats->sorted++;
    return 1;
}

enum shade_result { SHADED, BAD_DEPTH, BAD_TEXTURE };

static enum shade_result shade(const kr_raster_state *state, const kr_triangle *tri,
                               double wa, double wb, double wc, double q,
                               uint32_t *out, uint32_t *off) {
    const kr_vertex *a = tri->v, *b = a + 1, *c = a + 2;
    wa = wa * a->q / q;
    wb = wb * b->q / q;
    wc = wc * c->q / q;
    if (!isfinite(wa) || !isfinite(wb) || !isfinite(wc)) {
        return BAD_DEPTH;
    }
    uint32_t texel = 0;
    if (tri->pcw & 8u) {
        double u = interpolate(a->u, b->u, c->u, wa, wb, wc);
        double v = interpolate(a->v, b->v, c->v, wa, wb, wc);
        if (!kr_sample(&state->sampler, tri->tsp, tri->tcw, u, v, &texel)) {
            return BAD_TEXTURE;
        }
    }
    uint32_t base = c->base, offset = c->offset;
    if (tri->pcw & 2u) {
        base = color(a->base, b->base, c->base, wa, wb, wc);
        offset = color(a->offset, b->offset, c->offset, wa, wb, wc);
    }
    *off = offset;
    *out = kr_shade(tri->pcw, tri->tsp, base, offset, texel);
    return SHADED;
}

/* The three vertices specify a plane across the entire tile, without
 * triangle edge tests. BACKGND_D sets the initial depth for subsequent
 * polygons independently of the plane's interpolation coordinates. */
static int background(painter *p, const kr_region *r) {
    const kr_raster_state *s = p->state;
    const kr_triangle *plane = s->plane;
    if (!plane) {
        for (unsigned i = 0; i < PIXELS; i++) p->t.primary[i] = s->background;
        return 1;
    }
    const kr_vertex *v = plane->v;
    double area = signed_area(v);
    if (!isfinite(area) || !area) return fail(p, "background_area");
    edge e0 = make_edge(v+1, v+2), e1 = make_edge(v+2, v), e2 = make_edge(v, v+1);
    double half = (s->sampler.half_offset & 2u) ? 0.5 : 0;
    for (unsigned i = 0; i < PIXELS; ++i) {
        double x = r->x * TILE + i % TILE + half;
        double y = r->y * TILE + i / TILE + half;
        double wa = value(e0, x, y) / area, wb = value(e1, x, y) / area, wc = value(e2, x, y) / area;
        double q = interpolate(v->q, v[1].q, v[2].q, wa, wb, wc);
        uint32_t shaded, offset;
        if (!(q > 0) || !isfinite(q) ||
            shade(s, plane, wa, wb, wc, q, &shaded, &offset) != SHADED)
            return fail(p, "background_sample");
        p->t.primary[i] = kr_fog(&s->sampler, plane->tsp, shaded, offset, q);
    }
    return 1;
}

static int pixel(painter *p, const primitive *item, unsigned index,
                 double e0, double e1, double e2, double delta, int sort) {
    kr_raster_stats *stats = p->stats;
    const kr_triangle *tri = &item->tri;
    const kr_vertex *a = tri->v, *b = a + 1, *c = a + 2;
    const kr_raster_state *state = p->state;
    double wa = e0 / item->area, wb = e1 / item->area, wc = e2 / item->area;
    double q = interpolate(a->q, b->q, c->q, wa, wb, wc);
    stats->covered++;
    if (!(q > 0) || !isfinite(q)) {
        stats->bad_q++;
        return 1;
    }

    int punch = tri->list == 4;
    double previous = p->t.depth[index];
    if ((sort || punch) ? q < previous : !kr_depth_test(tri->isp, q, previous)) {
        stats->depth_fail++;
        return 1;
    }
    /* ISP depth uses the FPU position. Shift only the TSP attributes
     * when the two pixel sampling bits differ (pp. 95 and 347). */
    double sample_q = q;
    if (delta) {
        const edge *e = item->side;
        wa = (e0 + delta * (e[0].dx + e[0].dy)) / item->area;
        wb = (e1 + delta * (e[1].dx + e[1].dy)) / item->area;
        wc = (e2 + delta * (e[2].dx + e[2].dy)) / item->area;
        sample_q = interpolate(a->q, b->q, c->q, wa, wb, wc);
        if (!(sample_q > 0) || !isfinite(sample_q)) {
            stats->bad_q++;
            return 1;
        }
    }
    uint32_t shaded, offset;
    enum shade_result result_code = shade(state, tri, wa, wb, wc, sample_q, &shaded, &offset);
    if (result_code != SHADED) {
        if (result_code == BAD_TEXTURE) stats->missing++;
        else stats->bad_q++;
        return 1;
    }
    if (tri->pcw & 8u) stats->sampled++;
    if (punch && !kr_punch(shaded, state->alpha_ref)) {
        stats->alpha_fail++;
        return 1;
    }
    uint32_t result = kr_fog(&state->sampler, tri->tsp, shaded, offset, sample_q);
    fragment f = {.q = q, .color = result, .tsp = tri->tsp, .pixel = index,
                  .write_z = !(tri->isp & (1u << 26))};
    if (punch) {
        /* A passing punch-through pixel is fully opaque. */
        f.color |= 0xFF000000u;
        f.tsp = 1u << 29;
    }
    stats->writes++;
    if (sort) return defer(p, f);
    accumulate(&p->t, &f);
    return 1;
}

static int draw(painter *p, const kr_region *region, unsigned list) {
    unsigned segment = region->segment[list];
    if (segment == KR_NO_SEGMENT) return 1;
    if (segment >= p->scene->segment_count) return fail(p, "invalid_segment");
    unsigned x = region->x * TILE, y = region->y * TILE;
    uint32_t half = p->state->sampler.half_offset;
    double sample = (half & 1) ? 0.5 : 0.0;
    double delta = ((half & 2) ? 0.5 : 0.0) - sample;
    int sort = list == 2 && !region->presort;
    const chain *batch = &p->lists[segment][list];
    for (unsigned n = batch->first; n; n = p->items[n - 1].next) {
        if (++p->visits > MAX_VISITS) return fail(p, "visit_limit");
        const primitive *item = &p->items[n - 1];
        if (item->x1 < x || item->x0 >= x + TILE || item->y1 < y || item->y0 >= y + TILE) continue;
        const kr_triangle *tri = &item->tri;
        unsigned clip = (tri->pcw >> 16) & 3u;
        int inside = region->x >= tri->xmin && region->x <= tri->xmax &&
                     region->y >= tri->ymin && region->y <= tri->ymax;
        if ((clip == 2 && !inside) || (clip == 3 && inside)) continue;
        unsigned x0 = item->x0 > x ? item->x0 : x;
        unsigned x1 = item->x1 < x + TILE ? item->x1 : x + TILE - 1;
        unsigned y0 = item->y0 > y ? item->y0 : y;
        unsigned y1 = item->y1 < y + TILE ? item->y1 : y + TILE - 1;
        p->stats->tested += (x1 - x0 + 1) * (y1 - y0 + 1);
        if (p->stats->tested > MAX_TESTS) return fail(p, "sample_limit");

        const edge *e = item->side;
        for (unsigned j = y0; j <= y1; j++) {
            for (unsigned i = x0; i <= x1; i++) {
                double px = i + sample, py = j + sample;
                double a = value(e[0], px, py), b = value(e[1], px, py);
                double c = value(e[2], px, py);
                if (outside(e[0], a) || outside(e[1], b) || outside(e[2], c)) continue;
                unsigned index = (j - y) * TILE + i - x;
                if (!pixel(p, item, index, a, b, c, delta, sort)) return 0;
            }
        }
    }
    if (p->t.count) {
        qsort(p->t.layers, p->t.count, sizeof *p->t.layers, compare);
        for (unsigned i = 0; i < p->t.count; i++) accumulate(&p->t, &p->t.layers[i]);
        p->t.count = 0;
    }
    return 1;
}

static void flush(painter *p, const kr_region *r, uint32_t *argb) {
    const kr_raster_state *s = p->state;
    for (unsigned n = 0; n < PIXELS; n++) {
        unsigned x = r->x * TILE + n % TILE, y = r->y * TILE + n / TILE;
        if (x < s->xmin || x > s->xmax || y < s->ymin || y > s->ymax) continue;
        argb[y * p->scene->width + x] = p->t.primary[n];
        p->stats->touched += p->t.touched[n];
        if (p->t.primary[n] & 0xFFFFFFu) p->stats->nonblack++;
    }
}

static int render(painter *p, uint32_t *argb) {
    const kr_scene *s = p->scene;
    kr_geometry_stats *sum = &p->stats->geometry;
    size_t total = 0;
    for (unsigned i = 0; i < s->segment_count; i++) {
        const kr_segment *part = &s->segments[i];
        if (part->count > 65536u - total) return fail(p, "parameter_limit");
        total += part->count;
        p->segment = i;
        kr_geometry_stats g;
        if (!kr_decode_segment(part, collect, p, &g)) {
            if (!p->error) p->error = "decode";
            return 0;
        }
        sum->triangles += g.triangles;
        sum->sprites += g.sprites;
        sum->modifiers += g.modifiers;
        sum->invalid += g.invalid;
        sum->dropped += g.dropped;
        sum->dual += g.dual;
    }
    /* One on-chip tile at a time. A second region for that tile can
     * preserve depth and color independently. Never use a stale tile. */
    unsigned char done[64 * 16] = {0};
    unsigned active = 0;
    int pending = 0;
    for (size_t i = 0; i < s->region_count; i++) {
        const kr_region *r = &s->regions[i];
        if (r->x >= s->width / TILE || r->y >= s->height / TILE) return fail(p, "tile_bounds");
        unsigned pos = r->y * 64u + r->x;
        if (done[pos] || (pending && active != pos)) return fail(p, "tile_order");
        if (!pending) {
            active = pos;
            if (!background(p, r)) return 0;
            memset(p->t.secondary, 0, sizeof p->t.secondary);
            memset(p->t.touched, 0, sizeof p->t.touched);
        }
        if (!pending || r->clear_z)
            for (unsigned n = 0; n < PIXELS; n++) p->t.depth[n] = p->state->background_q;
        if (!draw(p, r, 0) || !draw(p, r, 4) || !draw(p, r, 2)) return 0;
        pending = !r->flush;
        if (!pending) {
            flush(p, r, argb);
            done[pos] = 1;
        }
    }
    return pending ? fail(p, "unflushed_tile") : 1;
}

int kr_rasterize(const kr_scene *scene, const kr_raster_state *state,
                 uint32_t *argb, size_t capacity, kr_raster_stats *stats, const char **error) {
    if (!error) return 0;
    *error = "invalid_raster";
    if (!scene || !state || !argb || !stats || !scene->width || !scene->height ||
        scene->width > 64 * TILE || scene->height > 16 * TILE ||
        scene->width % TILE || scene->height % TILE || capacity < scene->width * scene->height ||
        !scene->segment_count || scene->segment_count > KR_MAX_SEGMENTS ||
        !scene->regions || !scene->region_count || scene->region_count > 8192 ||
        !isfinite(state->background_q) || !isfinite(state->cull)) return 0;

    *stats = (kr_raster_stats){0};
    for (unsigned i = 0; i < scene->width * scene->height; i++) argb[i] = 0xFF000000u;
    painter p = {.scene = scene, .state = state, .stats = stats};
    int ok = render(&p, argb);
    *error = p.error;
    free(p.items);
    free(p.t.layers);
    return ok;
}
