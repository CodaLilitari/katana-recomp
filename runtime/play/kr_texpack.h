/* Texture packs: images that replace a game's textures when they are drawn.
 *
 * A pack is a folder of PNG images. Each replaces the texture whose digest ends its file
 * name: `256x256-1f0e5a2b9c3d4e7f.png`, or any name that ends in `.png` after exactly
 * sixteen hex digits. The digest is of the texture as decoded, so it does not depend on where the
 * game put it in texture memory, nor on which of the hardware's layouts it used
 * (docs/play.md#texture-packs). This part has no files and no SDL: the front end reads
 * and writes the images.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_TEXPACK_H
#define KR_TEXPACK_H

#include <stddef.h>
#include <stdint.h>

/* The digest of a decoded texture: 64-bit FNV-1a over its width and height (32 bits each,
 * little-endian), then each texel, top row first, as ARGB8888 in four little-endian bytes
 * (blue, green, red, alpha). */
uint64_t kr_texpack_digest(unsigned width, unsigned height, const uint32_t *argb);

/* The digest a pack image's name gives: 1 if the name (or a whole path) ends in ".png", in
 * any case, after sixteen hex digits that do not follow another hex digit. */
int kr_texpack_name_digest(const char *name, uint64_t *digest);

/* The name a texture is written under for a pack's maker: "WIDTHxHEIGHT-digest.png". */
#define KR_TEXPACK_NAME_MAX 40
void kr_texpack_name(char out[KR_TEXPACK_NAME_MAX], unsigned width, unsigned height, uint64_t digest);

/* A pack's images, found by digest. Two images with one digest: the path first in byte
 * order wins, and the other is counted in `duplicates`. */
typedef struct {
    uint64_t digest;
    char *path;
} kr_texpack_entry;

typedef struct {
    kr_texpack_entry *entries;
    size_t count, capacity, duplicates;
} kr_texpack_index;

int kr_texpack_add(kr_texpack_index *index, const char *path);   /* 1 added, 0 not a pack image, -1 no memory */
void kr_texpack_sort(kr_texpack_index *index);                   /* after the last add, before any find */
const char *kr_texpack_find(const kr_texpack_index *index, uint64_t digest);
void kr_texpack_free(kr_texpack_index *index);

/* Images already read, so that a texture the game uploads again is not read again: kept
 * until they add up to `budget` bytes of texels, then the least recently used go. An
 * image that could not be read is kept too, with no texels, so it is tried once. */
typedef struct {
    uint64_t digest, used;
    unsigned width, height;
    uint32_t *argb;
} kr_texpack_image;

typedef struct {
    kr_texpack_image *images;
    size_t count, capacity, bytes, budget;
    uint64_t clock;
} kr_texpack_cache;

/* An image already read, or NULL. A returned pointer is good until the next call. */
const kr_texpack_image *kr_texpack_cached(kr_texpack_cache *cache, uint64_t digest);
/* Keeps argb (malloc'd, or NULL for an image that failed) and may free older ones; never
 * the one just kept. Returns it, or NULL if there was no memory (argb is then freed). */
const kr_texpack_image *kr_texpack_keep(kr_texpack_cache *cache, uint64_t digest, unsigned width,
                                        unsigned height, uint32_t *argb);
void kr_texpack_cache_free(kr_texpack_cache *cache);

#endif
