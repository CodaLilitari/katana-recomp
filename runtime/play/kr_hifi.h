/* Optional high-quality desktop audio. No device or simulation state.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_HIFI_H
#define KR_HIFI_H

#include "kr/kr_mixer.h"

#define KR_HIFI_RATE 48000u

enum kr_hifi_mode { KR_HIFI_OFF, KR_HIFI_AUTO, KR_HIFI_FILTER };

/* Enable on the mixer thread after opening the audio stream. A NULL
 * directory selects the built-in filter alone. The prefix is copied. */
void kr_hifi_start(const char *directory);
void kr_hifi_installed(enum kr_hifi_mode mode);  /* AUTO checks sounds-hd beside the player */
void kr_hifi_stop(void);
void kr_hifi_clear(void);

/* Convert the complete mix, including interleaved movie or disc stereo.
 * Pass a 44,100 Hz stream. The callback receives up to 512 frames at a time. */
void kr_hifi_output(const int16_t *frames, unsigned count, kr_mixer_sink sink, void *user);

#endif
