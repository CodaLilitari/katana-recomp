/* Match a CORE region array to retained TA submissions. See Dreamcast/Dev.Box
 * System Architecture, sections 3.7.1.3, 3.7.7 and 8.4.3.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_scene.h"

#include <stdlib.h>
#include <string.h>

#define HISTORY 4u
#define MAX_PARAMETERS 65536u
#define MAX_REGIONS 8192u
#define LISTS 5u
#define EMPTY_PTR 0x80000000u

typedef struct {
    unsigned cols, rows;
    uint32_t base[LISTS], step[LISTS];
} layout;

typedef struct {
    kr_scene view;
    layout layouts[KR_MAX_SEGMENTS];
    kr_parameter *data;
    size_t count;
    const char *invalid;
} recording;

struct kr_recorder {
    recording history[HISTORY]; /* newest INIT first, independent of render order */
    kr_parameter storage[HISTORY][MAX_PARAMETERS];
    kr_region regions[MAX_REGIONS];
    uint32_t pointers[MAX_REGIONS][LISTS];
};

kr_recorder *kr_recorder_create(void) {
    kr_recorder *r = malloc(sizeof *r);
    if (r) {
        for (unsigned i = 0; i < HISTORY; ++i)
            r->history[i] = (recording){ .data = r->storage[i] };
    }
    return r;
}

void kr_recorder_free(kr_recorder *r) {
    free(r);
}

/* Retire earlier owners of the same object-list base, even if it was
 * used by a continuation. A broken new list still replaces the old data.
 * Move only metadata, preserving the other buffers and their order. */
static void reserve(kr_recorder *r, int continuation, uint32_t ol) {
    for (unsigned i = continuation ? 1u : 0u; i < HISTORY; ) {
        recording *rec = &r->history[i];
        unsigned j = 0;
        while (j < rec->view.segment_count && rec->layouts[j].base[0] != ol) ++j;
        if (j == rec->view.segment_count) {
            ++i;
            continue;
        }
        kr_parameter *data = rec->data;
        memmove(rec, rec + 1, (HISTORY - 1 - i) * sizeof *rec);
        r->history[HISTORY - 1] = (recording){ .data = data };
    }
    if (continuation) return;
    kr_parameter *data = r->history[HISTORY - 1].data;
    memmove(r->history + 1, r->history, (HISTORY - 1) * sizeof r->history[0]);
    r->history[0] = (recording){ .data = data };
}

void kr_scene_begin(kr_recorder *r, int continuation, uint32_t ol, uint32_t glob,
                    uint32_t alloc) {
    if (!r) return;
    ol &= 0x00ffffe0u;
    reserve(r, continuation, ol);

    recording *rec = &r->history[0];
    kr_scene *s = &rec->view;
    if (rec->invalid || (continuation && !s->segment_count)) return;
    if (s->segment_count == KR_MAX_SEGMENTS) {
        rec->invalid = "segment_limit";
        return;
    }
    unsigned index = s->segment_count++;
    s->segments[index].parameters = rec->data + rec->count;
    layout *l = &rec->layouts[index];
    l->cols = (glob & 63u) + 1;
    l->rows = ((glob >> 16) & 15u) + 1;
    if (s->width < l->cols * 32) s->width = l->cols * 32;
    if (s->height < l->rows * 32) s->height = l->rows * 32;

    /* Each enabled list reserves one block per tile in row-major order.
     * ALLOC_CTRL bit 20 governs overflow blocks only. */
    static const uint32_t block_bytes[] = {0, 32, 64, 128};
    for (unsigned i = 0; i < LISTS; ++i) {
        l->base[i] = ol;
        l->step[i] = block_bytes[(alloc >> (4 * i)) & 3u];
        ol += l->cols * l->rows * l->step[i];
    }
    if (ol > (8u << 20)) rec->invalid = "list_bounds";
}

void kr_scene_submit(kr_recorder *r, const uint32_t *data, unsigned count, unsigned list) {
    if (!r) return;
    recording *rec = &r->history[0];
    unsigned n = rec->view.segment_count;
    if (!n || rec->invalid) return;
    if (!data || (count != 8 && count != 16) || list >= LISTS) {
        rec->invalid = "invalid_parameter";
        return;
    }
    if (rec->count == MAX_PARAMETERS) {
        rec->invalid = "parameter_limit";
        return;
    }
    kr_parameter *p = &rec->data[rec->count++];
    *p = (kr_parameter){ .count = count, .list = list };
    memcpy(p->data, data, count * sizeof *data);
    rec->view.segments[n - 1].count++;
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const char *read_regions(kr_recorder *r, const uint8_t *vram, size_t bytes,
                                uint32_t region_base, uint32_t param_cfg,
                                uint32_t isp_feed, size_t *count) {
    size_t offset = region_base & 0x00ffffffu;
    unsigned type2 = (param_cfg >> 21) & 1u;
    unsigned slots = 4 + type2;
    size_t stride = (1 + slots) * 4;
    int evidence = 0;
    if (offset & 3u) return "region_alignment";
    for (size_t n = 0; n < MAX_REGIONS; ++n, offset += stride) {
        if (!vram || offset > bytes || bytes - offset < stride) return "region_bounds";
        const uint8_t *row = vram + offset;
        uint32_t h = read_le32(row);
        kr_region *tile = &r->regions[n];
        tile->x = (h >> 2) & 63u;
        tile->y = (h >> 8) & 63u;
        /* Both flags are active low in the value tables on page 197. */
        tile->clear_z = !(h & (1u << 30));
        tile->flush = !(h & (1u << 28));
        tile->presort = type2 ? ((h >> 29) & 1u) : (isp_feed & 1u);
        for (unsigned i = 0; i < LISTS; ++i) {
            uint32_t p = i < slots ? read_le32(row + 4 * (1 + i)) : EMPTY_PTR;
            tile->segment[i] = KR_NO_SEGMENT;
            if (!(p & EMPTY_PTR)) {
                if (p & 3u) return "list_alignment";
                evidence = 1;
            }
            r->pointers[n][i] = p;
        }
        if (h & (1u << 31)) {
            *count = n + 1;
            return evidence ? NULL : "no_evidence";
        }
    }
    return "region_limit";
}

enum fit { DIFFERENT, UNIQUE, AMBIGUOUS };

/* Region order is arbitrary. Check every nonempty slot against the layout
 * for that list and tile, including subsequent visits during multipass.
 * An ambiguous prefix can still be ruled out by a later pointer. */
static enum fit match(kr_recorder *r, const recording *rec, size_t count, int store) {
    const kr_scene *s = &rec->view;
    enum fit result = UNIQUE;
    for (size_t n = 0; n < count; ++n) {
        kr_region *tile = &r->regions[n];
        if (tile->x * 32 >= s->width || tile->y * 32 >= s->height) return DIFFERENT;
        for (unsigned i = 0; i < LISTS; ++i) {
            uint32_t p = r->pointers[n][i];
            if (p & EMPTY_PTR) continue;
            unsigned found = KR_NO_SEGMENT;
            for (unsigned j = 0; j < s->segment_count; ++j) {
                const layout *l = &rec->layouts[j];
                if (!l->step[i] || tile->x >= l->cols || tile->y >= l->rows) continue;
                unsigned index = tile->y * l->cols + tile->x;
                if (l->base[i] + index * l->step[i] != (p & 0x00ffffffu)) continue;
                if (found != KR_NO_SEGMENT) result = AMBIGUOUS;
                found = j;
            }
            if (found == KR_NO_SEGMENT) return DIFFERENT;
            if (store) tile->segment[i] = (uint8_t)found;
        }
    }
    return result;
}

static const kr_scene *reject(const char **error, const char *reason) {
    if (error) *error = reason;
    return NULL;
}

const kr_scene *kr_scene_select(kr_recorder *r, const uint8_t *vram, size_t bytes,
                                uint32_t region_base, uint32_t param_cfg,
                                uint32_t isp_feed, int incomplete, const char **error) {
    if (!r || !r->history[0].view.segment_count) return reject(error, "no_scene");
    size_t count = 0;
    const char *bad = read_regions(r, vram, bytes, region_base, param_cfg, isp_feed, &count);
    if (bad) return reject(error, bad);

    recording *selected = NULL;
    for (unsigned i = 0; i < HISTORY && r->history[i].view.segment_count; ++i) {
        recording *rec = &r->history[i];
        enum fit result = match(r, rec, count, !selected);
        if (result == DIFFERENT) continue;
        if (result == AMBIGUOUS) return reject(error, "ambiguous_segment");
        if (selected) return reject(error, "ambiguous_scene");
        selected = rec;
    }
    if (!selected) return reject(error, "no_match");
    /* Taking a preview must not poison a newer submission that can still
     * finish while a different buffer is being rendered. */
    if (incomplete && selected == &r->history[0]) return reject(error, "invalid_parameter");
    if (selected->invalid) return reject(error, selected->invalid);
    if (!selected->count) return reject(error, "empty_scene");
    selected->view.regions = r->regions;
    selected->view.region_count = count;
    if (error) *error = NULL;
    return &selected->view;
}
