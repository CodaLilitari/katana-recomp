/* Texture-pack streaming shared by SDL3 hosts. Include in one player source.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_PACK_IO_H
#define KR_PACK_IO_H
#include "kr_texpack.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- texture packs ------------------------------------------------------------------------------------ */

#define PACK_IMAGE_MAX 8192u        /* a side; larger images are refused */
#define MAX_READERS 4

static const char *texture_pack, *texture_dumps;
static int wait_for_textures;               /* read an image when it is first drawn, and wait for it */
static kr_texpack_index pack;
static kr_texpack_cache pack_images = {.budget = (size_t)512 << 20};
static struct { uint64_t reads, unreadable, read_ns, ahead, dumped, unwritten; } pack_stats;
static struct { uint64_t *digests; size_t count, capacity; } dumps;    /* an open-addressing set */
static kr_texpack_uses uses;                /* how each texture is drawn: FOLDER/textures.tsv */
static int uses_changed;

/* A pack image as ARGB8888 texels (malloc'd), or NULL if it cannot be used. Any thread. */
static uint32_t *read_image(const char *path, unsigned *width, unsigned *height) {
    SDL_Surface *read = SDL_LoadPNG(path);
    SDL_Surface *argb = read ? SDL_ConvertSurface(read, SDL_PIXELFORMAT_ARGB8888) : NULL;
    uint32_t *texels = NULL;
    *width = *height = 0;
    if (argb && argb->w > 0 && argb->h > 0 && (unsigned)argb->w <= PACK_IMAGE_MAX &&
        (unsigned)argb->h <= PACK_IMAGE_MAX && (texels = malloc((size_t)argb->w * (size_t)argb->h * 4u))) {
        *width = (unsigned)argb->w;
        *height = (unsigned)argb->h;
        for (unsigned y = 0; y < *height; y++)
            memcpy(texels + (size_t)y * *width, (const uint8_t *)argb->pixels + (size_t)y * (size_t)argb->pitch,
                   (size_t)*width * 4u);
    } else {
        fprintf(stderr, "katana-recomp: texture pack: cannot use %s: %s\n", path,
                argb ? "empty, too large (8192 a side at most) or out of memory" : SDL_GetError());
    }
    SDL_DestroySurface(argb);
    SDL_DestroySurface(read);
    return texels;
}

/* Images are read on threads of their own, so that a texture's first frame never waits for
 * one: those the game draws first, then the rest of the pack, in the order of the index,
 * while the images held stay under nine tenths of the cache's budget. The cache itself
 * belongs to this (the game's) thread: what the readers finish waits in `done` until the next
 * call here or vertical blank takes it in. Per index entry, `state` says: 0 not read, 1 asked
 * for or being read or done, 2 taken in (or could not be read); the cache may have let it go
 * since, and then it is asked for again. */
static struct {
    SDL_Mutex *lock;
    SDL_Condition *work;
    SDL_Thread *threads[MAX_READERS];
    unsigned count;
    int quit;
    uint8_t *state;
    uint64_t *wanted;                       /* digests asked for, first first */
    size_t wanted_head, wanted_count, wanted_capacity;
    size_t ahead;                           /* the next entry to read ahead */
    struct { uint64_t digest; unsigned width, height; uint32_t *argb; int ahead; } *done;
    size_t done_count, done_capacity, done_bytes, held_bytes;
    uint64_t reads, unreadable, read_ns, read_ahead;
    unsigned delay_ms;                      /* KR_TEXTURE_READ_DELAY */
} readers;

static int SDLCALL reader(void *unused) {
    (void)unused;
    SDL_LockMutex(readers.lock);
    while (!readers.quit) {
        size_t at = pack.count;
        int ahead = 0;
        while (readers.wanted_head < readers.wanted_count && at == pack.count) {
            at = kr_texpack_position(&pack, readers.wanted[readers.wanted_head++]);
        }
        if (readers.wanted_head == readers.wanted_count) readers.wanted_head = readers.wanted_count = 0;
        if (at == pack.count && readers.done_bytes + readers.held_bytes < pack_images.budget / 10u * 9u) {
            while (readers.ahead < pack.count && readers.state[readers.ahead]) readers.ahead++;
            if (readers.ahead < pack.count) {
                at = readers.ahead++;
                readers.state[at] = 1;
                ahead = 1;
            }
        }
        if (at == pack.count) {
            SDL_WaitCondition(readers.work, readers.lock);
            continue;
        }
        SDL_UnlockMutex(readers.lock);
        if (readers.delay_ms) SDL_Delay(readers.delay_ms);
        uint64_t start = SDL_GetTicksNS();
        unsigned w, h;
        uint32_t *texels = read_image(pack.entries[at].path, &w, &h);
        uint64_t took = SDL_GetTicksNS() - start;
        SDL_LockMutex(readers.lock);
        if (readers.done_count == readers.done_capacity) {
            size_t capacity = readers.done_capacity ? 2u * readers.done_capacity : 64u;
            void *grown = realloc(readers.done, capacity * sizeof *readers.done);
            if (!grown) {                       /* no memory: dropped, and asked for again when drawn */
                free(texels);
                readers.state[at] = 2;
                continue;
            }
            readers.done = grown;
            readers.done_capacity = capacity;
        }
        readers.done[readers.done_count].digest = pack.entries[at].digest;
        readers.done[readers.done_count].width = w;
        readers.done[readers.done_count].height = h;
        readers.done[readers.done_count].argb = texels;
        readers.done[readers.done_count++].ahead = ahead;
        readers.done_bytes += texels ? (size_t)w * h * 4u : 0;
        readers.reads++;
        readers.unreadable += !texels;
        readers.read_ns += took;
        readers.read_ahead += (uint64_t)ahead;
    }
    SDL_UnlockMutex(readers.lock);
    return 0;
}

/* Take in what the readers finished. Called with the lock held. */
static void take_in(void) {
    for (size_t i = 0; i < readers.done_count; i++) {
        size_t at = kr_texpack_position(&pack, readers.done[i].digest);
        if (at < pack.count) readers.state[at] = 2;
        kr_texpack_keep(&pack_images, readers.done[i].digest, readers.done[i].width, readers.done[i].height,
                        readers.done[i].argb);       /* a failure too: tried once */
    }
    readers.done_count = 0;
    readers.done_bytes = 0;
    readers.held_bytes = pack_images.bytes;
    if (readers.ahead < pack.count) SDL_BroadcastCondition(readers.work);  /* there may be room again */
}

static void readers_take_in(void) {
    if (!readers.count) return;
    SDL_LockMutex(readers.lock);
    take_in();
    SDL_UnlockMutex(readers.lock);
}

/* Start the readers: as many as the processor has cores to spare, from one to four. */
static void start_readers(void) {
    int cores = SDL_GetNumLogicalCPUCores();
    unsigned n = cores > 2 ? (unsigned)(cores - 2) : 1u;
    if (n > MAX_READERS) n = MAX_READERS;
    readers.lock = SDL_CreateMutex();
    readers.work = SDL_CreateCondition();
    readers.state = calloc(pack.count ? pack.count : 1u, 1);
    const char *delay = getenv("KR_TEXTURE_READ_DELAY");
    readers.delay_ms = delay ? (unsigned)strtoul(delay, NULL, 10) : 0u;
    /* A deliberately slow test read starts at the first request. Otherwise
     * startup (for example a cold shader compile) can outlast the delay. */
    if (readers.delay_ms) readers.ahead = pack.count;
    if (!readers.lock || !readers.work || !readers.state) return;      /* then images are read when drawn */
    for (unsigned i = 0; i < n; i++) {
        readers.threads[readers.count] = SDL_CreateThread(reader, "texture pack", NULL);
        if (readers.threads[readers.count]) readers.count++;
    }
}

static void stop_readers(void) {
    if (!readers.count) return;
    SDL_LockMutex(readers.lock);
    readers.quit = 1;
    SDL_BroadcastCondition(readers.work);
    SDL_UnlockMutex(readers.lock);
    for (unsigned i = 0; i < readers.count; i++) SDL_WaitThread(readers.threads[i], NULL);
    readers_take_in();
    pack_stats.reads += readers.reads;
    pack_stats.unreadable += readers.unreadable;
    pack_stats.read_ns += readers.read_ns;
    pack_stats.ahead += readers.read_ahead;
    readers.count = 0;
}

static const uint32_t *pack_replace(void *context, uint64_t digest, unsigned *width, unsigned *height, int *later) {
    (void)context;
    const kr_texpack_image *image;
    if (readers.count) {
        SDL_LockMutex(readers.lock);
        take_in();
        image = kr_texpack_cached(&pack_images, digest);
        size_t at = image ? pack.count : kr_texpack_position(&pack, digest);
        if (at < pack.count) {
            if (readers.state[at] != 1) {           /* not read yet, or let go since: ask for it */
                if (readers.wanted_count == readers.wanted_capacity) {
                    size_t capacity = readers.wanted_capacity ? 2u * readers.wanted_capacity : 256u;
                    uint64_t *grown = realloc(readers.wanted, capacity * sizeof *grown);
                    if (grown) {
                        readers.wanted = grown;
                        readers.wanted_capacity = capacity;
                    }
                }
                if (readers.wanted_count < readers.wanted_capacity) {
                    readers.wanted[readers.wanted_count++] = digest;
                    readers.state[at] = 1;
                    SDL_SignalCondition(readers.work);
                }
            }
            *later = readers.state[at] == 1;
        }
        SDL_UnlockMutex(readers.lock);
        if (!image) return NULL;
    } else {
        image = kr_texpack_cached(&pack_images, digest);
        if (!image) {
            const char *path = kr_texpack_find(&pack, digest);
            if (!path) return NULL;
            uint64_t start = SDL_GetTicksNS();
            unsigned w, h;
            uint32_t *texels = read_image(path, &w, &h);
            pack_stats.reads++;
            pack_stats.unreadable += !texels;
            pack_stats.read_ns += SDL_GetTicksNS() - start;
            image = kr_texpack_keep(&pack_images, digest, w, h, texels);   /* a failure too: tried once */
            if (!image) return NULL;
        }
    }
    if (!image->argb) return NULL;
    *width = image->width;
    *height = image->height;
    return image->argb;
}

/* Has this digest been written this run? Records it if not. */
static int dumped_before(uint64_t digest) {
    if (2u * (dumps.count + 1u) > dumps.capacity) {
        size_t capacity = dumps.capacity ? 2u * dumps.capacity : 1024u;
        uint64_t *digests = calloc(capacity, sizeof *digests);
        if (!digests) return 1;                     /* out of memory: write nothing more */
        for (size_t i = 0; i < dumps.capacity; i++) {
            uint64_t d = dumps.digests[i];
            if (!d) continue;
            size_t at = (size_t)(d * UINT64_C(0x9E3779B97F4A7C15) >> 20) & (capacity - 1u);
            while (digests[at]) at = (at + 1u) & (capacity - 1u);
            digests[at] = d;
        }
        free(dumps.digests);
        dumps.digests = digests;
        dumps.capacity = capacity;
    }
    uint64_t key = digest ? digest : 1u;            /* zero marks an empty place */
    size_t at = (size_t)(key * UINT64_C(0x9E3779B97F4A7C15) >> 20) & (dumps.capacity - 1u);
    for (; dumps.digests[at]; at = (at + 1u) & (dumps.capacity - 1u))
        if (dumps.digests[at] == key) return 1;
    dumps.digests[at] = key;
    dumps.count++;
    return 0;
}

static void pack_dump(void *context, uint64_t digest, unsigned width, unsigned height, const uint32_t *argb) {
    (void)context;
    if (dumped_before(digest)) return;
    char name[KR_TEXPACK_NAME_MAX], path[4096];
    kr_texpack_name(name, width, height, digest);
    int n = snprintf(path, sizeof path, "%s/%s", texture_dumps, name);
    SDL_PathInfo info;
    if (n < 0 || (size_t)n >= sizeof path || SDL_GetPathInfo(path, &info)) return;    /* there already */
    SDL_Surface *image = SDL_CreateSurfaceFrom((int)width, (int)height, SDL_PIXELFORMAT_ARGB8888, (void *)argb,
                                               (int)(width * 4u));
    if (image && SDL_SavePNG(image, path)) {
        pack_stats.dumped++;
    } else {
        if (!pack_stats.unwritten)
            fprintf(stderr, "katana-recomp: cannot write the texture %s: %s\n", path, SDL_GetError());
        pack_stats.unwritten++;
    }
    SDL_DestroySurface(image);
}

static void pack_use(void *context, const kr_texpack_use *use) {
    (void)context;
    int r = kr_texpack_note(&uses, use);
    if (r > 0) uses_changed = 1;
    else if (r < 0 && uses_changed >= 0) {
        fprintf(stderr, "katana-recomp: out of memory for the list of textures; it is not written\n");
        uses_changed = -1;
    }
}

/* The dump folder's list of how textures are drawn: read what earlier runs wrote, so that
 * this run adds to it. */
static void read_uses(void) {
    char path[4096];
    int n = snprintf(path, sizeof path, "%s/textures.tsv", texture_dumps);
    if (n < 0 || (size_t)n >= sizeof path) return;
    size_t size = 0;
    char *text = SDL_LoadFile(path, &size);
    if (!text) return;                              /* none yet */
    unsigned bad = 0;
    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        kr_texpack_use use;
        if (kr_texpack_use_parse(line, &use)) {
            if (kr_texpack_note(&uses, &use) < 0) break;
        } else if (strncmp(line, KR_TEXPACK_LIST_HEADER, strlen(KR_TEXPACK_LIST_HEADER)) && *line != '#' &&
                   *line != '\n' && *line != '\r') {
            bad++;
        }
        line = next ? next + 1 : NULL;
    }
    SDL_free(text);
    if (bad) {
        fprintf(stderr, "katana-recomp: %s: %u lines are not a texture's; they are dropped from it\n", path, bad);
        uses_changed = 1;
    }
}

/* Write the list, all of it, in place of the one before. */
static void write_uses(void) {
    if (uses_changed <= 0) return;
    char path[4096], temporary[4096];
    int n = snprintf(path, sizeof path, "%s/textures.tsv", texture_dumps);
    int m = snprintf(temporary, sizeof temporary, "%s/textures.tsv.new", texture_dumps);
    if (n < 0 || (size_t)n >= sizeof path || m < 0 || (size_t)m >= sizeof temporary) return;
    size_t count = 0;
    kr_texpack_use *all = kr_texpack_noted_all(&uses, &count);
    SDL_IOStream *out = all ? SDL_IOFromFile(temporary, "wb") : NULL;
    int ok = out != NULL;
    if (ok)
        ok = SDL_IOprintf(out, "# How the game draws each texture: written by kr_play --dump-textures "
                               "(docs/play.md#texture-packs)\n" KR_TEXPACK_LIST_HEADER "\n") > 0;
    for (size_t i = 0; ok && i < count; i++) {
        char line[KR_TEXPACK_LINE_MAX];
        size_t length = kr_texpack_use_line(line, sizeof line, &all[i]);
        ok = length && SDL_IOprintf(out, "%s\n", line) > 0;
    }
    if (out && !SDL_CloseIO(out)) ok = 0;
    free(all);
    if (!ok || !SDL_RenamePath(temporary, path))
        fprintf(stderr, "katana-recomp: cannot write %s: %s\n", path, SDL_GetError());
}

/* Index the pack's images, in its folder and below. */
static int open_pack(void) {
    int count = 0;
    char **items = SDL_GlobDirectory(texture_pack, NULL, 0, &count);
    if (!items) {
        fprintf(stderr, "katana-recomp: cannot read the texture pack %s: %s\n", texture_pack, SDL_GetError());
        return 0;
    }
    for (int i = 0; i < count; i++) {
        char path[4096];
        int n = snprintf(path, sizeof path, "%s/%s", texture_pack, items[i]);
        if (n > 0 && (size_t)n < sizeof path && kr_texpack_add(&pack, path) < 0) {
            fprintf(stderr, "katana-recomp: out of memory for the texture pack\n");
            SDL_free(items);
            return 0;
        }
    }
    SDL_free(items);
    kr_texpack_sort(&pack);
    fprintf(stderr, "katana-recomp: texture pack %s: %llu images", texture_pack, (unsigned long long)pack.count);
    if (pack.duplicates)
        fprintf(stderr, " (%llu more share a texture with one of them and are not used)",
                (unsigned long long)pack.duplicates);
    fprintf(stderr, "\n");
    return 1;
}

#endif
