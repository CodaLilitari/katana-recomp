/* Texture packs: digests, names, the index of a pack and the images read from it.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_texpack.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FNV_BASIS UINT64_C(0xCBF29CE484222325)
#define FNV_PRIME UINT64_C(0x100000001B3)

static uint64_t fnv_word(uint64_t h, uint32_t v) {
    for (unsigned i = 0; i < 4u; i++) h = (h ^ ((v >> (8u * i)) & 0xFFu)) * FNV_PRIME;
    return h;
}

uint64_t kr_texpack_digest(unsigned width, unsigned height, const uint32_t *argb) {
    uint64_t h = fnv_word(fnv_word(FNV_BASIS, width), height);
    for (size_t i = 0, n = (size_t)width * height; i < n; i++) h = fnv_word(h, argb[i]);
    return h;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

/* The last sixteen characters before ".png" are the digest, and they are the whole run
 * of hex digits there: a seventeenth would make the name ambiguous, so it is no pack image. */
int kr_texpack_name_digest(const char *name, uint64_t *digest) {
    size_t n = strlen(name);
    if (n < 20) return 0;
    const char *ext = name + n - 4;
    if (ext[0] != '.' || lower(ext[1]) != 'p' || lower(ext[2]) != 'n' || lower(ext[3]) != 'g') return 0;
    const char *hex = ext - 16;
    uint64_t d = 0;
    for (unsigned i = 0; i < 16u; i++) {
        int v = hex_value(hex[i]);
        if (v < 0) return 0;
        d = d << 4 | (uint64_t)v;
    }
    if (hex > name && hex_value(hex[-1]) >= 0) return 0;
    *digest = d;
    return 1;
}

void kr_texpack_name(char out[KR_TEXPACK_NAME_MAX], unsigned width, unsigned height, uint64_t digest) {
    snprintf(out, KR_TEXPACK_NAME_MAX, "%ux%u-%016llx.png", width, height, (unsigned long long)digest);
}

/* A nine-texel neighbourhood spans two old pixels at 4x. Each sum
 * (81 * 255 at most) fits in a lane. Roll across a row, then down the
 * image, keeping just nine rows and the vertical totals. */
static uint64_t lanes(uint32_t c) {
    return (c & 0x00FF00FFu) | ((uint64_t)((c >> 8) & 0x00FF00FFu) << 32);
}

static uint32_t filter_pixel(uint32_t c, uint64_t sum, int mask) {
    if (mask) {
        /* Keep the pack's edge colours. Narrow the blurred silhouette
         * back to a soft contour. */
        unsigned a = (unsigned)((sum >> 48) + 40) / 81;
        a = a <= 80 ? 0 : a >= 175 ? 255 : ((a - 80)*255 + 47) / 95;
        return (c & 0xFFFFFFu) | (a << 24);
    }
    /* Suppress low-contrast stipple. Ease off where a channel differs
     * from its neighbourhood, preserving strong edges. */
    int change[3], most = 0;
    static const unsigned shift[] = {0, 32, 16};
    for (unsigned j = 0; j < 3; j++) {
        int mean = ((int)((sum >> shift[j]) & 65535u) + 40) / 81;
        change[j] = mean - (int)((c >> (8*j)) & 255u);
        if (abs(change[j]) > most) most = abs(change[j]);
    }
    if (most >= 32) return c;
    int amount = most <= 12 ? 20 : 32 - most;
    for (unsigned j = 0; j < 3; j++)
        c += (uint32_t)(change[j] * amount / 20) << (8*j);
    return c;
}

void kr_texpack_filter(const char *path, unsigned w, unsigned h, uint32_t *pixels) {
    const char *name = path;
    for (const char *p = path; *p; p++) if (*p == '/' || *p == '\\') name = p + 1;
    int mask = !strncmp(name, "kr-coverage-", 12);
    if ((!mask && strncmp(name, "kr-gradient-", 12)) || !pixels || w < 9 || h < 9 || w > 8192 || h > 8192) return;
    /* Keep authored partial transparency intact. Neither filter is a
     * general purpose treatment for text, detailed surfaces or sprites. */
    for (size_t i = 0; i < (size_t)w * h; i++) {
        unsigned a = pixels[i] >> 24;
        if (a != 255 && !(mask && a == 0)) return;
    }
    uint64_t *rows = calloc(10u * w, sizeof *rows);
    if (!rows) return;
    uint64_t *total = rows + 9*w;
    for (unsigned i = 0; i < h+8; i++) {
        uint64_t *row = rows + (i % 9)*w;
        const uint32_t *src = pixels + (i < 4 ? 0 : i >= h+4 ? h-1 : i-4)*w;
        uint64_t sum = 5 * lanes(src[0]);
        for (unsigned k = 1; k <= 4; k++) sum += lanes(src[k]);
        for (unsigned x = 0; x < w; x++) {
            total[x] = total[x] - row[x] + sum;
            row[x] = sum;
            sum -= lanes(src[x > 4 ? x-4 : 0]);
            sum += lanes(src[x+5 < w ? x+5 : w-1]);
        }
        if (i >= 8) {
            uint32_t *dest = pixels + (i-8)*w;
            for (unsigned x = 0; x < w; x++) dest[x] = filter_pixel(dest[x], total[x], mask);
        }
    }
    free(rows);
}

int kr_texpack_upload_room(size_t *used, unsigned width, unsigned height) {
    const size_t limit = 1024u * 1024u;   /* four MiB of ARGB8888 before mipmaps */
    if (!width || !height || width > 8192 || height > 8192) return 0;
    size_t texels = (size_t)width * height;
    if (*used && (*used >= limit || texels > limit - *used)) return 0;
    *used += texels;
    return 1;
}

size_t kr_texpack_mip_bytes(unsigned w, unsigned h) {
    if (!w || !h || w > 8192 || h > 8192) return 0;
    size_t bytes = 0;
    for (;;) {
        bytes += (size_t)w * h * 4;
        if (w == 1 && h == 1) return bytes;
        if (w > 1) w /= 2;
        if (h > 1) h /= 2;
    }
}

int kr_texpack_add(kr_texpack_index *index, const char *path) {
    uint64_t digest;
    if (!kr_texpack_name_digest(path, &digest)) return 0;
    if (index->count == index->capacity) {
        size_t capacity = index->capacity ? 2 * index->capacity : 64;
        kr_texpack_entry *entries = realloc(index->entries, capacity * sizeof *entries);
        if (!entries) return -1;
        index->entries = entries;
        index->capacity = capacity;
    }
    size_t length = strlen(path) + 1;
    char *copy = malloc(length);
    if (!copy) return -1;
    memcpy(copy, path, length);
    index->entries[index->count].digest = digest;
    index->entries[index->count++].path = copy;
    return 1;
}

static int by_digest_then_path(const void *a, const void *b) {
    const kr_texpack_entry *x = a, *y = b;
    if (x->digest != y->digest) return x->digest < y->digest ? -1 : 1;
    return strcmp(x->path, y->path);
}

void kr_texpack_sort(kr_texpack_index *index) {
    if (!index->count) return;
    qsort(index->entries, index->count, sizeof *index->entries, by_digest_then_path);
    size_t kept = 1;
    for (size_t i = 1; i < index->count; i++) {
        if (index->entries[i].digest == index->entries[kept - 1].digest) {
            free(index->entries[i].path);
            index->duplicates++;
        } else {
            index->entries[kept++] = index->entries[i];
        }
    }
    index->count = kept;
}

size_t kr_texpack_position(const kr_texpack_index *index, uint64_t digest) {
    size_t low = 0, high = index->count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        uint64_t d = index->entries[mid].digest;
        if (d == digest) return mid;
        if (d < digest) low = mid + 1;
        else high = mid;
    }
    return index->count;
}

const char *kr_texpack_find(const kr_texpack_index *index, uint64_t digest) {
    size_t at = kr_texpack_position(index, digest);
    return at < index->count ? index->entries[at].path : NULL;
}

void kr_texpack_free(kr_texpack_index *index) {
    for (size_t i = 0; i < index->count; i++) free(index->entries[i].path);
    free(index->entries);
    memset(index, 0, sizeof *index);
}

static size_t image_bytes(const kr_texpack_image *image) {
    return image->argb ? (size_t)image->width * image->height * 4u : 0;
}

const kr_texpack_image *kr_texpack_cached(kr_texpack_cache *cache, uint64_t digest) {
    for (size_t i = 0; i < cache->count; i++)
        if (cache->images[i].digest == digest) {
            cache->images[i].used = ++cache->clock;
            return &cache->images[i];
        }
    return NULL;
}

const kr_texpack_image *kr_texpack_keep(kr_texpack_cache *cache, uint64_t digest, unsigned width,
                                        unsigned height, uint32_t *argb) {
    kr_texpack_image image = {digest, ++cache->clock, width, height, argb};
    size_t bytes = image_bytes(&image);
    /* Make room: drop the least recently used until this one fits, keeping at least it. */
    while (cache->count && cache->bytes + bytes > cache->budget) {
        size_t oldest = 0;
        for (size_t i = 1; i < cache->count; i++)
            if (cache->images[i].used < cache->images[oldest].used) oldest = i;
        cache->bytes -= image_bytes(&cache->images[oldest]);
        free(cache->images[oldest].argb);
        cache->images[oldest] = cache->images[--cache->count];
    }
    if (cache->count == cache->capacity) {
        size_t capacity = cache->capacity ? 2 * cache->capacity : 64;
        kr_texpack_image *images = realloc(cache->images, capacity * sizeof *images);
        if (!images) {
            free(argb);
            return NULL;
        }
        cache->images = images;
        cache->capacity = capacity;
    }
    cache->images[cache->count] = image;
    cache->bytes += bytes;
    return &cache->images[cache->count++];
}

void kr_texpack_cache_free(kr_texpack_cache *cache) {
    for (size_t i = 0; i < cache->count; i++) free(cache->images[i].argb);
    free(cache->images);
    size_t budget = cache->budget;
    memset(cache, 0, sizeof *cache);
    cache->budget = budget;
}

/* ---- uses ---------------------------------------------------------------------------------------- */

static size_t use_slot(const kr_texpack_uses *set, uint64_t digest) {
    size_t at = (size_t)(digest * UINT64_C(0x9E3779B97F4A7C15) >> 20) & (set->capacity - 1u);
    while (set->uses[at].width && set->uses[at].digest != digest) at = (at + 1u) & (set->capacity - 1u);
    return at;                                  /* an empty place (width 0) or the digest's */
}

int kr_texpack_note(kr_texpack_uses *set, const kr_texpack_use *use) {
    if (!use->width || !use->height) return 0;
    if (2u * (set->count + 1u) > set->capacity) {
        kr_texpack_uses grown = {NULL, set->count, set->capacity ? 2u * set->capacity : 256u};
        if (!(grown.uses = calloc(grown.capacity, sizeof *grown.uses))) return -1;
        for (size_t i = 0; i < set->capacity; i++)
            if (set->uses[i].width) grown.uses[use_slot(&grown, set->uses[i].digest)] = set->uses[i];
        free(set->uses);
        *set = grown;
    }
    kr_texpack_use *u = &set->uses[use_slot(set, use->digest)];
    if (!u->width) {
        *u = *use;
        u->format[KR_TEXPACK_FORMAT_MAX - 1] = 0;
        set->count++;
        return 1;
    }
    kr_texpack_use merged = *u;
    merged.wrap_u |= use->wrap_u;
    merged.wrap_v |= use->wrap_v;
    merged.lists |= use->lists;
    merged.filters |= use->filters;
    merged.alpha |= use->alpha;
    if (!merged.format[0]) memcpy(merged.format, use->format, sizeof merged.format);
    merged.format[KR_TEXPACK_FORMAT_MAX - 1] = 0;
    if (!memcmp(&merged, u, sizeof merged)) return 0;
    *u = merged;
    return 1;
}

const kr_texpack_use *kr_texpack_noted(const kr_texpack_uses *set, uint64_t digest) {
    if (!set->capacity) return NULL;
    const kr_texpack_use *u = &set->uses[use_slot(set, digest)];
    return u->width ? u : NULL;
}

static int by_name(const void *a, const void *b) {
    const kr_texpack_use *x = a, *y = b;
    char nx[KR_TEXPACK_NAME_MAX], ny[KR_TEXPACK_NAME_MAX];
    kr_texpack_name(nx, x->width, x->height, x->digest);
    kr_texpack_name(ny, y->width, y->height, y->digest);
    return strcmp(nx, ny);
}

kr_texpack_use *kr_texpack_noted_all(const kr_texpack_uses *set, size_t *count) {
    *count = 0;
    if (!set->count) return NULL;
    kr_texpack_use *all = malloc(set->count * sizeof *all);
    if (!all) return NULL;
    for (size_t i = 0; i < set->capacity; i++)
        if (set->uses[i].width) all[(*count)++] = set->uses[i];
    qsort(all, *count, sizeof *all, by_name);
    return all;
}

void kr_texpack_uses_free(kr_texpack_uses *set) {
    free(set->uses);
    memset(set, 0, sizeof *set);
}

static const char *const wrap_words[] = {"repeat", "mirror", "clamp"};
static const char *const list_words[] = {"opaque", "translucent", "punch-through"};
static const char *const filter_words[] = {"point", "bilinear"};

/* Appends the words of a set's bits, or "-" for none; returns the new length or 0. */
static size_t put_words(char *out, size_t size, size_t at, unsigned bits, const char *const *words, unsigned n) {
    int any = 0;
    for (unsigned i = 0; i < n; i++)
        if (bits & (1u << i)) {
            int k = snprintf(out + at, size - at, "%s%s", any ? "," : "", words[i]);
            if (k < 0 || (size_t)k >= size - at) return 0;
            at += (size_t)k;
            any = 1;
        }
    if (!any) {
        if (size - at < 2) return 0;
        out[at++] = '-';
        out[at] = 0;
    }
    return at;
}

size_t kr_texpack_use_line(char *out, size_t size, const kr_texpack_use *use) {
    char name[KR_TEXPACK_NAME_MAX];
    kr_texpack_name(name, use->width, use->height, use->digest);
    int k = snprintf(out, size, "%s\t%u\t%u\t%s\t", name, use->width, use->height, use->format[0] ? use->format : "-");
    if (k < 0 || (size_t)k >= size) return 0;
    size_t at = (size_t)k;
    if (!(at = put_words(out, size, at, use->wrap_u, wrap_words, 3))) return 0;
    if (size - at < 2) return 0;
    out[at++] = '\t';
    if (!(at = put_words(out, size, at, use->wrap_v, wrap_words, 3))) return 0;
    if (size - at < 2) return 0;
    out[at++] = '\t';
    if (!(at = put_words(out, size, at, use->lists, list_words, 3))) return 0;
    k = snprintf(out + at, size - at, "\t%s\t", use->alpha ? "seen" : "unseen");
    if (k < 0 || (size_t)k >= size - at) return 0;
    at += (size_t)k;
    return put_words(out, size, at, use->filters, filter_words, 2);
}

/* The field from *p to the next tab or the line's end, copied into out (size > 0). */
static int take_field(const char **p, char *out, size_t size) {
    size_t n = 0;
    while (**p && **p != '\t' && **p != '\n' && **p != '\r') {
        if (n + 1 >= size) return 0;
        out[n++] = *(*p)++;
    }
    out[n] = 0;
    if (**p == '\t') (*p)++;
    return n > 0;
}

static int read_words(const char *field, const char *const *words, unsigned n, unsigned *bits) {
    *bits = 0;
    if (!strcmp(field, "-")) return 1;
    while (*field) {
        const char *end = strchr(field, ',');
        size_t length = end ? (size_t)(end - field) : strlen(field);
        unsigned i = 0;
        while (i < n && (strlen(words[i]) != length || strncmp(words[i], field, length))) i++;
        if (i == n) return 0;
        *bits |= 1u << i;
        field += length + (end ? 1 : 0);
    }
    return 1;
}

int kr_texpack_use_parse(const char *line, kr_texpack_use *use) {
    char f[9][KR_TEXPACK_LINE_MAX];
    const char *p = line;
    for (unsigned i = 0; i < 9; i++)
        if (!take_field(&p, f[i], sizeof f[i])) return 0;
    if (*p && *p != '\n' && *p != '\r') return 0;                    /* a tenth field */
    kr_texpack_use u;
    memset(&u, 0, sizeof u);
    char *end;
    unsigned long w = strtoul(f[1], &end, 10);
    if (*end || !w || w > 65535u) return 0;
    unsigned long h = strtoul(f[2], &end, 10);
    if (*end || !h || h > 65535u) return 0;
    u.width = (unsigned)w;
    u.height = (unsigned)h;
    if (!kr_texpack_name_digest(f[0], &u.digest)) return 0;
    char expected[KR_TEXPACK_NAME_MAX];
    kr_texpack_name(expected, u.width, u.height, u.digest);
    if (strcmp(expected, f[0])) return 0;                           /* the name a dump writes */
    if (strlen(f[3]) >= KR_TEXPACK_FORMAT_MAX) return 0;
    if (strcmp(f[3], "-")) strcpy(u.format, f[3]);
    if (!read_words(f[4], wrap_words, 3, &u.wrap_u) || !read_words(f[5], wrap_words, 3, &u.wrap_v) ||
        !read_words(f[6], list_words, 3, &u.lists) || !read_words(f[8], filter_words, 2, &u.filters))
        return 0;
    if (!strcmp(f[7], "seen")) u.alpha = 1;
    else if (strcmp(f[7], "unseen")) return 0;
    *use = u;
    return 1;
}

/* ---- frames read back ------------------------------------------------------------------------------ */

static int near_colour(uint32_t a, uint32_t b) {
    for (unsigned s = 0; s < 24u; s += 8u) {
        int d = (int)((a >> s) & 255u) - (int)((b >> s) & 255u);
        if (d < -16 || d > 16) return 0;
    }
    return 1;
}

/* Row y of the texture against the frame's row y from column x: nine texels of ten near. */
static int row_matches(const uint32_t *frame, unsigned frame_width, const uint32_t *argb, unsigned width,
                       unsigned y, unsigned x) {
    const uint32_t *f = frame + (size_t)y * frame_width + x, *t = argb + (size_t)y * width;
    unsigned misses = 0, allowed = width / 10u;
    for (unsigned i = 0; i < width; i++)
        if (!near_colour(f[i], t[i]) && ++misses > allowed) return 0;
    return 1;
}

int kr_texpack_frame_copy(const uint32_t *frame, unsigned frame_width, unsigned frame_height,
                          const uint32_t *argb, unsigned width, unsigned height) {
    if (!frame || !argb || width < 8u || height < 8u || width > frame_width || !frame_height) return 0;
    unsigned rows = height < frame_height ? height : frame_height;
    uint32_t seen[4];
    unsigned kinds = 0;
    for (unsigned y = 0; y < rows && kinds < 4u; y += 1u + rows / 32u)
        for (unsigned x = 0; x < width && kinds < 4u; x += 1u + width / 32u) {
            uint32_t c = argb[(size_t)y * width + x] & 0xF8F8F8u;
            unsigned k = 0;
            while (k < kinds && seen[k] != c) k++;
            if (k == kinds) seen[kinds++] = c;
        }
    if (kinds < 4u) return 0;
    unsigned step = rows / 16u ? rows / 16u : 1u;
    for (unsigned x = 0; x + width <= frame_width; x++) {
        if (!row_matches(frame, frame_width, argb, width, 0, x)) continue;
        unsigned checked = 0, matched = 0;
        for (unsigned y = 0; y < rows; y += step) {
            checked++;
            matched += (unsigned)row_matches(frame, frame_width, argb, width, y, x);
        }
        if (matched * 10u >= checked * 9u) return 1;
    }
    return 0;
}
