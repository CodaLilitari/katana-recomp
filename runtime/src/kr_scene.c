/* Match a CORE region array to retained TA submissions. See Dreamcast/Dev.Box
 * System Architecture, sections 3.7.1.3, 3.7.7 and 8.4.3.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_scene.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HISTORY 4u
#define MAX_PARAMETERS 131072u              /* Console games stay far below half of that. One drawn for a very wide window can need more. */
#define MAX_REGIONS 8192u
#define LISTS 5u
#define EMPTY_PTR 0x80000000u

typedef struct {
    unsigned cols, rows;
    uint32_t base[LISTS], step[LISTS];
} layout;

/* Where a recording's parameters are. It stays as it is while anything refers to it. */
typedef struct {
    unsigned kept;                      /* by how many rewind checkpoints and holds */
    kr_parameter data[MAX_PARAMETERS];
} buffer;

typedef struct {
    kr_scene view;
    layout layouts[KR_MAX_SEGMENTS];
    buffer *buffer;
    unsigned place;                     /* 0 to 3: the recordings take turns at four places, and a
                                         * save state names each one's (once, its own fixed buffer) */
    size_t count;
    const char *invalid;
} recording;

struct kr_recorder {
    recording history[HISTORY]; /* newest INIT first, independent of render order */
    buffer **pool;              /* as many as recordings and checkpoints have come to need */
    unsigned buffers;
    kr_region regions[MAX_REGIONS];
    uint32_t pointers[MAX_REGIONS][LISTS];
};

/* A buffer that no recording has and nothing refers to, or a new one; NULL without memory. */
static buffer *find_buffer(kr_recorder *r) {
    for (unsigned i = 0; i < r->buffers; ++i) {
        unsigned k = 0;
        while (k < HISTORY && r->history[k].buffer != r->pool[i]) ++k;
        if (k == HISTORY && !r->pool[i]->kept) return r->pool[i];
    }
    buffer **pool = realloc(r->pool, (r->buffers + 1) * sizeof *pool);
    if (!pool) return NULL;
    r->pool = pool;
    buffer *b = malloc(sizeof *b);
    if (!b) return NULL;
    b->kept = 0;
    return r->pool[r->buffers++] = b;
}

static buffer *free_buffer(kr_recorder *r) {
    buffer *b = find_buffer(r);
    if (!b) {
        fprintf(stderr, "katana-recomp: out of memory for the lists of a frame\n");
        abort();
    }
    return b;
}

kr_recorder *kr_recorder_create(void) {
    kr_recorder *r = calloc(1, sizeof *r);
    for (unsigned i = 0; r && i < HISTORY; ++i) {
        r->history[i].place = i;
        r->history[i].buffer = find_buffer(r);
        if (!r->history[i].buffer) {
            kr_recorder_free(r);
            return NULL;
        }
    }
    return r;
}

void kr_recorder_free(kr_recorder *r) {
    if (!r) return;
    for (unsigned i = 0; i < r->buffers; ++i) free(r->pool[i]);
    free(r->pool);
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
        const recording empty = { .buffer = rec->buffer, .place = rec->place };
        memmove(rec, rec + 1, (HISTORY - 1 - i) * sizeof *rec);
        r->history[HISTORY - 1] = empty;
    }
    if (continuation) return;
    const recording fresh = { .buffer = r->history[HISTORY - 1].buffer, .place = r->history[HISTORY - 1].place };
    memmove(r->history + 1, r->history, (HISTORY - 1) * sizeof r->history[0]);
    r->history[0] = fresh;
    if (fresh.buffer->kept) r->history[0].buffer = free_buffer(r);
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
    s->segments[index].parameters = rec->buffer->data + rec->count;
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

/* Such a recording has the key where others have the first list's blocks, whether it is sorted where those have the second
 * list's, and no list that takes any room. */
void kr_scene_pass(kr_recorder *r, int continuation, uint32_t key, unsigned columns, unsigned rows, int presorted) {
    if (!r) return;
    reserve(r, continuation, key);
    recording *rec = &r->history[0];
    kr_scene *s = &rec->view;
    if (rec->invalid || (continuation && !s->segment_count)) return;
    if (s->segment_count == KR_MAX_SEGMENTS) {
        rec->invalid = "segment_limit";
        return;
    }
    unsigned index = s->segment_count++;
    s->segments[index].parameters = rec->buffer->data + rec->count;
    rec->layouts[index] = (layout){.cols = columns, .rows = rows, .base = {key, presorted != 0}};
    if (s->width < columns * 32) s->width = columns * 32;
    if (s->height < rows * 32) s->height = rows * 32;
}

static int has_key(const recording *rec, uint32_t key) {
    const layout *l = &rec->layouts[0];
    return rec->view.segment_count && l->base[0] == key && !(l->step[0] | l->step[1] | l->step[2] | l->step[3] | l->step[4]);
}

static size_t regions_of_passes(kr_region *regions, const recording *rec) {
    const kr_scene *s = &rec->view;
    size_t n = 0;
    for (unsigned y = 0; y < s->height / 32; ++y)
        for (unsigned x = 0; x < s->width / 32; ++x)
            for (unsigned pass = 0; pass < s->segment_count && n < MAX_REGIONS; ++pass) {
                kr_region *tile = &regions[n++];
                *tile = (kr_region){.x = x, .y = y, .clear_z = !pass, .flush = pass + 1 == s->segment_count,
                                    .presort = rec->layouts[pass].base[1]};
                memset(tile->segment, (int)pass, sizeof tile->segment);
            }
    return n;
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
    /* A game sends some twenty thousand of these a frame: copied in halves of a fixed size, which
     * takes a few moves and no call. A short one's second half is zero, as a save state has it. */
    kr_parameter *p = &rec->buffer->data[rec->count++];
    memcpy(p->data, data, 8 * sizeof *data);
    if (count == 16) memcpy(p->data + 8, data + 8, 8 * sizeof *data);
    else memset(p->data + 8, 0, 8 * sizeof *data);
    p->count = count;
    p->list = list;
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
    size_t stride = (1 + slots) * 4, n = 0;
    int evidence = 0;
    if (offset & 3u) return "region_alignment";
    for (size_t read = 0; read < MAX_REGIONS; ++read, offset += stride) {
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
        int last = (h & (1u << 31)) != 0, lists = 0;
        for (unsigned i = 0; i < LISTS; ++i) {
            uint32_t p = i < slots ? read_le32(row + 4 * (1 + i)) : EMPTY_PTR;
            tile->segment[i] = KR_NO_SEGMENT;
            if (!(p & EMPTY_PTR)) {
                if (p & 3u) return "list_alignment";
                lists++;
            }
            r->pointers[n][i] = p;
        }
        evidence |= lists != 0;
        /* On the production chip Kamui puts an entry before all others that has no list and leaves the tile on the chip. Nothing
         * comes of it, and the next entry is that tile's first pass. */
        if (lists || tile->flush || last) ++n;
        if (last) {
            *count = n;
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

/* The recording that the region array fits, in r->regions as many entries as it has. NULL if there is none, and why. */
static recording *find_by_regions(kr_recorder *r, size_t count, const char **why) {
    recording *selected = NULL;
    *why = "no_match";
    for (unsigned i = 0; i < HISTORY && r->history[i].view.segment_count; ++i) {
        recording *rec = &r->history[i];
        enum fit result = match(r, rec, count, !selected);
        if (result == DIFFERENT) continue;
        if (result == AMBIGUOUS || selected) {
            *why = selected && result != AMBIGUOUS ? "ambiguous_scene" : "ambiguous_segment";
            return NULL;
        }
        selected = rec;
    }
    return selected;
}

const kr_scene *kr_scene_select(kr_recorder *r, const uint8_t *vram, size_t bytes,
                                uint32_t region_base, uint32_t param_cfg,
                                uint32_t isp_feed, int incomplete, const char **error) {
    if (!r || !r->history[0].view.segment_count) return reject(error, "no_scene");
    size_t count = 0;
    recording *selected = NULL;
    const char *why = "no_match";
    if (region_base & KR_SCENE_KEY) {
        for (unsigned i = 0; i < HISTORY && !selected; ++i)
            if (has_key(&r->history[i], region_base & ~KR_SCENE_KEY)) selected = &r->history[i];
        if (selected) count = regions_of_passes(r->regions, selected);
    } else {
        const char *bad = read_regions(r, vram, bytes, region_base, param_cfg, isp_feed, &count);
        if (bad) return reject(error, bad);
        selected = find_by_regions(r, count, &why);
    }
    if (!selected) return reject(error, why);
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

/* ---- save states (kr_state.h) ------------------------------------------------------------------
 * A front end that draws from the recordings keeps them in its save states: at a safe point the
 * game may be part-way through sending a list. Each recording in turn: which buffer it uses, how
 * many parameters it has, why it was given up (0 for not, else one of the reasons below), the
 * view's size and segments (each as an offset into the parameters and a count), the layouts;
 * then the parameters, sixteen words, a count and a list each. Words are little-endian. The
 * region array is read again at every select, so it is not kept. */
static const char *const reasons[] = {"segment_limit", "list_bounds", "invalid_parameter", "parameter_limit",
                                      "unknown"};
#define REASONS (sizeof reasons / sizeof reasons[0])
#define HEADER_WORDS (6u + 2u * KR_MAX_SEGMENTS + (2u + 2u * LISTS) * KR_MAX_SEGMENTS)
#define PARAMETER_WORDS 18u

static void put_le32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

/* A parameter is saved as its 18 words, little-endian: on a little-endian host that is its
 * bytes as they lie, so a recording is copied whole (a rewind checkpoint copies 2 MB a frame). */
_Static_assert(sizeof(kr_parameter) == 4u * PARAMETER_WORDS, "a parameter is its 18 words");
static int little_endian(void) {
    const uint32_t one = 1;
    uint8_t first;
    memcpy(&first, &one, 1);
    return first == 1;
}

size_t kr_scene_state_size(void *recorder) {
    const kr_recorder *r = recorder;
    size_t n = 0;
    for (unsigned i = 0; i < HISTORY; ++i) n += 4u * (HEADER_WORDS + PARAMETER_WORDS * r->history[i].count);
    return n;
}

void kr_scene_state_save(void *recorder, uint8_t *out) {
    const kr_recorder *r = recorder;
    for (unsigned i = 0; i < HISTORY; ++i) {
        const recording *rec = &r->history[i];
        uint32_t words[HEADER_WORDS], *w = words;
        const kr_parameter *data = rec->buffer->data;
        uint32_t reason = 0;
        if (rec->invalid) {
            reason = REASONS;                       /* "unknown", unless it is one of these */
            for (unsigned k = 0; k + 1 < REASONS; ++k)
                if (!strcmp(rec->invalid, reasons[k])) reason = k + 1;
        }
        *w++ = rec->place;
        *w++ = (uint32_t)rec->count;
        *w++ = reason;
        *w++ = rec->view.width;
        *w++ = rec->view.height;
        *w++ = rec->view.segment_count;
        for (unsigned k = 0; k < KR_MAX_SEGMENTS; ++k) {
            const kr_segment *seg = &rec->view.segments[k];
            int used = k < rec->view.segment_count && seg->parameters;
            *w++ = used ? (uint32_t)(seg->parameters - data) : 0;
            *w++ = used ? (uint32_t)seg->count : 0;
        }
        for (unsigned k = 0; k < KR_MAX_SEGMENTS; ++k) {
            const layout *l = &rec->layouts[k];
            *w++ = l->cols;
            *w++ = l->rows;
            for (unsigned j = 0; j < LISTS; ++j) *w++ = l->base[j];
            for (unsigned j = 0; j < LISTS; ++j) *w++ = l->step[j];
        }
        for (unsigned k = 0; k < HEADER_WORDS; ++k) put_le32(out + 4u * k, words[k]);
        out += 4u * HEADER_WORDS;
        if (little_endian()) {
            memcpy(out, data, rec->count * sizeof *data);
            out += rec->count * sizeof *data;
            continue;
        }
        for (size_t k = 0; k < rec->count; ++k) {
            const kr_parameter *q = &data[k];
            for (unsigned j = 0; j < 16; ++j) put_le32(out + 4u * j, q->data[j]);
            put_le32(out + 64, q->count);
            put_le32(out + 68, q->list);
            out += 4u * PARAMETER_WORDS;
        }
    }
}

int kr_scene_state_load(void *recorder, const uint8_t *in, size_t size, int apply) {
    kr_recorder *r = recorder;
    const uint8_t *at = in, *end = in + size;
    unsigned places = 0;
    for (unsigned i = 0; i < HISTORY; ++i) {
        if ((size_t)(end - at) < 4u * HEADER_WORDS) return 0;
        uint32_t place = read_le32(at), count = read_le32(at + 4), reason = read_le32(at + 8);
        if (place >= HISTORY || (places >> place & 1u) || count > MAX_PARAMETERS || reason > REASONS ||
                read_le32(at + 20) > KR_MAX_SEGMENTS)
            return 0;
        places |= 1u << place;
        for (unsigned k = 0; k < KR_MAX_SEGMENTS; ++k)
            if ((uint64_t)read_le32(at + 24 + 8 * k) + read_le32(at + 28 + 8 * k) > count) return 0;
        at += 4u * HEADER_WORDS;
        if ((size_t)(end - at) / (4u * PARAMETER_WORDS) < count) return 0;
        for (uint32_t k = 0; k < count; ++k) {
            const uint8_t *q = at + (size_t)4u * PARAMETER_WORDS * k;
            uint32_t n = read_le32(q + 64);
            if ((n != 8 && n != 16) || read_le32(q + 68) >= LISTS) return 0;
        }
        at += (size_t)4u * PARAMETER_WORDS * count;
    }
    if (at != end) return 0;
    if (!apply) return 1;
    at = in;
    for (unsigned i = 0; i < HISTORY; ++i) r->history[i].buffer = NULL;
    for (unsigned i = 0; i < HISTORY; ++i) {
        recording *rec = &r->history[i];
        kr_parameter *data = (rec->buffer = free_buffer(r))->data;
        uint32_t reason = read_le32(at + 8);
        *rec = (recording){ .buffer = rec->buffer, .place = read_le32(at), .count = read_le32(at + 4) };
        rec->invalid = reason ? reasons[reason - 1] : NULL;
        rec->view.width = read_le32(at + 12);
        rec->view.height = read_le32(at + 16);
        rec->view.segment_count = read_le32(at + 20);
        const uint8_t *w = at + 24;
        for (unsigned k = 0; k < KR_MAX_SEGMENTS; ++k, w += 8)
            if (k < rec->view.segment_count)
                rec->view.segments[k] = (kr_segment){ data + read_le32(w), read_le32(w + 4) };
        for (unsigned k = 0; k < KR_MAX_SEGMENTS; ++k) {
            layout *l = &rec->layouts[k];
            l->cols = read_le32(w);
            l->rows = read_le32(w + 4);
            w += 8;
            for (unsigned j = 0; j < LISTS; ++j, w += 4) l->base[j] = read_le32(w);
            for (unsigned j = 0; j < LISTS; ++j, w += 4) l->step[j] = read_le32(w);
        }
        at += 4u * HEADER_WORDS;
        if (little_endian()) {
            memcpy(data, at, rec->count * sizeof *data);
            at += rec->count * sizeof *data;
            continue;
        }
        for (size_t k = 0; k < rec->count; ++k, at += 4u * PARAMETER_WORDS) {
            kr_parameter *q = &data[k];
            for (unsigned j = 0; j < 16; ++j) q->data[j] = read_le32(at + 4u * j);
            q->count = read_le32(at + 64);
            q->list = read_le32(at + 68);
        }
    }
    return 1;
}

/* ---- rewind checkpoints (kr_state_part_keep) --------------------------------------------------
 * Kept by reference: the history as it lies, pointers and all, and each buffer counted. What a
 * checkpoint refers to stays as it was: parameters are added after those it counts, by the same
 * recording, and a new recording takes a buffer no checkpoint refers to. Going back drops every
 * later checkpoint, so nothing else counted what is then written over. */
size_t kr_scene_keep_size(void) { return sizeof(recording) * HISTORY; }

void kr_scene_keep(void *recorder, uint8_t *out) {
    kr_recorder *r = recorder;
    memcpy(out, r->history, sizeof r->history);
    for (unsigned i = 0; i < HISTORY; ++i) ++r->history[i].buffer->kept;
}

void kr_scene_back(void *recorder, const uint8_t *in) {
    kr_recorder *r = recorder;
    memcpy(r->history, in, sizeof r->history);
}

void kr_scene_drop(void *recorder, const uint8_t *in) {
    recording history[HISTORY];
    (void)recorder;
    memcpy(history, in, sizeof history);
    for (unsigned i = 0; i < HISTORY; ++i) --history[i].buffer->kept;
}

void *kr_scene_hold(kr_recorder *r, const kr_scene *view) {
    for (unsigned i = 0; r && i < HISTORY; ++i) {
        if (&r->history[i].view != view) continue;
        ++r->history[i].buffer->kept;
        return r->history[i].buffer;
    }
    return NULL;
}

void kr_scene_hold_again(void *held) { ++((buffer *)held)->kept; }
void kr_scene_let_go(void *held) { --((buffer *)held)->kept; }

unsigned kr_scene_buffers(const kr_recorder *r) { return r->buffers; }
