/* Optional host front end: live video, input and pacing.
 *
 * The headless runner attaches nothing, and every hook below is then skipped. A front
 * end (runtime/play) attaches one kr_host before calling the boot entry. Hooks run on
 * the guest thread at device events, so they may read guest memory but must not change
 * anything the game can observe except through the controller interface (kr_maple.h),
 * and frame_read below. That keeps a run a pure function of the disc and the input
 * stream, apart from the pixels of a frame the game reads back.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_HOST_H
#define KR_HOST_H

#include "kr/kr.h"

typedef struct {
    /* Every vertical blank, before the controller is read for that frame: sample host
     * input, present, pace to real time. */
    void (*vblank)(kr_ctx *c);
    /* The game asked the PowerVR2 to render (a write to STARTRENDER). incomplete is
     * nonzero when a tile-accelerator list was still open. */
    void (*render)(int incomplete);
    /* A write to a PowerVR2 register whose reset value the renderer needs to tell from
     * a written zero (PT_ALPHA_REF, HALF_OFFSET). address is physical. */
    void (*pvr_write)(uint32_t address, uint32_t value);
    /* The tile accelerator was initialised (TA_LIST_INIT) or continued (TA_LIST_CONT)
     * with these latched TA_OL_BASE, TA_GLOB_TILE_CLIP and TA_ALLOC_CTRL values. */
    void (*ta_begin)(int continuation, uint32_t ol_base, uint32_t glob_tile_clip, uint32_t alloc_ctrl);
    /* The same for native code's pictures (kr/kr_picture.h), which have no lists in video memory: kr_scene_pass has the
     * arguments (kr_scene.h). */
    void (*picture_pass)(int continuation, uint32_t key, unsigned columns, unsigned rows, int presorted);
    /* One complete tile-accelerator parameter: 8 or 16 host words and the latched list
     * (0 opaque ... 4 punch-through). data is NULL when a parameter or list was cut
     * short by a reset. The words are valid only during the call. */
    void (*ta_parameter)(const uint32_t *data, unsigned count, unsigned list);
    /* The game is about to read video memory that kr_host_watch_vram named: offsets lo up
     * to hi on the 32-bit path. Called once, after which the range is forgotten. This hook
     * may write guest memory: a front end that drew the frame the game reads back writes
     * it there, as the console's renderer would have. */
    void (*frame_read)(uint32_t lo, uint32_t hi);
    /* For native code that can draw more than its picture (kr/kr_picture.h): how many of the picture's pixels there are in the
     * window at each side of one of this size, */
    unsigned (*beside)(unsigned width, unsigned height);
    /* and that it is about to draw one for the window alone, with begins 1. Returns 0 if nobody will see it, and that is all then.
     * Else it comes through picture_pass and ta_parameter, one picture or several, and these stand in for those that the game
     * begins afterwards, in the same order. vblank, render and pvr_write are not called meanwhile. With begins 0: it has. */
    int (*picture_aside)(int begins);
    /* Of the one that has begun last: its own palette, and which pixels change (kr_picture_differs). And one that has nothing: what
     * it stands in for is not shown at all (kr_picture_leave_out). */
    void (*picture_differs)(const uint32_t *palette, unsigned left, unsigned top, unsigned right, unsigned bottom);
    void (*picture_leave_out)(void);
    /* That the window's picture of the frame buffer at this place is to be kept, and whether there is one (kr_picture_keep) */
    void (*picture_keep)(uint32_t to);
    int (*picture_is_kept)(void);
} kr_host;

/* The structure must outlive the run. Pass NULL to detach. */
void kr_host_attach(const kr_host *host);

/* Have frame_read called before the game next reads video memory from lo up to hi,
 * offsets on the 32-bit path. A range overlapping one already named replaces it; at most
 * four are kept, the oldest giving way. */
void kr_host_watch_vram(uint32_t lo, uint32_t hi);

/* For the runtime's reads: the game reads size bytes of video memory at this offset on
 * the 32-bit path. Calls frame_read for each named range it touches. */
void kr_host_vram_read(uint32_t offset, uint32_t size);

/* For kr_picture.c: the next pass of a picture, or the first of another; one of the renderer's settings, by its offset
 * among the PowerVR2's registers, where they are kept; and that the picture whose key is there is drawn now. */
void kr_dev_picture_pass(int continuation, uint32_t key, unsigned columns, unsigned rows, int presorted);
void kr_dev_picture_set(uint32_t offset, uint32_t value);
void kr_dev_render(void);
unsigned kr_dev_picture_beside(unsigned width, unsigned height);
int kr_dev_picture_aside(int begins);
void kr_dev_picture_differs(const uint32_t *palette, unsigned left, unsigned top, unsigned right, unsigned bottom);
void kr_dev_picture_leave_out(void);
void kr_dev_picture_keep(uint32_t to);
int kr_dev_picture_is_kept(void);

/* Which revision of the system bus the game finds (0x005F689C). It is the production console's
 * unless a front end says something else before the run. Katana's peripheral library asks the
 * fourth controller only from revision 2 on, and Kamui sees by it which faults of the graphics
 * chip it has to work around (docs/maple.md#the-fourth-controller). */
#define KR_PRODUCTION_BUS 0x0Bu
void kr_dev_set_bus_revision(uint32_t revision);

#endif
