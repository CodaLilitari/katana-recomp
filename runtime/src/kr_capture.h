/* Optional one-request diagnostic. Called on the emulated CPU thread.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_CAPTURE_H
#define KR_CAPTURE_H

#include "kr_scene.h"

#ifdef KR_TRACE

extern kr_recorder *kr_capture;
int kr_capture_configure(uint32_t request, int rgb);
void kr_capture_write(uint32_t address, uint32_t value);
void kr_capture_render(uint64_t request, int incomplete);
int kr_capture_report(void);
#endif

#endif
