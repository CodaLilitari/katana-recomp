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
    assert(kr_texpack_position(&index, 0) == 0 && kr_texpack_position(&index, ~UINT64_C(0)) == 3 &&
           kr_texpack_position(&index, 5) == index.count);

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

static void test_upload_room(void) {
    assert(!kr_texpack_mip_bytes(0, 50));
    assert(!kr_texpack_mip_bytes(8193, 1));
    assert(kr_texpack_mip_bytes(1, 1) == 4);
    assert(kr_texpack_mip_bytes(7, 3) == 4 * (21 + 3 + 1));
    assert(kr_texpack_mip_bytes(1, 8) == 4 * (8 + 4 + 2 + 1));
    assert(kr_texpack_mip_bytes(8192, 8192) == 357913940);
    size_t used = 0;
    assert(kr_texpack_upload_room(&used, 512, 512));
    assert(!kr_texpack_upload_room(&used, 1024, 1024));
    for (unsigned i = 1; i < 4; i++) assert(kr_texpack_upload_room(&used, 512, 512));
    assert(!kr_texpack_upload_room(&used, 1, 1) && used == 1024u * 1024u);
    used = 0;
    assert(!kr_texpack_upload_room(&used, 0, 128));
    assert(kr_texpack_upload_room(&used, 2048, 2048));
    assert(!kr_texpack_upload_room(&used, 16, 16));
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

static void test_uses(void) {
    kr_texpack_uses set = {0};
    assert(!kr_texpack_noted(&set, 5));
    size_t count = 7;
    assert(!kr_texpack_noted_all(&set, &count) && count == 0);

    kr_texpack_use sky = {.digest = UINT64_C(0xC6BF7853A26C6F27), .width = 512, .height = 512, .format = "565-vq",
                          .wrap_u = KR_TEXPACK_REPEAT, .wrap_v = KR_TEXPACK_CLAMP, .lists = KR_TEXPACK_OPAQUE,
                          .filters = KR_TEXPACK_FILTERED};
    assert(kr_texpack_note(&set, &sky) == 1 && kr_texpack_note(&set, &sky) == 0 && set.count == 1);
    kr_texpack_use again = sky;                      /* the same, mirrored across and seen through */
    again.wrap_u = KR_TEXPACK_MIRROR;
    again.lists = KR_TEXPACK_TRANSLUCENT;
    again.alpha = 1;
    strcpy(again.format, "4444");                    /* the first use's format stays */
    assert(kr_texpack_note(&set, &again) == 1 && set.count == 1);
    const kr_texpack_use *u = kr_texpack_noted(&set, sky.digest);
    assert(u && u->wrap_u == (KR_TEXPACK_REPEAT | KR_TEXPACK_MIRROR) && u->wrap_v == KR_TEXPACK_CLAMP &&
           u->lists == (KR_TEXPACK_OPAQUE | KR_TEXPACK_TRANSLUCENT) && u->alpha == 1 && !strcmp(u->format, "565-vq"));
    kr_texpack_use none = {.digest = 9};             /* no size: not a texture's */
    assert(kr_texpack_note(&set, &none) == 0 && set.count == 1);

    /* Many: all kept, listed in the order of their names. */
    for (unsigned i = 0; i < 2000u; i++) {
        kr_texpack_use t = {.digest = i * UINT64_C(0x9E3779B97F4A7C15) + 1u, .width = 64u << (i % 3u), .height = 64,
                            .wrap_u = KR_TEXPACK_REPEAT, .wrap_v = KR_TEXPACK_REPEAT, .lists = KR_TEXPACK_OPAQUE,
                            .filters = KR_TEXPACK_POINT};
        assert(kr_texpack_note(&set, &t) == 1);
    }
    assert(set.count == 2001);
    kr_texpack_use *all = kr_texpack_noted_all(&set, &count);
    assert(all && count == 2001);
    for (size_t i = 1; i < count; i++) {
        char a[KR_TEXPACK_NAME_MAX], b[KR_TEXPACK_NAME_MAX];
        kr_texpack_name(a, all[i - 1].width, all[i - 1].height, all[i - 1].digest);
        kr_texpack_name(b, all[i].width, all[i].height, all[i].digest);
        assert(strcmp(a, b) < 0);
    }
    for (unsigned i = 0; i < 2000u; i++) assert(kr_texpack_noted(&set, i * UINT64_C(0x9E3779B97F4A7C15) + 1u));
    free(all);
    u = kr_texpack_noted(&set, sky.digest);                     /* the table has grown since */

    /* A line and back. */
    char line[KR_TEXPACK_LINE_MAX];
    size_t length = kr_texpack_use_line(line, sizeof line, u);
    assert(length == strlen(line));
    assert(!strcmp(line, "512x512-c6bf7853a26c6f27.png\t512\t512\t565-vq\trepeat,mirror\tclamp\topaque,translucent"
                         "\tseen\tbilinear"));
    kr_texpack_use back;
    assert(kr_texpack_use_parse(line, &back) && !memcmp(&back, u, sizeof back));
    strcat(line, "\r\n");
    assert(kr_texpack_use_parse(line, &back) && !memcmp(&back, u, sizeof back));
    assert(!kr_texpack_use_line(line, 20, u));                      /* too small */
    kr_texpack_use bare = {.digest = 1, .width = 8, .height = 8};
    assert(kr_texpack_use_line(line, sizeof line, &bare) &&
           !strcmp(line, "8x8-0000000000000001.png\t8\t8\t-\t-\t-\t-\tunseen\t-"));
    assert(kr_texpack_use_parse(line, &back) && !memcmp(&back, &bare, sizeof back));
    static const char *const not_lines[] = {
        KR_TEXPACK_LIST_HEADER,
        "# a comment",
        "",
        "8x8-0000000000000001.png\t8\t8\t565\trepeat\trepeat\topaque\tseen",                   /* eight fields */
        "8x8-0000000000000001.png\t8\t8\t565\trepeat\trepeat\topaque\tseen\tpoint\tmore",     /* ten */
        "8x8-0000000000000001.png\t8\t9\t565\trepeat\trepeat\topaque\tseen\tpoint",           /* not its name */
        "x-0000000000000001.png\t8\t8\t565\trepeat\trepeat\topaque\tseen\tpoint",
        "8x8-0000000000000001.png\t8\t8\t565\twrap\trepeat\topaque\tseen\tpoint",             /* no such word */
        "8x8-0000000000000001.png\t8\t8\t565\trepeat\trepeat\topaque\tmaybe\tpoint",
        "8x8-0000000000000001.png\t0\t8\t565\trepeat\trepeat\topaque\tseen\tpoint",
        "8x8-0000000000000001.png\t8\t8\t0123456789abcdef\trepeat\trepeat\topaque\tseen\tpoint",  /* format too long */
        "8x8-0000000000000001.png\t8\t8\t565\t\trepeat\topaque\tseen\tpoint",                 /* empty field */
    };
    for (size_t i = 0; i < sizeof not_lines / sizeof *not_lines; i++) assert(!kr_texpack_use_parse(not_lines[i], &back));
    kr_texpack_uses_free(&set);
    assert(!set.count && !set.uses && !kr_texpack_noted(&set, sky.digest));
}

/* A frame as the GPU drew it, and textures made from it the way a game copies one: in 16
 * bits, which loses the low bits, and back. */
static uint32_t rgb565(uint32_t c) {
    uint32_t r = (c >> 19) & 31u, g = (c >> 10) & 63u, b = (c >> 3) & 31u;
    return 0xFF000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

static void test_frame_copy(void) {
    enum { FW = 640, FH = 480 };
    uint32_t *frame = malloc(FW * FH * sizeof *frame), *tex = malloc(512 * 512 * sizeof *tex);
    assert(frame && tex);
    uint32_t seed = 1;
    for (unsigned i = 0; i < FW * FH; i++) {
        seed = seed * 1664525u + 1013904223u;
        frame[i] = 0x80000000u | (seed >> 8);
    }
    /* Demolition's: the frame in two, 512 and 128 wide, 512 high, below the frame's end left as it was. */
    for (unsigned y = 0; y < 512; y++)
        for (unsigned x = 0; x < 512; x++) tex[y * 512 + x] = y < FH ? rgb565(frame[y * FW + x]) : 0xFF000000u;
    assert(kr_texpack_frame_copy(frame, FW, FH, tex, 512, 512));
    for (unsigned y = 0; y < 512; y++)
        for (unsigned x = 0; x < 128; x++) tex[y * 128 + x] = y < FH ? rgb565(frame[y * FW + 512 + x]) : 0;
    assert(kr_texpack_frame_copy(frame, FW, FH, tex, 128, 512));
    /* Something drawn over a few of its texels still is one. */
    for (unsigned y = 0; y < 512; y += 16) tex[y * 128 + 5] = 0xFFFFFFFFu;
    assert(kr_texpack_frame_copy(frame, FW, FH, tex, 128, 512));

    /* Not one: wider than the frame, too small, shifted down a row, one colour, or the game's own art. */
    assert(!kr_texpack_frame_copy(frame, FW, FH, tex, 128, 4));
    assert(!kr_texpack_frame_copy(frame, 100, FH, tex, 128, 512));
    for (unsigned y = 0; y < 64; y++)
        for (unsigned x = 0; x < 64; x++) tex[y * 64 + x] = rgb565(frame[(y + 1) * FW + 100 + x]);
    assert(!kr_texpack_frame_copy(frame, FW, FH, tex, 64, 64));
    for (unsigned y = 0; y < 64; y++)
        for (unsigned x = 0; x < 64; x++) tex[y * 64 + x] = rgb565(frame[y * FW + 100 + x]);
    assert(kr_texpack_frame_copy(frame, FW, FH, tex, 64, 64));           /* there, it is */
    for (unsigned y = 32; y < 64; y++)                                    /* only its top half is */
        for (unsigned x = 0; x < 64; x++) tex[y * 64 + x] = rgb565(frame[(y + 200) * FW + 300 + x]);
    assert(!kr_texpack_frame_copy(frame, FW, FH, tex, 64, 64));
    for (unsigned i = 0; i < FW * FH; i++) frame[i] = 0xFF000000u;
    for (unsigned i = 0; i < 64 * 64; i++) tex[i] = 0xFF000000u;
    assert(!kr_texpack_frame_copy(frame, FW, FH, tex, 64, 64));           /* black on black */
    for (unsigned y = 0; y < 64; y++)
        for (unsigned x = 0; x < 64; x++) tex[y * 64 + x] = 0xFF000000u | (x * 4u) << 16 | (y * 4u) << 8;
    assert(!kr_texpack_frame_copy(frame, FW, FH, tex, 64, 64));
    assert(!kr_texpack_frame_copy(NULL, FW, FH, tex, 64, 64));
    free(frame);
    free(tex);
}

static void test_per_image_filters(void) {
    enum { W = 21, H = 13 };
    uint32_t a[W*H], original[W*H];
    for (unsigned i = 0; i < W*H; i++) a[i] = ((i % W) < 9 ? 0u : 0xFF000000u) | 0x00CDEFA1u;
    memcpy(original, a, sizeof a);
    kr_texpack_filter("kr-coverage-folder/1234.png", W, H, a);
    kr_texpack_filter("kr-gradient-1234.png", W, H, a);   /* not opaque */
    assert(!memcmp(a, original, sizeof a));
    kr_texpack_filter("pack\\kr-coverage-1234.png", W, H, a);
    for (unsigned i = 0; i < W*H; i++) {
        assert((a[i] & 0xFFFFFFu) == 0xCDEFA1u);
        assert(a[i] == a[i % W]);                        /* rectangular image, clamped borders */
    }
    assert(!(a[0] >> 24) && (a[W-1] >> 24) == 255u);
    assert((a[8] >> 24) > 0 && (a[8] >> 24) < 128 && (a[9] >> 24) > 128 && (a[9] >> 24) < 255);
    memcpy(original, a, sizeof a);
    kr_texpack_filter("kr-coverage-1234.png", W, H, a);  /* preserve authored alpha */
    assert(!memcmp(a, original, sizeof a));
    for (unsigned i = 0; i < W*H; i++) a[i] = i % 2 ? 0xFF808080u : 0xFF7A7678u;
    a[0] = 0xFFEE2200u;
    kr_texpack_filter("pack/kr-gradient-1234.png", W, H, a);
    assert(a[0] == 0xFFEE2200u);                          /* high-contrast edge */
    assert(a[W*6+9] == 0xFF7D7B7Cu && a[W*6+10] == a[W*6+9]);
    kr_texpack_filter("kr-coverage-1234.png", 2, 1, a);
    assert(a[0] == 0xFFEE2200u);
}

int main(void) {
    test_per_image_filters();
    test_digest();
    test_names();
    test_index();
    test_upload_room();
    test_cache();
    test_uses();
    test_frame_copy();
    puts("Texture pack tests passed");
    return 0;
}
