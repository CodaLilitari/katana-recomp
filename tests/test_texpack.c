/* Texture packs without a window: digests, names, a pack's index and the images kept.
 * Link with runtime/play/kr_texpack.c. The digests were worked out with a separate
 * implementation of the same definition (64-bit FNV-1a, Python).
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_texpack.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_digest(void) {
    static const uint32_t two[2] = {0xFF102030u, 0x00000000u}, one[1] = {0x12345678u};
    assert(kr_texpack_digest(2, 1, two) == UINT64_C(0x448FB6F93D46EF87));
    assert(kr_texpack_digest(1, 1, one) == UINT64_C(0x941A4D093BCCA9B5));
    assert(kr_texpack_digest(0, 0, NULL) == UINT64_C(0xA8C7F832281A39C5));
    uint32_t six[6];
    for (unsigned i = 0; i < 6u; i++) six[i] = 0xFF000000u | i * 0x010203u;
    assert(kr_texpack_digest(3, 2, six) == UINT64_C(0x83A7B949F0C1A45C));
    assert(kr_texpack_digest(2, 3, six) != kr_texpack_digest(3, 2, six));     /* the shape counts */
}

static void test_names(void) {
    uint64_t d = 0;
    assert(kr_texpack_name_digest("256x256-1f0e5a2b9c3d4e7f.png", &d) && d == UINT64_C(0x1F0E5A2B9C3D4E7F));
    assert(kr_texpack_name_digest("pack/rock/WALL_ABCDEF0123456789.PNG", &d) && d == UINT64_C(0xABCDEF0123456789));
    assert(kr_texpack_name_digest("0000000000000001.png", &d) && d == 1u);
    d = 7;
    static const char *const not_pack[] = {
        "x1f0e5a2b9c3d4e7f0.png",     /* seventeen hex digits: which sixteen? */
        "-1f0e5a2b9c3d4e7.png",       /* fifteen */
        "-1f0e5a2b9c3d4e7g.png",
        "-1f0e5a2b9c3d4e7f.png2",
        "-1f0e5a2b9c3d4e7f.jpg",
        "1f0e5a2b9c3d4e7f.pn",
        ".png",
        "",
    };
    for (size_t i = 0; i < sizeof not_pack / sizeof *not_pack; i++) assert(!kr_texpack_name_digest(not_pack[i], &d));
    assert(d == 7);

    char name[KR_TEXPACK_NAME_MAX];
    kr_texpack_name(name, 64, 32, UINT64_C(0x0123456789ABCDEF));
    assert(!strcmp(name, "64x32-0123456789abcdef.png"));
    assert(kr_texpack_name_digest(name, &d) && d == UINT64_C(0x0123456789ABCDEF));
    kr_texpack_name(name, 1024, 1024, ~UINT64_C(0));
    assert(!strcmp(name, "1024x1024-ffffffffffffffff.png"));
}

static void test_index(void) {
    kr_texpack_index index = {0};
    assert(!kr_texpack_find(&index, 1));
    kr_texpack_sort(&index);
    static const char *const files[] = {
        "pack/b/stone-00000000000000ff.png", "pack/readme.txt", "pack/a/stone-00000000000000ff.png",
        "pack/sky-ffffffffffffffff.png", "pack/sub", "pack/first-0000000000000000.png", "pack/mid-8000000000000000.png",
    };
    unsigned added = 0;
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) added += (unsigned)kr_texpack_add(&index, files[i]);
    assert(added == 5);
    kr_texpack_sort(&index);
    assert(index.count == 4 && index.duplicates == 1);
    assert(!strcmp(kr_texpack_find(&index, 0xFF), "pack/a/stone-00000000000000ff.png"));   /* first by path */
    assert(!strcmp(kr_texpack_find(&index, 0), "pack/first-0000000000000000.png"));
    assert(!strcmp(kr_texpack_find(&index, ~UINT64_C(0)), "pack/sky-ffffffffffffffff.png"));
    assert(!strcmp(kr_texpack_find(&index, UINT64_C(1) << 63), "pack/mid-8000000000000000.png"));
    assert(!kr_texpack_find(&index, 1) && !kr_texpack_find(&index, 0xFE) && !kr_texpack_find(&index, ~UINT64_C(1)));

    /* Many images: every one is found. */
    kr_texpack_free(&index);
    assert(index.count == 0 && !index.entries);
    char path[64];
    for (unsigned i = 0; i < 1000u; i++) {
        snprintf(path, sizeof path, "p/%016llx.png", (unsigned long long)(i * UINT64_C(0x9E3779B97F4A7C15)));
        assert(kr_texpack_add(&index, path) == 1);
    }
    kr_texpack_sort(&index);
    assert(index.count == 1000 && !index.duplicates);
    for (unsigned i = 0; i < 1000u; i++) assert(kr_texpack_find(&index, i * UINT64_C(0x9E3779B97F4A7C15)));
    kr_texpack_free(&index);
}

static uint32_t *texels(unsigned n, uint32_t value) {
    uint32_t *p = malloc(n * sizeof *p);
    assert(p);
    for (unsigned i = 0; i < n; i++) p[i] = value;
    return p;
}

static void test_cache(void) {
    kr_texpack_cache cache = {.budget = 100};       /* six images of 16 bytes fit */
    assert(!kr_texpack_cached(&cache, 1));
    for (uint64_t d = 1; d <= 6; d++) {
        const kr_texpack_image *image = kr_texpack_keep(&cache, d, 2, 2, texels(4, (uint32_t)d));
        assert(image && image->digest == d && image->width == 2 && image->argb[3] == d);
    }
    assert(cache.count == 6 && cache.bytes == 96);
    assert(kr_texpack_cached(&cache, 1)->argb[0] == 1);        /* 1 is now the most recent */
    assert(kr_texpack_keep(&cache, 7, 2, 2, texels(4, 7)));      /* 2, the least recent, goes */
    assert(cache.count == 6 && !kr_texpack_cached(&cache, 2) && kr_texpack_cached(&cache, 1));

    /* An image that could not be read takes no room, and is kept so it is not tried again. */
    const kr_texpack_image *failed = kr_texpack_keep(&cache, 8, 0, 0, NULL);
    assert(failed && !failed->argb && cache.bytes == 96 && cache.count == 7);
    assert(kr_texpack_cached(&cache, 8) && !kr_texpack_cached(&cache, 8)->argb);

    /* One larger than the budget: all the others go, and it stays. */
    const kr_texpack_image *big = kr_texpack_keep(&cache, 9, 8, 8, texels(64, 9));
    assert(big && big->digest == 9 && cache.count == 1 && cache.bytes == 256);
    assert(kr_texpack_keep(&cache, 10, 2, 2, texels(4, 10)) && cache.count == 1 && kr_texpack_cached(&cache, 10));
    kr_texpack_cache_free(&cache);
    assert(cache.count == 0 && cache.bytes == 0 && cache.budget == 100);
}

int main(void) {
    test_digest();
    test_names();
    test_index();
    test_cache();
    puts("Texture pack tests passed");
    return 0;
}
