/* Private scene recorder for the opt-in TA preview.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_SCENE_H
#define KR_SCENE_H

#include "kr_preview.h"

typedef struct kr_recorder kr_recorder;

kr_recorder *kr_recorder_create(void);
void kr_recorder_free(kr_recorder *r);

/* INIT replaces the recording keyed by OL. CONT adds a segment to the
 * current recording. Latch OL, GLOB_TILE_CLIP and ALLOC_CTRL at both. */
void kr_scene_begin(kr_recorder *r, int continuation, uint32_t ol, uint32_t glob,
                    uint32_t alloc);

/* For native code (kr/kr_picture.h), which has neither object lists nor a region array: the next pass of a picture, or
 * without a continuation the first one of another, which replaces the one with the same key. Each pass covers the whole
 * grid, the first of them on cleared depths. kr_scene_select finds it by KR_SCENE_KEY | key in place of a region array. */
#define KR_SCENE_KEY 0x80000000u
void kr_scene_pass(kr_recorder *r, int continuation, uint32_t key, unsigned columns, unsigned rows, int presorted);

/* Submit one complete parameter (8 or 16 host words) and its latched list.
 * Pass NULL to invalidate the recording on an interrupted split packet. */
void kr_scene_submit(kr_recorder *r, const uint32_t *data, unsigned count, unsigned list);

/* Read the region array from linear 32-bit VRAM. The returned view belongs
 * to r and is valid until the next recorder call. If supplied, *error is
 * NULL on success, a static diagnostic on failure. An incomplete packet
 * or open list only disqualifies the current recording for this request. */
const kr_scene *kr_scene_select(kr_recorder *r, const uint8_t *vram, size_t bytes,
                                uint32_t region_base, uint32_t param_cfg,
                                uint32_t isp_feed, int incomplete, const char **error);

/* For save states (kr_state.h), with the recorder as the user pointer: the recordings, so that
 * a render after a load draws what the game sent before it. */
size_t kr_scene_state_size(void *recorder);
void kr_scene_state_save(void *recorder, uint8_t *out);
int kr_scene_state_load(void *recorder, const uint8_t *in, size_t size, int apply);

/* For rewind checkpoints (kr_state_part_keep): the recordings by reference. A recording's
 * parameters are only ever added to, so a checkpoint notes how many there are and where, and
 * the recorder records the lists that follow somewhere else until no checkpoint refers to them. */
size_t kr_scene_keep_size(void);
void kr_scene_keep(void *recorder, uint8_t *out);
void kr_scene_back(void *recorder, const uint8_t *in);
void kr_scene_drop(void *recorder, const uint8_t *in);
/* A view that kr_scene_select returned, copied to be read later: its parameters stay as they are
 * from hold to let_go, each time it is held. NULL if the view is none of r's. */
void *kr_scene_hold(kr_recorder *r, const kr_scene *view);
void kr_scene_hold_again(void *held);
void kr_scene_let_go(void *held);
unsigned kr_scene_buffers(const kr_recorder *r);        /* how many it has come to need */

#endif
