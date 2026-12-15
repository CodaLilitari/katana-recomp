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

const char *kr_texpack_find(const kr_texpack_index *index, uint64_t digest) {
    size_t low = 0, high = index->count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        uint64_t d = index->entries[mid].digest;
        if (d == digest) return index->entries[mid].path;
        if (d < digest) low = mid + 1;
        else high = mid;
    }
    return NULL;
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
