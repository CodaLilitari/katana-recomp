/* Films (kr_film.h): what is made of streams that are written here, against pictures and sound worked out by the book.
 *
 * A stream is made of random choices: every kind of picture and macroblock, vectors of all lengths, coefficients of all sizes. What
 * is expected comes from the choices and not from the stream, with the formulas as they stand in ISO/IEC 11172-2 and a cosine
 * transform in floats. The codes are the decoder's own tables, in which a mistake would not be found here: KR_FILM_OUT=FILE writes
 * such a video for another decoder to look at (docs/films.md), without what the standard does not allow or what overflows elsewhere.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "../runtime/lib/kr_mpeg.c"

#include <math.h>
#include <stdio.h>

#define CHECK(what) do { if (!(what)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #what); exit(1); } } while (0)

static uint64_t seed = 0x9E3779B97F4A7C15u;
static unsigned any(unsigned count) {                   /* 0 to count - 1 */
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return (unsigned)((seed >> 24) % count);
}

/* ---- writing bits ------------------------------------------------------------------------------------------------------------ */

static uint8_t video[1 << 23];
static size_t video_bits;
static void put(uint32_t value, unsigned count) {
    while (count--) {
        if (value >> count & 1u) video[video_bits / 8] |= (uint8_t)(0x80 >> video_bits % 8);
        video_bits++;
        CHECK(video_bits < 8 * sizeof video);
    }
}
static void begin(unsigned what) {                      /* a start code */
    while (video_bits % 8) put(0, 1);
    put(1, 24);
    put(what, 8);
}
static int has_code(const struct code *table, int value) {
    while (table->bits && table->value != value) table++;
    return table->bits != NULL;
}
static void put_code(const struct code *table, int value) {
    while (table->bits && table->value != value) table++;
    CHECK(table->bits);
    for (const char *bit = table->bits; *bit; bit++) put(*bit == '1', 1);
}

/* ---- what is chosen ------------------------------------------------------------------------------------------------------------- */

enum { WIDTH = 104, HEIGHT = 72, COLUMNS = 7, ROWS = 5, ALL = COLUMNS * ROWS, PICTURES = 60, STRIDE = 16 * COLUMNS,
       LUMA = 256 * ALL, WHOLE = LUMA * 3 / 2 };
struct choice {
    int kind, shown;                                    /* 1 for I, 2 for P, 3 for B; and when it is shown */
    int full[2], bits[2];                               /* for vectors, forward and backward */
    struct part {
        int left_out, type, scale, pattern;
        struct vector move[2];
        int level[6][64];                               /* in the order in which they are written; of a DC the value itself */
    } parts[ALL];
};
static struct choice choices[PICTURES];
static int tame;                                        /* No vector leads out of the picture or counts whole pixels, and differences are small. */
static uint8_t matrices[2][64];                         /* in natural order: for intra blocks and for others */

static void choose_block(int *level, int intra) {
    int place = intra ? 0 : -1;
    if (intra) level[0] = (int)any(256);
    for (int left = (int)any(intra ? 12 : 9) + !intra; left > 0; left--) {
        place += 1 + (any(3) ? 0 : (int)any(any(8) ? 6 : 40));
        if (place > 63) break;
        int size = 1 + (int)any(any(4) ? 3 : any(6) ? 40 : 255);
        level[place] = any(2) ? size : -size;
    }
    int found = 0;
    for (int i = 0; i < 64; i++) found |= level[i];
    if (!intra && !found) level[any(64)] = 1;           /* A block that is there has something in it. */
}

static int move_from(int at, int room, int range) {     /* for a macroblock that lies there, in half pixels */
    int low = -range, high = range - 1;
    if (tame && low < -2 * at) low = -2 * at;
    if (tame && high > 2 * (room - 16 - at)) high = 2 * (room - 16 - at);
    return low + (int)any((unsigned)(high - low + 1));
}

static void choose(struct choice *c, int kind) {
    static const struct code *const types[] = {NULL, types_in_i, types_in_p, types_in_b};
    c->kind = kind;
    for (int way = 0; way < 2; way++) {
        c->full[way] = !any(4) && !tame;
        c->bits[way] = (int)any(5);
    }
    int scale = 1, long_run = 0;
    for (int i = 0; i < ALL; i++) {
        struct part *p = &c->parts[i], *before = i ? p - 1 : NULL;
        if (kind > 1 && !long_run && i && !any(25)) long_run = 34 + (int)any(4);
        int may = kind > 1 && i && i < ALL - 1 && !(kind == 3 && (before->type & INTRA || tame));
        if (may && (long_run || !any(5))) {
            if (long_run) long_run--;
            p->left_out = 1;
            p->type = kind == 2 ? FORWARD : before->type & (FORWARD | BACKWARD);
            if (kind == 3) memcpy(p->move, before->move, sizeof p->move);
            continue;
        }
        const struct code *type = types[kind];
        unsigned count = 0;
        while (type[count].bits) count++;
        p->type = type[any(count)].value;
        if (kind == 3 && any(3) && p->type & INTRA) p->type = FORWARD | BACKWARD | PATTERN;
        if (p->type & NEW_SCALE) scale = 1 + (int)any(tame ? 2 : 31);
        p->scale = scale;
        for (int way = 0; way < 2; way++) {
            int range = 16 << c->bits[way];
            if (p->type & (way ? BACKWARD : FORWARD))
                p->move[way] = any(4) ? (struct vector){move_from(i % COLUMNS * 16, 16 * COLUMNS, range), move_from(i / COLUMNS * 16, 16 * ROWS, range)}
                                      : (struct vector){0, 0};
        }
        p->pattern = p->type & INTRA ? 63 : p->type & PATTERN ? 1 + (int)any(63) : 0;
        for (int b = 0; b < 6; b++)
            if (p->pattern & 32 >> b) choose_block(p->level[b], p->type & INTRA);
    }
}

/* ---- and written ------------------------------------------------------------------------------------------------------------------- */

static void put_difference(int difference, int bits) {
    int range = 16 << bits, size;
    if (difference < -range) difference += 2 * range;
    if (difference >= range) difference -= 2 * range;
    size = abs(difference) - 1;
    put_code(motions, difference ? (size >> bits) + 1 : 0);
    if (!difference) return;
    put(difference < 0, 1);
    put((uint32_t)(size & ((1 << bits) - 1)), (unsigned)bits);
}

static void put_block(const int *level, int intra, int plane, int *dc) {
    int run = 0, first = !intra;
    if (intra) {
        int difference = level[0] - dc[plane], size = 0;
        while (abs(difference) >> size) size++;
        put_code(plane ? chroma_sizes : luma_sizes, size);
        put((uint32_t)(difference < 0 ? difference + (1 << size) - 1 : difference), (unsigned)size);
        dc[plane] = level[0];
    }
    for (int i = intra; i < 64; i++) {
        int size = abs(level[i]);
        if (!size) {
            run++;
            continue;
        }
        if (first && !run && size == 1) {
            put(1, 1);
            put(level[i] < 0, 1);
        } else if (size < 256 && has_code(coefficients, RUN(run, size))) {
            put_code(coefficients, RUN(run, size));
            put(level[i] < 0, 1);
        } else {
            put_code(coefficients, ESCAPE);
            put((uint32_t)run, 6);
            if (size > 127) put(level[i] < 0 ? 128 : 0, 8);
            put((uint32_t)level[i] & 255u, 8);
        }
        first = run = 0;
    }
    put_code(coefficients, END_OF_BLOCK);
}

static void write_picture(const struct choice *c) {
    static const struct code *const types[] = {NULL, types_in_i, types_in_p, types_in_b};
    begin(0x00);
    put((uint32_t)c->shown & 1023u, 10);
    put((uint32_t)c->kind, 3);
    put(0xFFFF, 16);
    for (int way = 0; way < c->kind - 1; way++) {
        put((uint32_t)c->full[way], 1);
        put((uint32_t)c->bits[way] + 1u, 3);
    }
    put(0, 1);
    struct vector last[2] = {{0, 0}, {0, 0}};
    int dc[3] = {128, 128, 128}, address = -1, in_slice = 0;
    for (int i = 0; i < ALL; i++) {
        const struct part *p = &c->parts[i];
        if (p->left_out) {
            dc[0] = dc[1] = dc[2] = 128;
            if (c->kind == 2) last[0] = (struct vector){0, 0};
            continue;
        }
        int ends = i == ALL - 1 || c->parts[i - (i > 0)].left_out ? 0 : !any(6);
        if (!in_slice || ends) {                        /* A slice may begin anywhere, and go on over rows. */
            begin(1u + (unsigned)(i / COLUMNS));
            put((uint32_t)(p->scale ? p->scale : 1), 5);
            while (!any(8)) {
                put(1, 1);
                put(any(256), 8);
            }
            put(0, 1);
            address = i / COLUMNS * COLUMNS - 1;
            dc[0] = dc[1] = dc[2] = 128;
            last[0] = last[1] = (struct vector){0, 0};
            in_slice = 1;
        }
        while (!any(12)) put_code(addresses, STUFFING);
        for (; i - address > 33; address += 33) put_code(addresses, ESCAPE);
        put_code(addresses, i - address);
        address = i;
        put_code(types[c->kind], p->type);
        if (p->type & NEW_SCALE) put((uint32_t)p->scale, 5);
        for (int way = 0; way < 2; way++) {
            if (!(p->type & (way ? BACKWARD : FORWARD))) continue;
            put_difference(p->move[way].x - last[way].x, c->bits[way]);
            put_difference(p->move[way].y - last[way].y, c->bits[way]);
            last[way] = p->move[way];
        }
        if (p->type & PATTERN) put_code(patterns, p->pattern);
        if (p->type & INTRA) last[0] = last[1] = (struct vector){0, 0};
        else dc[0] = dc[1] = dc[2] = 128;
        if (c->kind == 2 && !(p->type & FORWARD)) last[0] = (struct vector){0, 0};
        for (int b = 0; b < 6; b++)
            if (p->pattern & 32 >> b) put_block(p->level[b], p->type & INTRA, b < 4 ? 0 : b - 3, dc);
    }
}

static void write_sequence(void) {
    begin(0xB3);
    put(WIDTH, 12);
    put(HEIGHT, 12);
    put(1, 4);
    put(4, 4);                                          /* 30,000 in 1,001 seconds */
    put(0x3FFFF, 18);
    put(1, 1);
    put(20, 10);
    put(0, 1);
    for (int m = 0; m < 2; m++) {
        put(1, 1);
        for (int i = 0; i < 64; i++) put(matrices[m][zigzag[i]], 8);
    }
    begin(0xB2);                                        /* somebody's own data */
    for (int i = 0; i < 20; i++) put(1 + any(255), 8);
    begin(0xB8);
    put(1u << 12, 25);
    put(0, 2);
}

/* ---- by the book ----------------------------------------------------------------------------------------------------------------------- */

static uint8_t made[PICTURES][WHOLE];                   /* what the decoder made, by when it is shown */

static int sign(int v) { return (v > 0) - (v < 0); }
static int rounded(double v) { return (int)floor(v + 0.5); }
static int at_most(int v, int low, int high) { return v < low ? low : v > high ? high : v; }

static void inverse(const int *f, double *result) {
    static double cosine[8][8];
    if (!cosine[0][0])
        for (int x = 0; x < 8; x++)
            for (int u = 0; u < 8; u++) cosine[x][u] = cos((2 * x + 1) * u * acos(-1.0) / 16.0) * (u ? 0.5 : sqrt(0.125));
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            double sum = 0;
            for (int v = 0; v < 8; v++)
                for (int u = 0; u < 8; u++) sum += cosine[y][v] * cosine[x][u] * f[8 * v + u];
            result[8 * y + x] = sum;
        }
}

static const uint8_t *plane_of(const uint8_t *picture, int plane) { return picture + (plane ? LUMA + (plane - 1) * LUMA / 4 : 0); }

static int pixel(const uint8_t *picture, int plane, int x, int y) {
    int stride = plane ? STRIDE / 2 : STRIDE, rows = (plane ? 8 : 16) * ROWS;
    return plane_of(picture, plane)[at_most(y, 0, rows - 1) * stride + at_most(x, 0, stride - 1)];
}
static int from_there(const uint8_t *picture, int plane, struct vector v, int full, int x, int y) {
    int right = full ? 2 * v.x : v.x, down = full ? 2 * v.y : v.y;
    if (plane) right /= 2, down /= 2;
    int whole_x = right >> 1, whole_y = down >> 1, half_x = right - 2 * whole_x, half_y = down - 2 * whole_y;
    x += whole_x;
    y += whole_y;
    if (!half_x && !half_y) return pixel(picture, plane, x, y);
    if (half_x && half_y)
        return rounded((pixel(picture, plane, x, y) + pixel(picture, plane, x + 1, y) + pixel(picture, plane, x, y + 1) +
                        pixel(picture, plane, x + 1, y + 1)) / 4.0);
    return rounded((pixel(picture, plane, x, y) + pixel(picture, plane, x + half_x, y + half_y)) / 2.0);
}

/* For how many pixels the decoder's picture is not that. One in the middle between two values can be either. */
#define NEAR 0.01
static unsigned look_at(const struct choice *c, const uint8_t *before, const uint8_t *after) {
    const uint8_t *shown = made[c->shown];
    int scale = 1;
    unsigned wrong = 0;
    for (int i = 0; i < ALL; i++) {
        const struct part *p = &c->parts[i];
        if (!p->left_out) scale = p->scale;
        for (int b = 0; b < 6; b++) {
            int plane = b < 4 ? 0 : b - 3, size = plane ? 8 : 16, stride = plane ? STRIDE / 2 : STRIDE;
            int left = i % COLUMNS * size + (b < 4 ? b % 2 * 8 : 0), top = i / COLUMNS * size + (b < 4 ? b / 2 * 8 : 0);
            int f[64] = {0};
            double difference[64] = {0};
            if (p->pattern & 32 >> b) {
                int intra = (p->type & INTRA) != 0;
                for (int n = 0; n < 64; n++) {
                    int level = p->level[b][n], place = zigzag[n], v;
                    v = (2 * level + (intra ? 0 : sign(level))) * scale * matrices[!intra][place] / 16;
                    if (!(v & 1)) v -= sign(v);
                    f[place] = intra && !n ? 8 * level : at_most(v, -2048, 2047);
                }
                inverse(f, difference);
            }
            for (int n = 0; n < 64; n++) {
                int x = left + n % 8, y = top + n / 8, expected = 0;
                if (!(p->type & INTRA)) {
                    int forward = c->kind == 2 || p->type & FORWARD, backward = c->kind == 3 && p->type & BACKWARD;
                    int one = forward ? from_there(before, plane, p->move[0], c->full[0], x, y) : 0;
                    int other = backward ? from_there(after, plane, p->move[1], c->full[1], x, y) : 0;
                    expected = forward && backward ? rounded((one + other) / 2.0) : one + other;
                }
                int is = plane_of(shown, plane)[y * stride + x];
                wrong += is < at_most(expected + rounded(difference[n] - NEAR), 0, 255) || is > at_most(expected + rounded(difference[n] + NEAR), 0, 255);
            }
        }
    }
    return wrong;
}

static void keep(const struct kr_film_picture *p, uint8_t *to) {
    CHECK(p->width == WIDTH && p->height == HEIGHT && p->stride == STRIDE && p->chroma_stride == STRIDE / 2);
    memcpy(to, p->y, LUMA);
    memcpy(to + LUMA, p->cb, LUMA / 4);
    memcpy(to + LUMA + LUMA / 4, p->cr, LUMA / 4);
}

static void make_video(void) {
    static const char order[] = "IPPBBPBIBBPBPBBBP";
    memset(choices, 0, sizeof choices);
    memset(video, 0, sizeof video);
    video_bits = 0;
    for (int m = 0; m < 2; m++)
        for (int i = 0; i < 64; i++) matrices[m][i] = (uint8_t)(!m && !i ? 8 : tame ? 8 + any(9) : 1 + any(any(4) ? 64 : 255));
    /* One is shown when the next one that is not a B comes, or at the end. */
    int waits = -1, next = 0;
    for (int i = 0; i < PICTURES; i++) {
        char kind = order[(size_t)i % (sizeof order - 1)];
        choose(&choices[i], kind == 'I' ? 1 : kind == 'P' ? 2 : 3);
        if (kind == 'B') {
            choices[i].shown = next++;
        } else {
            if (waits >= 0) choices[waits].shown = next++;
            waits = i;
        }
    }
    choices[waits].shown = next;
    write_sequence();
    for (int i = 0; i < PICTURES; i++) write_picture(&choices[i]);
    begin(0xB7);
}

static void test_video(void) {
    make_video();
    kr_mpeg *m = kr_mpeg_create();
    unsigned width, height, pictures, seconds;
    int count = 0;
    CHECK(m && !kr_mpeg_about(m, &width, &height, &pictures, &seconds));
    for (size_t at = 0, bytes = video_bits / 8; at < bytes || count < PICTURES;) {
        const struct kr_film_picture *p = kr_mpeg_next(m, at == bytes);
        if (p) {
            CHECK(count < PICTURES);
            keep(p, made[count++]);
            continue;
        }
        CHECK(at < bytes);
        size_t some = 1 + any(any(3) ? 100 : 20000);
        if (some > bytes - at) some = bytes - at;
        CHECK(kr_mpeg_feed(m, video + at, some));
        at += some;
    }
    CHECK(!kr_mpeg_next(m, 1) && kr_mpeg_about(m, &width, &height, &pictures, &seconds));
    CHECK(width == WIDTH && height == HEIGHT && pictures == 30000 && seconds == 1001);
    kr_mpeg_free(m);

    int older = -1, newer = -1, used = 0;
    for (int i = 0; i < PICTURES; i++) {
        const struct choice *c = &choices[i];
        if (c->kind < 3) older = newer, newer = i;
        unsigned wrong = look_at(c, older < 0 ? NULL : made[choices[older].shown], made[choices[newer].shown]);
        if (wrong) fprintf(stderr, "picture %d of kind %d has %u wrong pixels\n", i, c->kind, wrong);
        CHECK(!wrong);
        used |= 1 << c->kind;
    }
    CHECK(used == 14);
    printf("Films: %d pictures by the book, from %zu bytes\n", PICTURES, video_bits / 8);
}

/* ---- sound -------------------------------------------------------------------------------------------------------------------------------- */

enum { BLOCKS = 3000, SAMPLES = 32 * BLOCKS - 7, RATE = 32000, PASS = 500 };
static uint8_t adx[2][64 + 36 * BLOCKS];
static size_t adx_bytes[2];
static int16_t heard[2][2][32 * BLOCKS];

static void test_sound(void) {
    for (int stereo = 0; stereo < 2; stereo++) {
        uint8_t *at = adx[stereo];
        static const uint8_t beginning[] = {0x80, 0, 0, 40, 3, 18, 4, 1, 0, 0, RATE >> 8, RATE & 255,
                                            0, SAMPLES >> 16, SAMPLES >> 8 & 255, SAMPLES & 255, PASS >> 8, PASS & 255, 3, 0};
        memcpy(at, beginning, sizeof beginning);
        at[7] = (uint8_t)(1 + stereo);
        at += 44;
        double z = cos(2.0 * acos(-1.0) * PASS / RATE), a = sqrt(2.0) - z, b = sqrt(2.0) - 1.0, k = (a - sqrt((a + b) * (a - b))) / b;
        double first = trunc(8192.0 * k) / 4096.0, second = trunc(-4096.0 * k * k) / 4096.0, before[2][2] = {{0}};
        for (int n = 0; n < BLOCKS; n++) {
            for (int channel = 0; channel <= stereo; channel++, at += 18) {
                unsigned scale = any(4) ? any(300) : any(0x2000);
                at[0] = (uint8_t)(scale >> 8);
                at[1] = (uint8_t)scale;
                for (int i = 0; i < 32; i++) {
                    int step = (int)any(16) - 8;
                    at[2 + i / 2] |= (uint8_t)((step & 15) << (i & 1 ? 0 : 4));
                    double v = step * (scale + 1.0) + first * before[channel][0] + second * before[channel][1];
                    before[channel][1] = before[channel][0];
                    before[channel][0] = v;
                    heard[stereo][channel][32 * n + i] = (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : floor(v));
                }
            }
        }
        adx_bytes[stereo] = (size_t)(at - adx[stereo]);
        if (!stereo) memcpy(heard[0][1], heard[0][0], sizeof heard[0][0]);
    }
}

/* ---- films ----------------------------------------------------------------------------------------------------------------------------------- */

static uint8_t file[1 << 24];
static size_t file_bytes;
static void add(const void *data, size_t bytes) {
    CHECK(file_bytes + bytes <= sizeof file);
    memcpy(file + file_bytes, data, bytes);
    file_bytes += bytes;
}
static void add_packet(unsigned stream, const uint8_t *data, size_t bytes) {
    static const uint8_t pack[] = {0, 0, 1, 0xBA, 0x21, 0, 1, 0, 1, 0x80, 0x4E, 1}, times[] = {0x31, 0, 1, 0, 1, 0x11, 0, 1, 0, 1};
    uint8_t before[40], *at = before;
    if (any(2)) add(pack, sizeof pack);
    if (stream == 0xE0 || stream == 0xC0) {
        for (unsigned i = any(8); i; i--) *at++ = 0xFF;
        if (any(2)) *at++ = 0x60, *at++ = 0x2E;
        switch (any(3)) {
        case 0: *at++ = 0x0F; break;
        case 1: memcpy(at, times, 5), at[0] = 0x21, at += 5; break;
        default: memcpy(at, times, 10), at += 10; break;
        }
    }
    size_t all = bytes + (size_t)(at - before);
    uint8_t head[] = {0, 0, 1, (uint8_t)stream, (uint8_t)(all >> 8), (uint8_t)all};
    add(head, sizeof head);
    add(before, (size_t)(at - before));
    add(data, bytes);
}
static void make_film(int stereo) {
    static const uint8_t end[] = {0, 0, 1, 0xB9};
    size_t seen = 0, sounds = 0, bytes = video_bits / 8;
    file_bytes = 0;
    while (seen < bytes || sounds < adx_bytes[stereo]) {
        int which = (int)any(9);
        size_t some = 1 + any(any(20) ? 2000 : 60000);
        if (which == 0) add_packet(0xBE, adx[0], some % 1000);                  /* CRI's own, to fill up, and one more sound */
        if (which == 1) add_packet(any(2) ? 0xBF : 0xC1, adx[0], some % 1000);
        if (which > 4) {
            if (some > bytes - seen) some = bytes - seen;
            if (some) add_packet(0xE0, video + seen, some);
            seen += some;
        } else if (which > 1) {
            if (some > adx_bytes[stereo] - sounds) some = adx_bytes[stereo] - sounds;
            if (some) add_packet(0xC0, adx[stereo] + sounds, some);
            sounds += some;
        }
    }
    add(end, sizeof end);
}

static unsigned reads;
static size_t from_memory(void *user, uint64_t offset, void *to, size_t bytes) {
    CHECK(user == file && offset <= file_bytes);
    reads++;
    if (bytes > file_bytes - offset) bytes = (size_t)(file_bytes - offset);
    if (bytes > 1 && !any(3)) bytes = 1 + any((unsigned)bytes);                 /* sometimes less than one asks for */
    memcpy(to, file + offset, bytes);
    return bytes;
}

static void test_film(int stereo) {
    make_film(stereo);
    kr_film *f = kr_film_open(from_memory, file);
    CHECK(f);
    const struct kr_film_about *a = kr_film_about(f);
    CHECK(a->width == WIDTH && a->height == HEIGHT && a->pictures == 30000 && a->seconds == 1001);
    CHECK(a->channels == 1u + (unsigned)stereo && a->rate == RATE && a->samples == SAMPLES);
    int count = 0;
    unsigned samples = 0;
    static uint8_t picture[WHOLE];
    for (int over = 0; over < 2;) {
        over = 0;
        if (any(2) || samples == SAMPLES) {
            const struct kr_film_picture *p = kr_film_next(f);
            if (p) {
                CHECK(count < PICTURES);
                keep(p, picture);
                CHECK(!memcmp(picture, made[count++], WHOLE));
            } else {
                CHECK(count == PICTURES);
            }
        }
        int16_t left[1000], right[1000];
        unsigned wanted = any(1000), got = kr_film_sound(f, left, right, wanted);
        CHECK(got == wanted || samples + got == SAMPLES);
        for (unsigned i = 0; i < got; i++, samples++)
            CHECK(abs(left[i] - heard[stereo][0][samples]) <= 1 && abs(right[i] - heard[stereo][1][samples]) <= 1);
        over = (count == PICTURES) + (samples == SAMPLES);
    }
    CHECK(!kr_film_next(f));
    kr_film_close(f);
}

static void expect_picture(const struct kr_film_picture *p, unsigned number) {
    uint8_t pixels[WHOLE];
    CHECK(p && number < PICTURES);
    keep(p, pixels);
    CHECK(!memcmp(pixels, made[number], WHOLE));
}

/* A rewind moves the game back. Neither a decoder nor an address in it belongs in the saved state. */
static void test_rewind(int stereo) {
    make_film(stereo);
    kr_film *f = kr_film_open(from_memory, file);
    CHECK(f);
    for (unsigned i = 0; i < 15; i++) expect_picture(kr_film_picture_at(f, i), i);
    int16_t left[1000], right[1000], a[1000], b[1000];
    CHECK(kr_film_sound_at(f, 16000, left, right, 1000) == 1000);  /* across the ring's end */
    unsigned before = reads;
    expect_picture(kr_film_picture_at(f, 10), 10);
    expect_picture(kr_film_next(f), 11);
    CHECK(kr_film_sound_at(f, 16000, a, b, 900) == 900);
    CHECK(kr_film_sound(f, a + 900, b + 900, 100) == 100);
    CHECK(!memcmp(left, a, sizeof a) && !memcmp(right, b, sizeof b));
    CHECK(reads == before);
    CHECK(kr_film_sound_at(f, 16900, a, b, 1000) == 1000);       /* remembered, then new */
    for (unsigned i = 0; i < 1000; i++) {
        CHECK(abs(a[i] - heard[stereo][0][16900 + i]) <= 1);
        CHECK(abs(b[i] - heard[stereo][1][16900 + i]) <= 1);
    }
    expect_picture(kr_film_picture_at(f, 0), 0);                /* too old, read the file again */
    CHECK(reads > before && kr_film_sound(f, a, b, 1) == 1);
    CHECK(abs(a[0] - heard[stereo][0][17900]) <= 1 && abs(b[0] - heard[stereo][1][17900]) <= 1);
    CHECK(kr_film_sound_at(f, 0, a, b, 1) == 1);
    CHECK(abs(a[0] - heard[stereo][0][0]) <= 1 && abs(b[0] - heard[stereo][1][0]) <= 1);
    expect_picture(kr_film_next(f), 1);                         /* the other position is still right */
    expect_picture(kr_film_picture_at(f, PICTURES - 1), PICTURES - 1);
    CHECK(!kr_film_next(f));
    CHECK(kr_film_sound_at(f, SAMPLES - 7, a, b, 1000) == 7);
    CHECK(!kr_film_sound(f, a, b, 1));
    CHECK(!kr_film_sound_at(f, UINT32_MAX, a, b, 1));
    CHECK(kr_film_sound_at(f, 16000, a, b, 1000) == 1000);
    CHECK(!memcmp(left, a, sizeof a) && !memcmp(right, b, sizeof b));
    kr_film_close(f);
}

/* Whatever is in a file, it comes to an end, and nothing is touched that is not a film's. */
static void test_nonsense(void) {
    static uint8_t good[1 << 24];
    size_t bytes = file_bytes;
    unsigned opened = 0, pictures = 0;
    memcpy(good, file, bytes);
    for (int turn = 0; turn < 60; turn++) {
        memcpy(file, good, bytes);
        file_bytes = turn % 4 ? bytes : any((unsigned)bytes);
        for (unsigned i = 1u << any(12); i; i--) file[any((unsigned)bytes)] = (uint8_t)any(256);
        kr_film *f = kr_film_open(from_memory, file);
        if (!f) continue;
        opened++;
        int16_t left[500], right[500];
        for (int more = 1; more;) {
            more = kr_film_next(f) != NULL;
            pictures += (unsigned)more;
            more |= kr_film_sound(f, left, right, 500) == 500;
        }
        kr_film_close(f);
    }
    CHECK(opened > 20 && pictures > 500);
    file_bytes = 0;
    CHECK(!kr_film_open(from_memory, file));
    kr_film_close(NULL);
    printf("Films: %u damaged ones opened, %u pictures of them\n", opened, pictures);
}

int main(void) {
    const char *out = getenv("KR_FILM_OUT");
    make_tables();
    if (out) {
        tame = 1;
        make_video();
        FILE *f = fopen(out, "wb");
        CHECK(f && fwrite(video, 1, video_bits / 8, f) == video_bits / 8 && !fclose(f));
        return 0;
    }
    test_video();
    test_sound();
    for (int stereo = 0; stereo < 2; stereo++) test_film(stereo);
    for (int stereo = 0; stereo < 2; stereo++) test_rewind(stereo);
    test_nonsense();
    puts("Film tests passed");
    return 0;
}
