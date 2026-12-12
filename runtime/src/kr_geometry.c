/* CPU preview of complete TA parameters. Layouts and control bits:
 * Dreamcast/Dev.Box System Architecture, pp. 174-191 (HOLLY2).
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_geometry.h"

#include <limits.h>
#include <math.h>
#include <string.h>

enum {
    UV16 = 1, GOURAUD = 2, OFFSET = 4, TEXTURE = 8, VOLUME = 64, SHADOW = 128,
    STRIP_LEN = 3 << 18, GROUP_ENABLE = 1 << 23, EOS = 1 << 28
};

typedef struct {
    kr_emit_triangle emit;
    void *opaque;
    kr_geometry_stats *stats;
    kr_triangle tri;
    enum { NONE, POLYGON, SPRITE, MODIFIER } kind;
    unsigned vertex_words;
    uint32_t sprite_base, sprite_offset;
    double face[4], face_offset[4];
    int have_face, have_offset;
} decoder;

static int number(uint32_t bits, double *out) {
    /* Check the exponent before evaluating a possibly signalling NaN. */
    if ((bits & 0x7F800000u) == 0x7F800000u) return 0;
    float f;
    _Static_assert(sizeof f == sizeof bits, "TA parameters require binary32");
    memcpy(&f, &bits, sizeof f);
    *out = f;
    return 1;
}

static int uv(const uint32_t *w, int packed, kr_vertex *v) {
    /* Each half is the high half of a binary32 value. */
    if (packed) return number(w[0] & 0xFFFF0000u, &v->u) && number(w[0] << 16, &v->v);
    return number(w[0], &v->u) && number(w[1], &v->v);
}

/* System Architecture pp. 102, 203, 341, 347-348. The background
 * bypasses the TA. Its ISP/TSP words are followed by compact vertices,
 * without a PCW or the unused fields of FIFO packets. */
static uint32_t word(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int kr_decode_background(const uint8_t *vram, size_t size, uint32_t base,
                         uint32_t tag, kr_triangle *out) {
    if (!vram || !out || !tag || (tag & (1u << 27))) return 0; /* no shadows */
    size_t addr = (base & 0x00F00000u) + ((tag >> 3) & 0x1FFFFFu) * 4u;
    unsigned skip = (tag >> 24) & 7u, first = tag & 7u;
    unsigned stride = 4 * (skip + 3);
    if (addr > size || size - addr < 12 + stride * (first + 3)) return 0;
    const uint8_t *p = vram + addr;
    uint32_t isp = word(p), pcw = (isp >> 22) & 15u;
    int packed = (pcw & UV16) != 0, offset = (pcw & OFFSET) != 0;
    unsigned coords = !(pcw & TEXTURE) ? 0u : packed ? 1u : 2u;
    if (skip != 1u + coords + offset || (!coords && (offset || packed))) return 0;
    kr_triangle t = {.isp = isp, .tsp = word(p + 4), .tcw = word(p + 8), .pcw = pcw};
    p += 12 + stride * first;
    for (unsigned i = 0; i < 3; ++i, p += stride) {
        kr_vertex *v = t.v + i;
        if (!number(word(p), &v->x) || !number(word(p+4), &v->y) ||
            !number(word(p+8), &v->q)) return 0;
        if (coords) {
            uint32_t pair[2] = {word(p + 12), packed ? 0 : word(p + 16)};
            if (!uv(pair, packed, v)) return 0;
        }
        v->base = word(p + 12 + coords*4);
        if (offset) v->offset = word(p + 16 + coords*4);
    }
    *out = t;
    return 1;
}

static double unit(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static int channels(const uint32_t *w, double color[4]) {
    for (unsigned i = 0; i < 4; ++i) {
        if (!number(w[i], &color[i])) return 0;
        color[i] = unit(color[i]);
    }
    return 1;
}

/* Approximate the TA fixed-point conversion with one round to nearest.
 * Intensity scales RGB only. */
static uint32_t pack(const double color[4], double intensity) {
    uint32_t value = (uint32_t)(255 * color[0] + 0.5);
    for (unsigned i = 1; i < 4; ++i)
        value = (value << 8) | (uint32_t)(255 * color[i] * intensity + 0.5);
    return value;
}

static int color(uint32_t mode, const uint32_t *w, const double face[4], uint32_t *out) {
    if (mode == 0) {
        *out = *w;
    } else if (mode == 1) {
        double c[4];
        if (!channels(w, c)) return 0;
        *out = pack(c, 1);
    } else {
        double intensity;
        if (!number(*w, &intensity)) return 0;
        *out = pack(face, unit(intensity));
    }
    return 1;
}

static int header(decoder *d, const kr_parameter *p) {
    const uint32_t *w = p->data;
    uint32_t pcw = w[0];
    if (p->list > 4) return 0;
    /* Issue 27, Table 9-4 p. 407 overrides p. 180 for User_Clip.
     * It changes with every header, regardless of Group_En. */
    if (!(pcw & GROUP_ENABLE)) pcw = (pcw & ~STRIP_LEN) | (d->tri.pcw & STRIP_LEN);
    if (((pcw >> 16) & 3u) == 1) return 0; /* reserved user clip mode */
    if (!(pcw & TEXTURE)) pcw &= ~(OFFSET | UV16);

    /* Modifier lists and sprites use fixed layouts regardless of color bits. */
    if (p->list == 1 || p->list == 3) {
        if (p->count != 8 || pcw >> 29 != 4) return 0;
        d->tri.pcw = pcw;
        d->kind = MODIFIER;
        d->vertex_words = 16;
        return 1;
    }
    if (pcw >> 29 == 5) {
        if (p->count != 8) return 0;
        pcw &= ~(VOLUME | 0x30u | GOURAUD);
        if (pcw & TEXTURE) pcw |= UV16;
        d->sprite_base = w[4];
        d->sprite_offset = (pcw & OFFSET) ? w[5] : 0;
        d->kind = SPRITE;
        d->vertex_words = 16;
    } else {
        unsigned mode = (pcw >> 4) & 3u;
        int dual = (pcw & VOLUME) != 0;
        /* An incomplete replacement face must not leave a stale latch. */
        if (mode == 2) d->have_face = d->have_offset = 0;
        if (dual && (!(pcw & SHADOW) || mode == 1)) return 0;
        int wide = mode == 2 && (dual || (pcw & OFFSET));
        if (p->count != (wide ? 16u : 8u)) return 0;
        if (mode == 2) {
            /* Mode 1 supplies face colors. In a dual-volume header words
             * 12-15 are area 1, and area 0 reuses its face for offset. */
            if (!channels(w + (wide ? 8 : 4), d->face)) return 0;
            if (!dual && (pcw & OFFSET)) {
                if (!channels(w + 12, d->face_offset)) return 0;
                d->have_offset = 1;
            }
            d->have_face = 1;
        }
        /* Mode 2 can reuse a preceding mode 1 even across packed headers. */
        if (mode == 3 && (!d->have_face || (!dual && (pcw & OFFSET) && !d->have_offset)))
            return 0;
        if (dual) d->stats->dual++;
        d->kind = POLYGON;
        d->vertex_words = (pcw & TEXTURE) && (dual || mode == 1) ? 16 : 8;
    }

    d->tri.list = p->list;
    d->tri.pcw = pcw;
    d->tri.isp = (w[1] & ~(15u << 22)) | ((pcw & 15u) << 22);
    d->tri.tsp = w[2];
    d->tri.tcw = (pcw & TEXTURE) ? w[3] : 0;
    return 1;
}

static int vertex_color(const decoder *d, const uint32_t *w, kr_vertex *v) {
    uint32_t pcw = d->tri.pcw;
    unsigned mode = (pcw >> 4) & 3u;
    /* HOLLY2 types 0 and 2 use word 6 (p. 189). Dual untextured
     * vertices store their two base values at words 4 and 5. */
    unsigned base = 6;
    if (mode == 1) base = (pcw & TEXTURE) ? 8 : 4;
    else if ((pcw & (VOLUME | TEXTURE)) == VOLUME) base = 4;
    if (!color(mode, w + base, d->face, &v->base)) return 0;
    if (!(pcw & OFFSET)) return 1;
    return color(mode, w + (mode == 1 ? 12 : 7),
                 (pcw & VOLUME) ? d->face : d->face_offset, &v->offset);
}

static int emit_triangle(decoder *d) {
    if (!d->emit(d->opaque, &d->tri)) return 0;
    d->stats->triangles++;
    return 1;
}

static int strip(decoder *d, const kr_parameter *vertices, size_t n) {
    kr_triangle *t = &d->tri;
    int gouraud = (t->pcw & GOURAUD) != 0;
    int valid[2] = {0, 0};
    for (size_t i = 0; i < n; i++) {
        const uint32_t *w = vertices[i].data;
        kr_vertex v = {0};
        int position = number(w[1], &v.x) && number(w[2], &v.y) && number(w[3], &v.q);
        if (position && (t->pcw & TEXTURE)) position = uv(w + 4, t->pcw & UV16, &v);
        int good = position && ((!gouraud && i < 2) || vertex_color(d, w, &v));
        if (!good) d->stats->invalid++;
        if (valid[0] && valid[1] && good) {
            t->v[2] = v;
            if (!gouraud) {
                t->v[0].base = t->v[1].base = v.base;
                t->v[0].offset = t->v[1].offset = v.offset;
            }
            if (!emit_triangle(d)) return 0;
        }
        /* Alternating the slot preserves winding and keeps the new point
         * last. A bad flat color affects only its own triangle. */
        t->v[i & 1] = v;
        valid[i & 1] = gouraud ? good : position;
    }
    return 1;
}

double kr_plane_sum(double x, double y, double z) {
    double s = x + y;
    double error = fabs(x) >= fabs(y) ? (x - s) + y : (y - s) + x;
    double total = s + z;
    error += fabs(s) >= fabs(z) ? (s - total) + z : (z - total) + s;
    return total + error;
}

/* The fourth sprite corner supplies XY only. Evaluate the planes through
 * ABC at that location for q, u*q and v*q (System Architecture pp. 91-96).
 * This approximates setup in double precision, without device rounding. */
static int fourth(const kr_vertex *a, const kr_vertex *b, const kr_vertex *c,
                  kr_vertex *v, int textured) {
    double bx = b->x - a->x, by = b->y - a->y, cx = c->x - a->x, cy = c->y - a->y;
    double x = v->x - a->x, y = v->y - a->y;
    double det = bx * cy - by * cx;
    if (!det) return 0;
    double wb = (x * cy - y * cx) / det, wc = (bx * y - by * x) / det;
    double aq = (1 - wb - wc) * a->q, bq = wb * b->q, cq = wc * c->q;
    v->q = kr_plane_sum(aq, bq, cq);
    if (!isfinite(v->q)) return 0;
    if (!textured) return 1;
    if (!v->q) return 0;
    v->u = kr_plane_sum(aq * a->u, bq * b->u, cq * c->u) / v->q;
    v->v = kr_plane_sum(aq * a->v, bq * b->v, cq * c->v) / v->q;
    return isfinite(v->u) && isfinite(v->v);
}

static int sprite(decoder *d, const uint32_t *w) {
    int textured = (d->tri.pcw & TEXTURE) != 0;
    kr_vertex p[4] = {0};
    for (unsigned i = 0; i < 4; ++i) {
        p[i].base = d->sprite_base;
        p[i].offset = d->sprite_offset;
        if (!number(w[1 + 3 * i], &p[i].x) || !number(w[2 + 3 * i], &p[i].y)) goto invalid;
        if (i == 3) break;
        if (!number(w[3 + 3 * i], &p[i].q)) goto invalid;
        if (textured && !uv(w + 13 + i, 1, &p[i])) goto invalid;
    }
    if (!fourth(p, p + 1, p + 2, p + 3, textured)) goto invalid;
    d->tri.v[0] = p[0];
    d->tri.v[1] = p[1];
    d->tri.v[2] = p[2];
    if (!emit_triangle(d)) return 0;
    d->tri.v[1] = p[2];
    d->tri.v[2] = p[3];
    if (!emit_triangle(d)) return 0;
    d->stats->sprites++;
    return 1;

invalid:
    d->stats->invalid++;
    return 1;
}

int kr_decode_segment(const kr_segment *segment, kr_emit_triangle emit, void *opaque,
                      kr_geometry_stats *stats) {
    if (!stats) return 0;
    *stats = (kr_geometry_stats){0};
    if (!segment || !emit || (segment->count && !segment->parameters) ||
        segment->count > UINT_MAX / 2 || segment->count > SIZE_MAX / sizeof(kr_parameter))
        return 0; /* at most two callbacks per parameter */

    decoder d = {.emit = emit, .opaque = opaque, .stats = stats,
                 .tri = {.xmax = 63, .ymax = 15}};
    size_t length = 0;
    for (size_t i = 0; i < segment->count; i++) {
        const kr_parameter *p = &segment->parameters[i];
        const uint32_t *w = p->data;
        unsigned type = (p->count == 8 || p->count == 16) ? w[0] >> 29 : 8;
        if (type == 7 && d.kind != NONE && p->count == d.vertex_words) {
            if (d.kind == POLYGON) {
                /* Retain just the length. Revisit these immutable parameters
                 * only after EOS so an interrupted strip cannot draw. */
                ++length;
                if (!(w[0] & EOS)) continue;
                if (length < 3) stats->dropped++;
                else if (!strip(&d, &segment->parameters[i + 1 - length], length)) return 0;
                length = 0;
            } else if (!(w[0] & EOS)) stats->invalid++;
            else if (d.kind == MODIFIER) stats->modifiers++;
            else if (!sprite(&d, w)) return 0;
            continue;
        }

        if (length) { stats->dropped++; length = 0; }
        if (type == 1 && p->count == 8) {
            d.tri.xmin = w[4] & 63;
            d.tri.ymin = w[5] & 15;
            d.tri.xmax = w[6] & 63;
            d.tri.ymax = w[7] & 15;
            continue;
        }
        d.kind = NONE;
        if ((type == 0 || type == 2) && p->count == 8) continue; /* EOL or object list set */
        if ((type != 4 && type != 5) || !header(&d, p)) stats->invalid++;
    }
    if (length) stats->dropped++;
    return 1;
}
