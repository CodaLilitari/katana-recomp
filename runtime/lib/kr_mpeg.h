/* Private: an MPEG-1 video decoder (ISO/IEC 11172-2).
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_MPEG_H
#define KR_MPEG_H

#include "kr/kr_film.h"

typedef struct kr_mpeg kr_mpeg;

kr_mpeg *kr_mpeg_create(void);
void kr_mpeg_free(kr_mpeg *m);

/* More of the stream, in pieces of any size. Returns 0 if there is no memory for it. */
int kr_mpeg_feed(kr_mpeg *m, const uint8_t *data, size_t bytes);

/* The next picture in the order in which they are shown, good until the next call. NULL: it needs more of the stream,
 * or, with `at_end`, there is none. */
const struct kr_film_picture *kr_mpeg_next(kr_mpeg *m, int at_end);

/* Once a sequence header has been seen: size, and pictures in so many seconds. Returns whether it has. */
int kr_mpeg_about(kr_mpeg *m, unsigned *width, unsigned *height, unsigned *pictures, unsigned *seconds);

#endif
