/* Films for native code: a CRI Sofdec file (.SFD), read, taken apart and decoded.
 *
 * Such a file is an MPEG-1 program stream with MPEG-1 video and CRI's ADX sound in it. What is here gives the pictures one after
 * the other and the sound as samples. When to show which and how to make it heard is the caller's business.
 *
 * The video decoder is written from ISO/IEC 11172-2, and ADX from public descriptions of the format.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_FILM_H
#define KR_FILM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kr_film kr_film;

/* Reads up to `bytes` bytes of the file from `offset` on and returns how many there were. */
typedef size_t (*kr_film_read)(void *user, uint64_t offset, void *to, size_t bytes);

/* Reads as far as is needed to know what is in it. NULL if that is no film. */
kr_film *kr_film_open(kr_film_read read, void *user);
void kr_film_close(kr_film *film);

struct kr_film_about {
    unsigned width, height;                     /* of a picture, 0 if there are none */
    unsigned pictures, seconds;                 /* 30 and 1, or 30000 and 1001: so many pictures in so many seconds */
    unsigned channels, rate;                    /* of the sound, 0 if there is none */
    uint32_t samples;                           /* and how many it has in each channel */
};
const struct kr_film_about *kr_film_about(const kr_film *film);

/* The next picture, good until the next call; NULL after the last one. Chroma has half the size both ways. */
struct kr_film_picture {
    unsigned width, height, stride, chroma_stride;
    const uint8_t *y, *cb, *cr;
};
const struct kr_film_picture *kr_film_next(kr_film *film);

/* The next samples, `count` for each channel; returns how many there were. A film with one channel gives the same twice. */
unsigned kr_film_sound(kr_film *film, int16_t *left, int16_t *right, unsigned count);

/* For a caller that can rewind. Keep the two positions in the game's state, starting at zero.
 * A picture stays good until the next film operation. Each stream continues from the last
 * position asked for in that stream. The read callback must be able to read the file again. */
const struct kr_film_picture *kr_film_picture_at(kr_film *film, uint32_t number);
unsigned kr_film_sound_at(kr_film *film, uint32_t sample, int16_t *left, int16_t *right, unsigned count);

#ifdef __cplusplus
}
#endif
#endif /* KR_FILM_H */
