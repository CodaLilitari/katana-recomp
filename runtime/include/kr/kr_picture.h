/* Pictures for native code: what the console's graphics chip draws, without all that a library has to prepare for the chip.
 *
 * A picture is drawn in one pass or in several, one over the other, and each pass has up to five lists of polygons. They are sent
 * in the tile accelerator's own format, in blocks of 32 bytes (System Architecture, section 3.7): a game's code makes those itself,
 * and what draws them here reads them. There are no object lists, no region array and no registers. All that holds for a
 * whole picture is said when it is to be drawn, every time.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_PICTURE_H
#define KR_PICTURE_H

#include "kr/kr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KR_PICTURES 4                           /* So many can wait at a time, by their numbers. */

/* Begins a pass of a picture. The first one forgets what was sent for that number before. The size is in tiles of 32 by 32
 * pixels. in_order: what can be seen through is drawn in the order in which it comes; otherwise from far to near. */
void kr_picture_pass(unsigned picture, int first, unsigned columns, unsigned rows, int in_order);

/* Blocks for the pass that has begun last. A list begins with a header that says which one it is, and ends with a block whose
 * first word is 0. What a game writes to the tile accelerator itself comes to the same. */
void kr_picture_send(kr_ctx *c, const uint32_t *blocks, unsigned count);

/* What holds for all of it. Colours are 0xAARRGGBB, and what is called a format is in the chip's own (the register's name). */
typedef struct {
    uint32_t to, row_bytes;                     /* where in video memory (32-bit path), and from one row to the next */
    uint32_t format;                            /* FB_W_CTRL: of a pixel there */
    uint16_t left, top, right, bottom;          /* Only these pixels change, the last ones included. */
    float smallest;                             /* FPU_CULL_VAL: of the triangles that leave out one side */
    uint32_t sampled_at;                        /* HALF_OFFSET: 7 is the middle of pixels and texels */
    uint32_t solid_from;                        /* PT_ALPHA_REF: what has holes is there from this alpha on */

    uint32_t fog_colour, vertex_fog_colour;     /* for fog by distance and by vertex */
    uint32_t fog_density;                       /* FOG_DENSITY */
    const uint32_t *fog;                        /* FOG_TABLE: 128 words */
    uint32_t brightest, darkest;                /* Colours stay between these two if a polygon asks for it. */

    uint32_t palette_format;                    /* PAL_RAM_CTRL */
    const uint32_t *palette;                    /* 1,024 colours in it */
    uint32_t texture_row;                       /* TEXT_CONTROL: of textures that have rows, in units of 32 texels */

    /* What is behind everything, as in the chip's memory: three words of a header, and three vertices. They need a place in
     * video memory (32-bit path) where nobody else writes. */
    float behind;                               /* how near it is, 1 over the distance */
    uint32_t plane_at;
    unsigned plane_words;                       /* 0: there is none, and black is behind everything. */
    const uint32_t *plane;
} kr_picture_look;

/* Draws it. That takes as long as Katana's graphics chip needs, a quarter of a frame, and then native code is told (kr_console.h).
 * Until then nothing that it is drawn from should change, but what is sent for another number is another picture. */
void kr_picture_draw(unsigned picture, const kr_picture_look *look);

/* ---- a window that can show more than the game's picture ----
 * It can be wider, and it can have more pixels. If a game's code can draw what is to the left and to the right of a picture, or
 * something sharper, it can do so for the window alone. The game itself goes on as ever, and so do a snapshot, a recording and a
 * player elsewhere whose window has another shape.
 *
 * How many of the picture's pixels there are at each side of one of this size, besides it. 0: the window has the picture's shape,
 * or there is none. This only changes between two frames. */
unsigned kr_picture_beside(unsigned width, unsigned height);

/* Has draw(c, user) do what the game is about to do up to the end of its next picture, aside (kr_state.h), so that nothing remains
 * of it but this: the first picture that is begun there is what the window shows in place of the next one that the game begins, the
 * second in place of the one after that, and so on. Places on them are the game's, so what lies between -beside and 0 is seen now,
 * and what lies as far behind the right edge. All of kr_picture_look comes from the game's own picture, but for what the next one
 * says.
 *
 * Returns 0 if it has not been done, and then the window shows the game's own: nobody is going to see this one, or kr_state_aside
 * does nothing in this build. */
int kr_picture_aside(kr_ctx *c, void (*draw)(kr_ctx *c, void *user), void *user);

/* What is drawn aside can be something else than the game's own picture: one player's view, say, where that has the views of all.
 * These two are for then, and do nothing otherwise.
 *
 * The picture that was begun last has a palette of its own, 1,024 colours which are copied, and other pixels change, the last ones
 * included. */
void kr_picture_differs(const uint32_t *palette, unsigned left, unsigned top, unsigned right, unsigned bottom);
/* Stands for a picture, too, but for the window to leave out the game's. So one can take the place of two, where the game has a
 * picture for the upper half of the screen and another one for the lower half. */
void kr_picture_leave_out(void);

/* A game may copy the picture that the screen shows into a texture and draw with that. So this keeps what the window has of the
 * picture in a frame buffer (`to` in kr_picture_look), as wide and as sharp as it is, until the next call. What is drawn aside can
 * have it as a texture: KR_PICTURE_KEPT is the last word of the header then, and places go from 0 to 1 all the way from the left
 * edge of the window to the right one, and from its top to its bottom. Whether there is one: not without a window, and not after a
 * snapshot has been loaded. */
void kr_picture_keep(uint32_t to);
int kr_picture_is_kept(void);
#define KR_PICTURE_KEPT 0x38000000u             /* a format that no texture has */

#ifdef __cplusplus
}
#endif
#endif /* KR_PICTURE_H */
