/* Optional bounded request diagnostics. Called on the emulated CPU thread.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_CAPTURE_H
#define KR_CAPTURE_H

#include "kr_scene.h"

#ifdef KR_TRACE

extern kr_recorder *kr_capture;
#define KR_MAX_PREVIEWS 16
int kr_capture_configure(const uint32_t *requests, unsigned count, int rgb);
void kr_capture_write(uint32_t address, uint32_t value);
void kr_capture_render(uint64_t request, int incomplete);
/* A line for each, to compare two runs by (KR_PICTURES in docs/headless.md); FROM-TO, where in video memory textures are; and one
 * picture's number, of which every word is written */
int kr_capture_pictures(const char *file, const char *textures, uint32_t shown);
extern int kr_capture_no_textures;                  /* not 0: they are not looked at, as long as something in them may differ */
int kr_capture_report(void);
#endif

#endif
