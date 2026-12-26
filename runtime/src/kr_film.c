/* Films: the stream they are packed in, and ADX sound. lib/kr_mpeg.c has the pictures.
 *
 * The stream is that of ISO/IEC 11172-1: packets, each with a piece of the video (stream 0xE0) or of the sound (0xC0), in the
 * order in which they are needed. Others only fill up or are CRI's own notes. Whoever asks for a picture makes this read on
 * until there is one, and the sound that comes by is kept, and the other way round.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_film.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../lib/kr_mpeg.h"

/* ---- ADX ---------------------------------------------------------------------------------------------------------------------- */

/* The beginning says what it is. Then come blocks, one for each channel in turn: two bytes with a scale, and samples of four bits.
 * Each is a difference to what the two before it lead one to expect, in steps of the scale. As CRI's decoder does it, a step is one
 * more than the scale says, and those two are remembered finer than they are played. */
enum { SCALE = 2, POINT = 12, FINER = 16 };             /* bytes, bits after the point of the coefficients, and of what is remembered */
#define FARTHEST ((int64_t)1 << 47)
struct sound {
    uint8_t *data;                                      /* what there is of it and has not been used */
    size_t size, room, at;
    unsigned channels, rate, block;                     /* bytes of a block, 0 as long as nothing is known */
    uint32_t samples, left;                             /* in each channel: all, and still to come */
    int32_t first, second;                              /* the coefficients */
    int64_t before[2][2];
    int16_t ready[2][2 * 256];
    unsigned count, next;
};

static uint32_t big(const uint8_t *at, unsigned bytes) {
    uint32_t value = 0;
    while (bytes--) value = value << 8 | *at++;
    return value;
}

static int keep(struct sound *s, const uint8_t *data, size_t bytes) {
    if (s->at && s->at >= s->size / 2) {
        memmove(s->data, s->data + s->at, s->size - s->at);
        s->size -= s->at;
        s->at = 0;
    }
    if (s->size + bytes > s->room) {
        size_t room = 2 * (s->size + bytes);
        uint8_t *more = realloc(s->data, room);
        if (!more) return 0;
        s->data = more;
        s->room = room;
    }
    memcpy(s->data + s->size, data, bytes);
    s->size += bytes;
    return 1;
}

/* Whether the beginning has come. What makes no sense has no sound. */
static int know_sound(struct sound *s) {
    if (s->block) return 1;
    if (s->size < 20) return 0;
    const uint8_t *h = s->data;
    size_t begins = big(h + 2, 2) + 4u;
    if (big(h, 2) != 0x8000u || h[4] != 3 || h[5] <= SCALE || h[6] != 4 || h[7] < 1 || h[7] > 2 || !big(h + 8, 4)) return 0;
    if (s->size < begins) return 0;
    s->channels = h[7];
    s->rate = big(h + 8, 4);
    s->samples = s->left = big(h + 12, 4);
    s->block = h[5];
    s->at = begins;
    double a = sqrt(2.0) - cos(2.0 * acos(-1.0) * big(h + 16, 2) / s->rate), b = sqrt(2.0) - 1.0;      /* a high-pass filter */
    double k = (a - sqrt((a + b) * (a - b))) / b;
    s->first = (int32_t)(k * 2.0 * (1 << POINT));
    s->second = (int32_t)(-(k * k) * (1 << POINT));
    return 1;
}

static int16_t in_range(int64_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

/* The next block of every channel. Returns 0 if it is not there. */
static int decode(struct sound *s) {
    if (s->size - s->at < (size_t)s->block * s->channels || !s->left) return 0;
    unsigned count = 2 * (s->block - SCALE);
    for (unsigned channel = 0; channel < s->channels; channel++) {
        const uint8_t *at = s->data + s->at;
        int64_t step = (int64_t)((big(at, SCALE) & 0x1FFFu) + 1u) << FINER, one = s->before[channel][0], two = s->before[channel][1];
        for (unsigned i = 0; i < count; i++) {
            int steps = at[SCALE + i / 2] >> (i & 1 ? 0 : 4) & 15;
            int64_t v = (steps > 7 ? steps - 16 : steps) * step + ((s->first * one + s->second * two) >> POINT);
            if (v > FARTHEST || v < -FARTHEST) v = 0;   /* no sound that anybody made */
            two = one;
            one = v;
            s->ready[channel][i] = in_range(v >> FINER);
        }
        s->before[channel][0] = one;
        s->before[channel][1] = two;
        s->at += s->block;
    }
    s->next = 0;
    s->count = count < s->left ? count : s->left;
    s->left -= s->count;
    return 1;
}

/* ---- the stream ------------------------------------------------------------------------------------------------------------------ */

/* A short rollback usually asks for pictures and samples we have just given out. Keep those
 * results once, independent of the number of checkpoints. A longer seek can read the file again. */
enum { PICTURES = 8, SAMPLES = 16384 };
struct remembered {
    struct kr_film_picture picture;
    uint8_t *pixels;
    size_t room;
    uint32_t number;
};
struct history {
    struct remembered recent[PICTURES];
    int16_t left[SAMPLES], right[SAMPLES];
    uint32_t pictures, samples, oldest;                 /* decoder positions, and first sample still in the ring */
};

enum { PIECE = 16384, LARGEST_PACKET = 6 + 65535 };
struct kr_film {
    kr_film_read read;
    void *user;
    uint64_t offset;                                    /* of the file: how far it is read */
    int ended, failed;                                  /* there is no more; there was no memory */
    uint8_t in[LARGEST_PACKET + PIECE];
    size_t have;
    kr_mpeg *video;
    struct sound sound;
    struct kr_film_about about;
    uint32_t pictures, samples;                         /* caller positions */
    struct history *history;
};

static void packet(kr_film *f, unsigned stream, const uint8_t *at, size_t bytes) {
    const uint8_t *end = at + bytes;
    if (stream != 0xE0 && stream != 0xC0) return;
    while (at < end && *at == 0xFF) at++;
    if (at < end && (*at & 0xC0) == 0x40) at += 2;      /* how large a buffer it wants */
    if (at >= end) return;
    at += (*at & 0xF0) == 0x20 ? 5 : (*at & 0xF0) == 0x30 ? 10 : 1;             /* when it is to be shown, and decoded */
    if (at >= end) return;
    if (!(stream == 0xE0 ? kr_mpeg_feed(f->video, at, (size_t)(end - at)) : keep(&f->sound, at, (size_t)(end - at)))) f->failed = 1;
}

/* Returns 0 at the end. */
static int read_on(kr_film *f) {
    if (f->ended || f->failed) return 0;
    size_t got = f->read(f->user, f->offset, f->in + f->have, PIECE), at = 0;
    if (!got) return f->ended = 1, 0;
    f->offset += got;
    f->have += got;
    while (f->have - at >= 12) {                        /* as much as the smallest there is: what begins a pack */
        const uint8_t *here = f->in + at;
        if (here[0] || here[1] || here[2] != 1 || here[3] < 0xB9) {
            at++;
        } else if (here[3] == 0xB9) {                   /* the end of it all */
            f->ended = 1;
            break;
        } else if (here[3] == 0xBA) {
            at += 12;
        } else {
            size_t bytes = big(here + 4, 2);
            if (f->have - at < 6 + bytes) break;
            packet(f, here[3], here + 6, bytes);
            at += 6 + bytes;
        }
    }
    f->have -= at;
    memmove(f->in, f->in + at, f->have);
    return 1;
}

/* ---- films --------------------------------------------------------------------------------------------------------------------------- */

enum { LOOKED_THROUGH = 1 << 20 };                      /* bytes, for the beginnings of both */

kr_film *kr_film_open(kr_film_read read, void *user) {
    kr_film *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->read = read;
    f->user = user;
    f->video = kr_mpeg_create();
    if (!f->video) return free(f), NULL;
    struct kr_film_about *a = &f->about;
    int pictures = 0, sound = 0;
    do {
        pictures = pictures || kr_mpeg_about(f->video, &a->width, &a->height, &a->pictures, &a->seconds);
        sound = sound || know_sound(&f->sound);
    } while (!(pictures && sound) && f->offset < LOOKED_THROUGH && read_on(f));
    a->channels = f->sound.channels;
    a->rate = f->sound.rate;
    a->samples = f->sound.samples;
    if (pictures && a->pictures) return f;
    kr_film_close(f);
    return NULL;
}
static void clear(kr_film *f) {
    kr_mpeg_free(f->video);
    free(f->sound.data);
    if (f->history) {
        for (unsigned i = 0; i < PICTURES; i++) free(f->history->recent[i].pixels);
        free(f->history);
    }
}
void kr_film_close(kr_film *f) {
    if (!f) return;
    clear(f);
    free(f);
}
const struct kr_film_about *kr_film_about(const kr_film *f) { return &f->about; }

static const struct kr_film_picture *next_picture(kr_film *f) {
    for (;;) {
        const struct kr_film_picture *p = kr_mpeg_next(f->video, f->ended || f->failed);
        if (p || !read_on(f)) return p ? p : kr_mpeg_next(f->video, 1);
    }
}

static unsigned take_sound(kr_film *f, int16_t *left, int16_t *right, unsigned count) {
    struct sound *s = &f->sound;
    unsigned done = 0;
    while (done < count && s->block) {
        if (s->next == s->count && !decode(s)) {
            if (!s->left || !read_on(f)) break;
            continue;
        }
        unsigned some = s->count - s->next;
        if (some > count - done) some = count - done;
        memcpy(left + done, s->ready[0] + s->next, some * sizeof *left);
        memcpy(right + done, s->ready[s->channels - 1u] + s->next, some * sizeof *right);
        s->next += some;
        done += some;
    }
    return done;
}

/* Ordinary sequential decoding needs no history. */
const struct kr_film_picture *kr_film_next(kr_film *f) {
    if (f->history) return kr_film_picture_at(f, f->pictures);
    const struct kr_film_picture *p = next_picture(f);
    if (p) f->pictures++;
    return p;
}

unsigned kr_film_sound(kr_film *f, int16_t *left, int16_t *right, unsigned count) {
    if (f->history) return kr_film_sound_at(f, f->samples, left, right, count);
    unsigned got = take_sound(f, left, right, count);
    f->samples += got;
    return got;
}

static struct history *remember(kr_film *f) {
    if (!f->history) {
        f->history = calloc(1, sizeof *f->history);
        if (!f->history) return NULL;
        f->history->pictures = f->pictures;
        f->history->oldest = f->history->samples = f->samples;
    }
    return f->history;
}

static struct history *restart(kr_film *f) {
    kr_film *newer = kr_film_open(f->read, f->user);
    if (!newer) return NULL;
    if (!remember(newer)) return kr_film_close(newer), NULL;
    newer->pictures = f->pictures;
    newer->samples = f->samples;
    clear(f);
    *f = *newer;
    free(newer);
    return f->history;
}

static void remember_picture(struct remembered *r, uint32_t number, const struct kr_film_picture *p) {
    size_t rows = (p->height + 15u) & ~15u;
    size_t y = rows * p->stride, colour = rows / 2 * p->chroma_stride, bytes = y + 2 * colour;
    if (bytes > 1024 * 1024) return;                    /* a large picture can be read again */
    if (r->room < bytes) {
        uint8_t *more = realloc(r->pixels, bytes);
        if (!more) return;
        r->pixels = more;
        r->room = bytes;
    }
    memcpy(r->pixels, p->y, y);
    memcpy(r->pixels + y, p->cb, colour);
    memcpy(r->pixels + y + colour, p->cr, colour);
    r->picture = (struct kr_film_picture){p->width, p->height, p->stride, p->chroma_stride,
                                          r->pixels, r->pixels + y, r->pixels + y + colour};
    r->number = number;
}

const struct kr_film_picture *kr_film_picture_at(kr_film *f, uint32_t number) {
    struct history *h = remember(f);
    if (!h) return NULL;
    if (number < h->pictures) {
        struct remembered *r = &h->recent[number % PICTURES];
        if (r->pixels && r->number == number) {
            f->pictures = number + 1;
            return &r->picture;
        }
        h = restart(f);
        if (!h) return NULL;
    }
    const struct kr_film_picture *p;
    do {
        p = next_picture(f);
        if (!p) return NULL;
    } while (++h->pictures <= number);
    f->pictures = h->pictures;
    remember_picture(&h->recent[number % PICTURES], number, p);
    return p;
}

unsigned kr_film_sound_at(kr_film *f, uint32_t sample, int16_t *left, int16_t *right, unsigned count) {
    if (!count || sample >= f->about.samples) return 0;
    struct history *h = remember(f);
    if (!h) return 0;
    if (sample < h->oldest) {
        h = restart(f);
        if (!h) return 0;
    }
    if (count > f->about.samples - sample) count = f->about.samples - sample;
    unsigned done = 0;
    while (done < count) {
        uint32_t want = sample + done;
        if (want >= h->samples) {
            unsigned at = h->samples % SAMPLES, n = sample + count - h->samples;
            if (n > SAMPLES - at) n = SAMPLES - at;
            unsigned got = take_sound(f, h->left + at, h->right + at, n);
            if (!got) break;
            h->samples += got;
            if (h->samples - h->oldest > SAMPLES) h->oldest = h->samples - SAMPLES;
        } else {
            unsigned at = want % SAMPLES, n = h->samples - want;
            if (n > count - done) n = count - done;
            if (n > SAMPLES - at) n = SAMPLES - at;
            memcpy(left + done, h->left + at, n * sizeof *left);
            memcpy(right + done, h->right + at, n * sizeof *right);
            done += n;
        }
    }
    f->samples = sample + done;
    return done;
}
