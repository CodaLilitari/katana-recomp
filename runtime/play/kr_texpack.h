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

/* A pack author may tag selected 4x images for filtering on upload.
 * Only the decoded pixels are changed. Untagged images pass through. */
void kr_texpack_filter(const char *path, unsigned width, unsigned height, uint32_t *argb);

/* For asynchronous packs, ration uploads across display frames. The caller
 * clears *used at each vertical blank. A single large image may go alone. */
int kr_texpack_upload_room(size_t *used, unsigned width, unsigned height);

/* RGBA8 payload of all mip levels, or zero for unsupported dimensions. */
size_t kr_texpack_mip_bytes(unsigned width, unsigned height);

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
/* Where the digest's image is in entries[], or count if it is not there. */
size_t kr_texpack_position(const kr_texpack_index *index, uint64_t digest);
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

/* ---- what a pack's maker needs to know -------------------------------------------------------------- */

/* How the game draws a texture, gathered while dumping. A tool that remakes a texture needs
 * to know whether its edges repeat (then they must still meet), whether its alpha is seen at
 * all, and whether it is a cut-out. Each set below collects the bits of every use seen. */
enum {
    KR_TEXPACK_REPEAT = 1u, KR_TEXPACK_MIRROR = 2u, KR_TEXPACK_CLAMP = 4u,                /* wrap_u, wrap_v */
    KR_TEXPACK_OPAQUE = 1u, KR_TEXPACK_TRANSLUCENT = 2u, KR_TEXPACK_PUNCH_THROUGH = 4u,   /* lists */
    KR_TEXPACK_POINT = 1u, KR_TEXPACK_FILTERED = 2u                                      /* filters */
};

#define KR_TEXPACK_FORMAT_MAX 16

typedef struct {
    uint64_t digest;
    unsigned width, height;
    char format[KR_TEXPACK_FORMAT_MAX];    /* the first use's: "565", "1555-vq", "pal8-4444"... */
    unsigned wrap_u, wrap_v, lists, filters;
    unsigned alpha;                        /* 1: a use reads the texture's alpha */
} kr_texpack_use;

typedef struct {
    kr_texpack_use *uses;                  /* open addressing on the digest */
    size_t count, capacity;
} kr_texpack_uses;

/* Adds a use, or merges it into the one there for its digest: 1 if that added anything,
 * 0 if not, -1 if there was no memory. */
int kr_texpack_note(kr_texpack_uses *set, const kr_texpack_use *use);
/* The use noted for a digest, or NULL; the pointer is good until the next note. */
const kr_texpack_use *kr_texpack_noted(const kr_texpack_uses *set, uint64_t digest);
/* All of them in the order of their names (a copy to free()), or NULL if there are none
 * or no memory. */
kr_texpack_use *kr_texpack_noted_all(const kr_texpack_uses *set, size_t *count);
void kr_texpack_uses_free(kr_texpack_uses *set);

/* A dump's list of uses is text: a line a texture, its fields separated by tabs, the sets as
 * words separated by commas, e.g. "64x64-....png 64 64 pal8-8888 clamp clamp translucent seen
 * bilinear". The line before the first texture is KR_TEXPACK_LIST_HEADER. */
#define KR_TEXPACK_LIST_HEADER "name\twidth\theight\tformat\twrap_u\twrap_v\tlists\talpha\tfilter"
#define KR_TEXPACK_LINE_MAX 160
/* One line, without its newline: its length, or 0 if out is too small. */
size_t kr_texpack_use_line(char *out, size_t size, const kr_texpack_use *use);
/* Reads one, up to a newline, a carriage return or the end: 1, or 0 if it is not such a line. */
int kr_texpack_use_parse(const char *line, kr_texpack_use *use);

/* Whether a decoded texture is a copy of part of a frame the game read back from video
 * memory: from the top row down, as far as the frame goes, its texels are the frame's
 * pixels from some column on, within the 16-bit formats' rounding, in nine of ten rows
 * checked and nine of ten texels of each. What the GPU drew differs from one machine to
 * another, so such a copy is no use in a pack. A texture in fewer than four colours, or
 * smaller than 8 x 8, is never taken for one. Both are ARGB8888, top row first; alpha is
 * not compared. */
int kr_texpack_frame_copy(const uint32_t *frame, unsigned frame_width, unsigned frame_height,
                          const uint32_t *argb, unsigned width, unsigned height);

#endif
