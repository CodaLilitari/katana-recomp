/* An MPEG-1 video decoder, written from ISO/IEC 11172-2 (numbers of clauses and tables are that standard's).
 *
 * Whole numbers throughout, so every system gets the same pictures. Vectors may point past the edge of a picture, where its
 * last row or column goes on. A slice that makes no sense ends there, and what it would have changed stays as it was.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_mpeg.h"

#include <stdlib.h>
#include <string.h>

/* ---- codes of variable length (annex B) --------------------------------------------------------------------------------- */

struct code { const char *bits; int value; };
struct entry { int16_t value; uint8_t length; };        /* length 0: there is no such code */

enum { STUFFING = -1, ESCAPE = -2, END_OF_BLOCK = -3, WRONG = -4 };

static const struct code addresses[] = {                /* B.1: how many macroblocks further */
    {"1", 1}, {"011", 2}, {"010", 3}, {"0011", 4}, {"0010", 5}, {"00011", 6}, {"00010", 7}, {"0000111", 8}, {"0000110", 9},
    {"00001011", 10}, {"00001010", 11}, {"00001001", 12}, {"00001000", 13}, {"00000111", 14}, {"00000110", 15},
    {"0000010111", 16}, {"0000010110", 17}, {"0000010101", 18}, {"0000010100", 19}, {"0000010011", 20}, {"0000010010", 21},
    {"00000100011", 22}, {"00000100010", 23}, {"00000100001", 24}, {"00000100000", 25}, {"00000011111", 26},
    {"00000011110", 27}, {"00000011101", 28}, {"00000011100", 29}, {"00000011011", 30}, {"00000011010", 31},
    {"00000011001", 32}, {"00000011000", 33}, {"00000001111", STUFFING}, {"00000001000", ESCAPE}, {0, 0}};

enum { INTRA = 1, PATTERN = 2, BACKWARD = 4, FORWARD = 8, NEW_SCALE = 16 };
static const struct code types_in_i[] = {{"1", INTRA}, {"01", INTRA | NEW_SCALE}, {0, 0}};                      /* B.2a */
static const struct code types_in_p[] = {                                                                       /* B.2b */
    {"1", FORWARD | PATTERN}, {"01", PATTERN}, {"001", FORWARD}, {"00011", INTRA}, {"00010", FORWARD | PATTERN | NEW_SCALE},
    {"00001", PATTERN | NEW_SCALE}, {"000001", INTRA | NEW_SCALE}, {0, 0}};
static const struct code types_in_b[] = {                                                                       /* B.2c */
    {"10", FORWARD | BACKWARD}, {"11", FORWARD | BACKWARD | PATTERN}, {"010", BACKWARD}, {"011", BACKWARD | PATTERN},
    {"0010", FORWARD}, {"0011", FORWARD | PATTERN}, {"00011", INTRA}, {"00010", FORWARD | BACKWARD | PATTERN | NEW_SCALE},
    {"000011", FORWARD | PATTERN | NEW_SCALE}, {"000010", BACKWARD | PATTERN | NEW_SCALE}, {"000001", INTRA | NEW_SCALE}, {0, 0}};

static const struct code patterns[] = {                 /* B.3: which of the six blocks there are */
    {"111", 60}, {"1101", 4}, {"1100", 8}, {"1011", 16}, {"1010", 32}, {"10011", 12}, {"10010", 48}, {"10001", 20},
    {"10000", 40}, {"01111", 28}, {"01110", 44}, {"01101", 52}, {"01100", 56}, {"01011", 1}, {"01010", 61}, {"01001", 2},
    {"01000", 62}, {"001111", 24}, {"001110", 36}, {"001101", 3}, {"001100", 63}, {"0010111", 5}, {"0010110", 9},
    {"0010101", 17}, {"0010100", 33}, {"0010011", 6}, {"0010010", 10}, {"0010001", 18}, {"0010000", 34}, {"00011111", 7},
    {"00011110", 11}, {"00011101", 19}, {"00011100", 35}, {"00011011", 13}, {"00011010", 49}, {"00011001", 21},
    {"00011000", 41}, {"00010111", 14}, {"00010110", 50}, {"00010101", 22}, {"00010100", 42}, {"00010011", 15},
    {"00010010", 51}, {"00010001", 23}, {"00010000", 43}, {"00001111", 25}, {"00001110", 37}, {"00001101", 26},
    {"00001100", 38}, {"00001011", 29}, {"00001010", 45}, {"00001001", 53}, {"00001000", 57}, {"00000111", 30},
    {"00000110", 46}, {"00000101", 54}, {"00000100", 58}, {"000000111", 31}, {"000000110", 47}, {"000000101", 55},
    {"000000100", 59}, {"000000011", 27}, {"000000010", 39}, {0, 0}};

static const struct code motions[] = {                  /* B.4: without the last bit, which is the sign */
    {"1", 0}, {"01", 1}, {"001", 2}, {"0001", 3}, {"000011", 4}, {"0000101", 5}, {"0000100", 6}, {"0000011", 7},
    {"000001011", 8}, {"000001010", 9}, {"000001001", 10}, {"0000010001", 11}, {"0000010000", 12}, {"0000001111", 13},
    {"0000001110", 14}, {"0000001101", 15}, {"0000001100", 16}, {0, 0}};

static const struct code luma_sizes[] = {               /* B.5a and B.5b: how many bits the difference of a DC has */
    {"100", 0}, {"00", 1}, {"01", 2}, {"101", 3}, {"110", 4}, {"1110", 5}, {"11110", 6}, {"111110", 7}, {"1111110", 8}, {0, 0}};
static const struct code chroma_sizes[] = {
    {"00", 0}, {"01", 1}, {"10", 2}, {"110", 3}, {"1110", 4}, {"11110", 5}, {"111110", 6}, {"1111110", 7}, {"11111110", 8}, {0, 0}};

/* B.5c to B.5g: so many zeros, and what comes after them; the sign follows. The very first of a block has a shorter code
 * for {0, 1}, since a block does not end there. */
#define RUN(zeros, level) ((zeros) << 8 | (level))
static const struct code coefficients[] = {
    {"10", END_OF_BLOCK}, {"000001", ESCAPE},
    {"11", RUN(0, 1)}, {"011", RUN(1, 1)}, {"0100", RUN(0, 2)}, {"0101", RUN(2, 1)}, {"00101", RUN(0, 3)}, {"00111", RUN(3, 1)},
    {"00110", RUN(4, 1)}, {"000110", RUN(1, 2)}, {"000111", RUN(5, 1)}, {"000101", RUN(6, 1)}, {"000100", RUN(7, 1)},
    {"0000110", RUN(0, 4)}, {"0000100", RUN(2, 2)}, {"0000111", RUN(8, 1)}, {"0000101", RUN(9, 1)},
    {"00100110", RUN(0, 5)}, {"00100001", RUN(0, 6)}, {"00100101", RUN(1, 3)}, {"00100100", RUN(3, 2)}, {"00100111", RUN(10, 1)},
    {"00100011", RUN(11, 1)}, {"00100010", RUN(12, 1)}, {"00100000", RUN(13, 1)},
    {"0000001010", RUN(0, 7)}, {"0000001100", RUN(1, 4)}, {"0000001011", RUN(2, 3)}, {"0000001111", RUN(4, 2)},
    {"0000001001", RUN(5, 2)}, {"0000001110", RUN(14, 1)}, {"0000001101", RUN(15, 1)}, {"0000001000", RUN(16, 1)},
    {"000000011101", RUN(0, 8)}, {"000000011000", RUN(0, 9)}, {"000000010011", RUN(0, 10)}, {"000000010000", RUN(0, 11)},
    {"000000011011", RUN(1, 5)}, {"000000010100", RUN(2, 4)}, {"000000011100", RUN(3, 3)}, {"000000010010", RUN(4, 3)},
    {"000000011110", RUN(6, 2)}, {"000000010101", RUN(7, 2)}, {"000000010001", RUN(8, 2)}, {"000000011111", RUN(17, 1)},
    {"000000011010", RUN(18, 1)}, {"000000011001", RUN(19, 1)}, {"000000010111", RUN(20, 1)}, {"000000010110", RUN(21, 1)},
    {"0000000011010", RUN(0, 12)}, {"0000000011001", RUN(0, 13)}, {"0000000011000", RUN(0, 14)}, {"0000000010111", RUN(0, 15)},
    {"0000000010110", RUN(1, 6)}, {"0000000010101", RUN(1, 7)}, {"0000000010100", RUN(2, 5)}, {"0000000010011", RUN(3, 4)},
    {"0000000010010", RUN(5, 3)}, {"0000000010001", RUN(9, 2)}, {"0000000010000", RUN(10, 2)}, {"0000000011111", RUN(22, 1)},
    {"0000000011110", RUN(23, 1)}, {"0000000011101", RUN(24, 1)}, {"0000000011100", RUN(25, 1)}, {"0000000011011", RUN(26, 1)},
    {"00000000011111", RUN(0, 16)}, {"00000000011110", RUN(0, 17)}, {"00000000011101", RUN(0, 18)}, {"00000000011100", RUN(0, 19)},
    {"00000000011011", RUN(0, 20)}, {"00000000011010", RUN(0, 21)}, {"00000000011001", RUN(0, 22)}, {"00000000011000", RUN(0, 23)},
    {"00000000010111", RUN(0, 24)}, {"00000000010110", RUN(0, 25)}, {"00000000010101", RUN(0, 26)}, {"00000000010100", RUN(0, 27)},
    {"00000000010011", RUN(0, 28)}, {"00000000010010", RUN(0, 29)}, {"00000000010001", RUN(0, 30)}, {"00000000010000", RUN(0, 31)},
    {"000000000011000", RUN(0, 32)}, {"000000000010111", RUN(0, 33)}, {"000000000010110", RUN(0, 34)},
    {"000000000010101", RUN(0, 35)}, {"000000000010100", RUN(0, 36)}, {"000000000010011", RUN(0, 37)},
    {"000000000010010", RUN(0, 38)}, {"000000000010001", RUN(0, 39)}, {"000000000010000", RUN(0, 40)},
    {"000000000011111", RUN(1, 8)}, {"000000000011110", RUN(1, 9)}, {"000000000011101", RUN(1, 10)},
    {"000000000011100", RUN(1, 11)}, {"000000000011011", RUN(1, 12)}, {"000000000011010", RUN(1, 13)},
    {"000000000011001", RUN(1, 14)}, {"0000000000010011", RUN(1, 15)}, {"0000000000010010", RUN(1, 16)},
    {"0000000000010001", RUN(1, 17)}, {"0000000000010000", RUN(1, 18)}, {"0000000000010100", RUN(6, 3)},
    {"0000000000011010", RUN(11, 2)}, {"0000000000011001", RUN(12, 2)}, {"0000000000011000", RUN(13, 2)},
    {"0000000000010111", RUN(14, 2)}, {"0000000000010110", RUN(15, 2)}, {"0000000000010101", RUN(16, 2)},
    {"0000000000011111", RUN(27, 1)}, {"0000000000011110", RUN(28, 1)}, {"0000000000011101", RUN(29, 1)},
    {"0000000000011100", RUN(30, 1)}, {"0000000000011011", RUN(31, 1)}, {0, 0}};

/* For looking up by as many bits as the longest has */
enum { ADDRESS_BITS = 11, TYPE_BITS = 6, PATTERN_BITS = 9, MOTION_BITS = 10, SIZE_BITS = 8, COEFFICIENT_BITS = 16 };
static struct entry address_of[1 << ADDRESS_BITS], type_of[4][1 << TYPE_BITS], pattern_of[1 << PATTERN_BITS],
    motion_of[1 << MOTION_BITS], size_of[2][1 << SIZE_BITS], coefficient_of[1 << COEFFICIENT_BITS];

static void fill(struct entry *table, unsigned bits, const struct code *codes) {
    for (; codes->bits; codes++) {
        unsigned length = (unsigned)strlen(codes->bits), first = 0;
        for (unsigned i = 0; i < length; i++) first = first << 1 | (codes->bits[i] == '1');
        first <<= bits - length;
        for (unsigned i = 0; i < 1u << (bits - length); i++) table[first + i] = (struct entry){(int16_t)codes->value, (uint8_t)length};
    }
}
static void make_tables(void) {
    static int made;
    if (made) return;
    fill(address_of, ADDRESS_BITS, addresses);
    fill(type_of[1], TYPE_BITS, types_in_i);
    fill(type_of[2], TYPE_BITS, types_in_p);
    fill(type_of[3], TYPE_BITS, types_in_b);
    fill(pattern_of, PATTERN_BITS, patterns);
    fill(motion_of, MOTION_BITS, motions);
    fill(size_of[0], SIZE_BITS, luma_sizes);
    fill(size_of[1], SIZE_BITS, chroma_sizes);
    fill(coefficient_of, COEFFICIENT_BITS, coefficients);
    made = 1;
}

/* The order in which coefficients come (2.4.4.1) */
static const uint8_t zigzag[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
static const uint8_t usual_intra[64] = {
    8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};

/* ---- the decoder ------------------------------------------------------------------------------------------------------------- */

struct frame { uint8_t *plane[3]; };                    /* luma, and two of half the size */
struct vector { int x, y; };
struct direction {
    const struct frame *from;
    struct vector last;                                 /* what the next one is a difference to */
    int full_pixels;
    unsigned bits;                                      /* f_code - 1 */
};

struct kr_mpeg {
    uint8_t *data;                                      /* what there is of the stream: */
    size_t size, room, at;                              /* all, the room, and how much of it is done */
    const uint8_t *next, *end;                          /* the bits now being read */
    uint64_t bits;
    unsigned ready;

    unsigned width, height, columns, rows, rate;        /* in macroblocks, both; the rate is a code */
    uint8_t scale_intra[64], scale_other[64];           /* in natural order */

    struct frame frames[3], *older, *newer, *third;     /* the two that others are made from, by time, and one for B */
    int pictures;                                       /* how many of those two there have been */
    int waits;                                          /* `newer` has still to be shown */
    struct kr_film_picture shown;

    struct frame *into;
    unsigned kind, scale;                               /* 1 for I, 2 for P, 3 for B */
    int dc[3];
    struct direction forward, backward;
    unsigned used;                                      /* FORWARD and BACKWARD, as the last macroblock had them */
};

static unsigned stride_of(const kr_mpeg *m, int plane) { return (plane ? 8u : 16u) * m->columns; }

/* ---- bits ---------------------------------------------------------------------------------------------------------------------- */

static void begin_bits(kr_mpeg *m, const uint8_t *from, const uint8_t *end) {
    m->next = from;
    m->end = end;
    m->bits = 0;
    m->ready = 0;
}
static uint32_t look(kr_mpeg *m, unsigned count) {      /* up to 25; zeros after the end */
    while (m->ready <= 56) {
        m->bits |= (uint64_t)(m->next < m->end ? *m->next : 0) << (56 - m->ready);
        m->next++;
        m->ready += 8;
    }
    return (uint32_t)(m->bits >> (64 - count));
}
static void skip(kr_mpeg *m, unsigned count) {
    m->bits <<= count;
    m->ready -= count;
}
static uint32_t take(kr_mpeg *m, unsigned count) {
    if (!count) return 0;
    uint32_t value = look(m, count);
    skip(m, count);
    return value;
}
static int code(kr_mpeg *m, const struct entry *table, unsigned bits) {
    struct entry e = table[look(m, bits)];
    if (!e.length) return WRONG;
    skip(m, e.length);
    return e.value;
}

/* ---- blocks ------------------------------------------------------------------------------------------------------------------------ */

/* The inverse cosine transform (annex A), by rows and then by columns: cos(k pi / 16) / 2 with 20 bits after the point. In between
 * there are 8, so that a pixel is wrong by one only if it is within a hundredth of the middle between two. */
enum { C1 = 514214, C2 = 484379, C3 = 435930, C4 = 370728, C5 = 291279, C6 = 200636, C7 = 102284, POINT = 20, KEPT = 8 };
static void one_way(const int32_t *in, unsigned step, int32_t *out, unsigned shift) {
    int64_t round = (int64_t)1 << (shift - 1);
#define IN(i) ((int64_t)in[(i) * step])
    int64_t sum = (IN(0) + IN(4)) * C4, difference = (IN(0) - IN(4)) * C4;
    int64_t outer = IN(2) * C2 + IN(6) * C6, inner = IN(2) * C6 - IN(6) * C2;
    int64_t even[4] = {sum + outer, difference + inner, difference - inner, sum - outer};
    int64_t odd[4] = {IN(1) * C1 + IN(3) * C3 + IN(5) * C5 + IN(7) * C7, IN(1) * C3 - IN(3) * C7 - IN(5) * C1 - IN(7) * C5,
                      IN(1) * C5 - IN(3) * C1 + IN(5) * C7 + IN(7) * C3, IN(1) * C7 - IN(3) * C5 + IN(5) * C3 - IN(7) * C1};
#undef IN
    for (unsigned i = 0; i < 4; i++) {
        out[i * step] = (int32_t)((even[i] + odd[i] + round) >> shift);
        out[(7 - i) * step] = (int32_t)((even[i] - odd[i] + round) >> shift);
    }
}
static void transform(int32_t block[64]) {
    int32_t rows[64];
    for (unsigned i = 0; i < 8; i++) one_way(block + 8 * i, 1, rows + 8 * i, POINT - KEPT);
    for (unsigned i = 0; i < 8; i++) one_way(rows + i, 8, block + i, POINT + KEPT);
}

static uint8_t in_range(int32_t v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* 2.4.3.7 and 2.4.4: reads one, and puts it where it belongs: on top of what is there, or instead of it. Returns 0 if it is
 * no block. */
static int block(kr_mpeg *m, uint8_t *at, unsigned stride, int plane, int intra) {
    int32_t values[64] = {0};
    const uint8_t *scales = intra ? m->scale_intra : m->scale_other;
    int place = -1, others = 0;
    if (intra) {
        int size = code(m, size_of[plane != 0], SIZE_BITS);
        if (size < 0) return 0;
        int difference = (int)take(m, (unsigned)size);
        if (size && !(difference >> (size - 1))) difference -= (1 << size) - 1;
        values[0] = m->dc[plane] += 8 * difference;
        place = 0;
    } else if (look(m, 1)) {                            /* the short code for {0, 1} */
        skip(m, 1);
        int32_t v = (3 * (int32_t)m->scale * scales[0] / 16 - 1) | 1;
        values[0] = take(m, 1) ? -v : v;
        place = 0;
    }
    for (;;) {
        int found = code(m, coefficient_of, COEFFICIENT_BITS), run, level, negative;
        if (found == END_OF_BLOCK) break;
        if (found == WRONG) return 0;
        if (found == ESCAPE) {
            run = (int)take(m, 6);
            level = (int)take(m, 8);
            negative = level >= 128;
            if (level == 0) level = (int)take(m, 8);
            else if (level == 128) level = 256 - (int)take(m, 8);
            else if (negative) level = 256 - level;
            if (!level) return 0;
        } else {
            run = found >> 8;
            level = found & 255;
            negative = (int)take(m, 1);
        }
        place += run + 1;
        if (place > 63) return 0;
        unsigned natural = zigzag[place];
        int32_t v = (2 * level + !intra) * (int32_t)m->scale * scales[natural] / 16;
        if (v) v = (v - 1) | 1;                         /* 2.4.4.2: never even */
        if (v > 2047) v = 2047 + negative;
        values[natural] = negative ? -v : v;
        others |= natural != 0;
    }
    if (others) {
        transform(values);
    } else {
        int32_t same = (values[0] + 4) >> 3;
        for (unsigned i = 0; i < 64; i++) values[i] = same;
    }
    const int32_t *v = values;
    for (unsigned y = 0; y < 8; y++, at += stride)
        for (unsigned x = 0; x < 8; x++) at[x] = in_range(*v++ + (intra ? 0 : at[x]));
    return 1;
}

/* ---- motion ------------------------------------------------------------------------------------------------------------------------- */

/* A square of a plane that lies somewhere else in another picture, in half pixels (2.4.4.2). `mix`: half of it and half of what
 * is there already */
static void copy(const kr_mpeg *m, const struct frame *from, int plane, int column, int row, int x, int y, int mix) {
    int size = plane ? 8 : 16, stride = (int)stride_of(m, plane), width = stride, height = (plane ? 8 : 16) * (int)m->rows;
    uint8_t *to = m->into->plane[plane] + (row * stride + column) * size;
    int left = column * size + (x >> 1), top = row * size + (y >> 1), half_x = x & 1, half_y = y & 1;
    uint8_t edge[17 * 17];
    const uint8_t *at;
    int step = stride;
    if (left >= 0 && top >= 0 && left + size + half_x <= width && top + size + half_y <= height) {
        at = from->plane[plane] + top * stride + left;
    } else {
        for (int j = 0; j <= size; j++) {
            int line = top + j < 0 ? 0 : top + j >= height ? height - 1 : top + j;
            for (int i = 0; i <= size; i++) {
                int dot = left + i < 0 ? 0 : left + i >= width ? width - 1 : left + i;
                edge[j * 17 + i] = from->plane[plane][line * stride + dot];
            }
        }
        at = edge;
        step = 17;
    }
    for (int j = 0; j < size; j++, at += step, to += stride) {
        for (int i = 0; i < size; i++) {
            int v = half_x && half_y ? (at[i] + at[i + 1] + at[i + step] + at[i + step + 1] + 2) >> 2
                    : half_x         ? (at[i] + at[i + 1] + 1) >> 1
                    : half_y         ? (at[i] + at[i + step] + 1) >> 1
                                     : at[i];
            to[i] = (uint8_t)(mix ? (to[i] + v + 1) >> 1 : v);
        }
    }
}
static void predict(const kr_mpeg *m, const struct direction *d, int column, int row, int mix) {
    int x = d->last.x, y = d->last.y;
    if (d->full_pixels) x *= 2, y *= 2;
    copy(m, d->from, 0, column, row, x, y, mix);
    for (int plane = 1; plane < 3; plane++) copy(m, d->from, plane, column, row, x / 2, y / 2, mix);
}

/* One coordinate, as a difference to the last one, which goes round at the ends of its range */
static int further(kr_mpeg *m, unsigned bits, int *last) {
    int steps = code(m, motion_of, MOTION_BITS), range = 16 << bits;
    if (steps < 0) return 0;
    if (steps) {
        int negative = (int)take(m, 1), size = ((steps - 1) << bits) + (int)take(m, bits) + 1;
        *last += negative ? -size : size;
        if (*last < -range) *last += 2 * range;
        if (*last >= range) *last -= 2 * range;
    }
    return 1;
}

/* ---- macroblocks and slices ----------------------------------------------------------------------------------------------------------- */

static void forget_dc(kr_mpeg *m) { m->dc[0] = m->dc[1] = m->dc[2] = 1024; }
static void forget_vectors(kr_mpeg *m) { m->forward.last = m->backward.last = (struct vector){0, 0}; }

static void fetch(const kr_mpeg *m, int column, int row) {
    if (m->used & FORWARD) predict(m, &m->forward, column, row, 0);
    if (m->used & BACKWARD) predict(m, &m->backward, column, row, (m->used & FORWARD) != 0);
}

/* 2.4.4.4: one that is left out. In a P picture nothing moves there, in a B picture it is made as the one before was. */
static void leave_out(kr_mpeg *m, int column, int row) {
    forget_dc(m);
    if (m->kind == 2) {
        m->forward.last = (struct vector){0, 0};
        m->used = FORWARD;
    }
    fetch(m, column, row);
}

static int macroblock(kr_mpeg *m, int column, int row) {
    int type = code(m, type_of[m->kind], TYPE_BITS);
    if (type < 0) return 0;
    if (type & NEW_SCALE) m->scale = take(m, 5);
    if (type & FORWARD && (!further(m, m->forward.bits, &m->forward.last.x) || !further(m, m->forward.bits, &m->forward.last.y))) return 0;
    if (type & BACKWARD && (!further(m, m->backward.bits, &m->backward.last.x) || !further(m, m->backward.bits, &m->backward.last.y))) return 0;
    int pattern = type & INTRA ? 63 : 0;
    if (type & PATTERN) pattern = code(m, pattern_of, PATTERN_BITS);
    if (pattern < 0) return 0;
    if (type & INTRA) {
        forget_vectors(m);
    } else {
        forget_dc(m);
        if (m->kind == 2 && !(type & FORWARD)) m->forward.last = (struct vector){0, 0};
        m->used = m->kind == 2 ? FORWARD : (unsigned)type & (FORWARD | BACKWARD);
        fetch(m, column, row);
    }
    for (int i = 0; i < 6; i++) {
        if (!(pattern & 32 >> i)) continue;
        int plane = i < 4 ? 0 : i - 3;
        unsigned stride = stride_of(m, plane);
        uint8_t *at = m->into->plane[plane] + (unsigned)row * (plane ? 8u : 16u) * stride + (unsigned)column * (plane ? 8u : 16u);
        if (!plane) at += (unsigned)(i >> 1) * 8u * stride + (unsigned)(i & 1) * 8u;
        if (!block(m, at, stride, plane, type & INTRA)) return 0;
    }
    return 1;
}

static void slice(kr_mpeg *m, unsigned row, const uint8_t *from, const uint8_t *end) {
    begin_bits(m, from, end);
    m->scale = take(m, 5);
    while (take(m, 1)) skip(m, (look(m, 8), 8));
    forget_dc(m);
    forget_vectors(m);
    m->used = FORWARD;
    int all = (int)(m->columns * m->rows), columns = (int)m->columns, address = (int)row * columns - 1;
    for (int first = 1; ; first = 0) {
        int further_on = 0;
        for (;;) {
            int found = code(m, address_of, ADDRESS_BITS);
            if (found == WRONG) return;
            if (found == ESCAPE) further_on += 33;
            if (found < 0) continue;
            further_on += found;
            break;
        }
        for (; further_on > 1; further_on--) {
            if (++address >= all) return;
            if (!first) leave_out(m, address % columns, address / columns);
        }
        if (++address >= all || !macroblock(m, address % columns, address / columns)) return;
        if (!look(m, 23)) return;                       /* The next start code begins so. */
    }
}

/* ---- pictures and the sequence ------------------------------------------------------------------------------------------------------------ */

static int make_frames(kr_mpeg *m) {
    size_t luma = (size_t)256 * m->columns * m->rows;
    for (unsigned i = 0; i < 3; i++) {
        free(m->frames[i].plane[0]);
        uint8_t *all = calloc(1, luma + luma / 2);
        m->frames[i] = (struct frame){{all, all ? all + luma : NULL, all ? all + luma + luma / 4 : NULL}};
        if (all) memset(all + luma, 128, luma / 2);
    }
    m->older = &m->frames[0];
    m->newer = &m->frames[1];
    m->third = &m->frames[2];
    m->pictures = m->waits = 0;
    return m->frames[0].plane[0] && m->frames[1].plane[0] && m->frames[2].plane[0];
}

static int sequence(kr_mpeg *m, const uint8_t *from, const uint8_t *end) {
    begin_bits(m, from, end);
    unsigned width = take(m, 12), height = take(m, 12);
    skip(m, (look(m, 4), 4));                           /* the shape of a pixel */
    m->rate = take(m, 4);
    take(m, 18);                                        /* bits a second, */
    take(m, 12);                                        /* a marker, the size of a buffer and a flag */
    int own = (int)take(m, 1);
    for (unsigned i = 0; i < 64; i++) m->scale_intra[own ? zigzag[i] : i] = own ? (uint8_t)take(m, 8) : usual_intra[i];
    own = (int)take(m, 1);
    for (unsigned i = 0; i < 64; i++) m->scale_other[own ? zigzag[i] : i] = own ? (uint8_t)take(m, 8) : 16;
    if (!width || !height) return 0;
    if (width == m->width && height == m->height) return 1;
    m->width = width;
    m->height = height;
    m->columns = (width + 15) / 16;
    m->rows = (height + 15) / 16;
    return make_frames(m);
}

static void show(kr_mpeg *m, const struct frame *f) {
    m->shown = (struct kr_film_picture){m->width, m->height, stride_of(m, 0), stride_of(m, 1), f->plane[0], f->plane[1], f->plane[2]};
}

/* From behind its start code to its end. Returns whether there is one to show now. */
static int picture(kr_mpeg *m, const uint8_t *from, const uint8_t *end) {
    begin_bits(m, from, end);
    take(m, 10);                                        /* its number in the group */
    m->kind = take(m, 3);
    take(m, 16);
    if (m->kind < 1 || m->kind > 3 || !m->columns) return 0;
    if (m->kind > 1) {
        m->forward.full_pixels = (int)take(m, 1);
        m->forward.bits = (take(m, 3) + 7u) & 7u;
    }
    if (m->kind > 2) {
        m->backward.full_pixels = (int)take(m, 1);
        m->backward.bits = (take(m, 3) + 7u) & 7u;
    }
    if (m->pictures < (int)m->kind - 1) return 0;       /* What it is made from has not come. */
    int show_now = 0;
    if (m->kind == 3) {
        m->into = m->third;
        m->forward.from = m->older;
        m->backward.from = m->newer;
    } else {
        struct frame *into = m->older;                  /* Nobody needs that any more, */
        m->older = m->newer;
        m->newer = m->into = into;
        m->forward.from = m->older;
        if (m->waits) show(m, m->older);                /* and this one comes before all that follow. */
        show_now = m->waits;
        m->waits = 1;
        if (m->pictures < 2) m->pictures++;
    }
    for (const uint8_t *at = from; at + 4 <= end; at++) {
        if (at[0] || at[1] || at[2] != 1) continue;
        if (at[3] >= 0x01 && at[3] <= 0xAF && at[3] <= m->rows) slice(m, at[3] - 1u, at + 4, end);
        at += 3;
    }
    if (m->kind == 3) {
        show(m, m->third);
        show_now = 1;
    }
    return show_now;
}

/* ---- the stream ------------------------------------------------------------------------------------------------------------------------------ */

int kr_mpeg_feed(kr_mpeg *m, const uint8_t *data, size_t bytes) {
    if (m->at && m->at >= m->size / 2) {
        memmove(m->data, m->data + m->at, m->size - m->at);
        m->size -= m->at;
        m->at = 0;
    }
    if (m->size + bytes > m->room) {
        size_t room = 2 * (m->size + bytes) + 65536;
        uint8_t *more = realloc(m->data, room);
        if (!more) return 0;
        m->data = more;
        m->room = room;
    }
    memcpy(m->data + m->size, data, bytes);
    m->size += bytes;
    return 1;
}

static const uint8_t *start_code(const uint8_t *at, const uint8_t *end) {
    for (; at + 4 <= end; at++)
        if (at[2] == 1 && !at[1] && !at[0]) return at;
    return NULL;
}

/* The next thing with a start code of its own: a picture with all its slices, or anything else. With `at_end` the last one ends
 * where the stream does. Returns its code, or -1. */
static int next_part(kr_mpeg *m, int at_end, const uint8_t **from, const uint8_t **to) {
    const uint8_t *end = m->data + m->size, *begin = start_code(m->data + m->at, end);
    if (!begin) return -1;
    const uint8_t *next = start_code(begin + 4, end);
    if (!begin[3]) while (next && next[3] && (next[3] <= 0xAF || next[3] == 0xB2 || next[3] == 0xB5)) next = start_code(next + 4, end);
    if (!next && !at_end) return -1;
    *from = begin + 4;
    *to = next ? next : end;
    m->at = (size_t)(*to - m->data);
    return begin[3];
}

const struct kr_film_picture *kr_mpeg_next(kr_mpeg *m, int at_end) {
    const uint8_t *from, *end;
    for (int part; (part = next_part(m, at_end, &from, &end)) >= 0;) {
        if (part == 0xB3 && !sequence(m, from, end)) return NULL;
        if (part == 0x00 && picture(m, from, end)) return &m->shown;
    }
    if (!at_end || !m->waits) return NULL;
    m->waits = 0;
    show(m, m->newer);
    return &m->shown;
}

int kr_mpeg_about(kr_mpeg *m, unsigned *width, unsigned *height, unsigned *pictures, unsigned *seconds) {
    static const struct { unsigned pictures, seconds; } rates[16] = {
        {0, 0}, {24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {50, 1}, {60000, 1001}, {60, 1}};
    if (!m->width) {                                    /* It may not have got to that. */
        const uint8_t *end = m->data + m->size, *at = start_code(m->data + m->at, end);
        while (at && at[3] != 0xB3) at = start_code(at + 4, end);
        const uint8_t *next = at ? start_code(at + 4, end) : NULL;
        if (!next || !sequence(m, at + 4, next)) return 0;
    }
    *width = m->width;
    *height = m->height;
    *pictures = rates[m->rate].pictures;
    *seconds = rates[m->rate].seconds;
    return 1;
}

kr_mpeg *kr_mpeg_create(void) {
    make_tables();
    return calloc(1, sizeof(kr_mpeg));
}
void kr_mpeg_free(kr_mpeg *m) {
    if (!m) return;
    for (unsigned i = 0; i < 3; i++) free(m->frames[i].plane[0]);
    free(m->data);
    free(m);
}
