/* Native sound mixer: voices in, 44.1 kHz stereo out by default.
 *
 * It is fed in the units a Katana sound driver passes on from a game's sound library
 * (a sample in sound memory, a format, a pitch word, a level, a pan, loop points, key
 * on and off, and the disc's audio with a level and a pan for each side) and mixes on
 * the caller's clock: the caller says "render up to tick N".
 * The reference mix is integer, so a scripted run produces the same samples on
 * every host. With no sink set there is no mixing.
 *
 * It mixes; it does not model a sound chip. There are no registers, no envelope
 * generator beyond a short release and no emulation of the chip's LFO, filter or DSP.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_MIXER_H
#define KR_MIXER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KR_MIXER_RATE     44100u
#define KR_MIXER_HD_RATE  48000u
#define KR_MIXER_VOICES   64u

enum { KR_MIXER_PCM16, KR_MIXER_PCM8, KR_MIXER_ADPCM, KR_MIXER_ADPCM_STREAM };

/* Interleaved signed 16-bit stereo, left first. */
typedef void (*kr_mixer_sink)(const int16_t *frames, unsigned count, void *user);

/* Forget every voice and use this caller-owned sound memory for sample data. */
void kr_mixer_reset(const uint8_t *memory, uint32_t size);

/* Choose before reset. HD uses higher quality voice interpolation, restrained
 * high-band synthesis on low-rate voices, a stereo peak guard and a 48 kHz
 * sink. Requests, voice positions, ramp lengths, disc input and preclip still
 * run on the original clock. It is a local choice, outside game state. */
void kr_mixer_set_hd(int enabled);
unsigned kr_mixer_output_rate(void);
/* At the end of a recording, send the last samples held for filtering.
 * No extra duration. A no-op for the reference mix. */
void kr_mixer_finish(void);

/* Where the output goes. NULL (the default) switches the mixer off. Set it before the
 * first request: voices opened while it was off are not recovered. */
void kr_mixer_set_sink(kr_mixer_sink sink, void *user);
int kr_mixer_active(void);

/* Optional game audio added to the interleaved stereo sum before clipping.
 * Runs synchronously on the render thread. Add signed PCM sample values,
 * keeping the sum within int32_t. NULL detaches. Reset detaches as well. */
typedef void (*kr_mixer_preclip)(int32_t *sum, unsigned frames, void *user);
void kr_mixer_set_preclip(kr_mixer_preclip callback, void *user);

/* How many 44.1 kHz ticks a level, pan or send change on a sounding voice takes to arrive,
 * in a straight line from what is heard to the new setting. 0, the default, is at once,
 * which is what the requests say and what reference digests are made with: a large step
 * in the middle of a waveform then clicks. At most a tenth of a second. A start is never
 * ramped, and the setting survives kr_mixer_reset. */
void kr_mixer_set_ramp(unsigned frames);

/* Settings that take effect at the next key-on. `offset` is into sound memory, `bytes`
 * the sample's size; the loop is [start, end) in samples and starts as the whole sample.
 * `pitch` is octave (signed, bits 14-11) and fraction (bits 9-0): 0 is 44.1 kHz. */
void kr_mixer_open(unsigned voice, uint32_t offset, uint32_t bytes, unsigned format, unsigned pitch);
void kr_mixer_loop_points(unsigned voice, uint32_t start, uint32_t end);
void kr_mixer_close(unsigned voice);          /* back to defaults; a playing voice plays on */

/* Settings that take effect at once. Level is attenuation in 0.375 dB steps (0 loudest).
 * Pan is 0x00 or 0x10 for the centre; 0x01-0x0F turn the left down and 0x11-0x1F the
 * right, 3 dB a step, 0x0F and 0x1F to silence. Send is 15 for full, 3 dB a step, 0 off. */
void kr_mixer_level(unsigned voice, unsigned level);
void kr_mixer_pan(unsigned voice, unsigned pan);
void kr_mixer_send(unsigned voice, unsigned send);
void kr_mixer_pitch(unsigned voice, unsigned octave, unsigned fraction);

/* Start from the first sample with the pending settings, or let go (a 3.6 ms release). */
void kr_mixer_key_on(unsigned voice, int loop);
void kr_mixer_key_off(unsigned voice);

/* The disc's audio: a source of 44.1 kHz stereo frames, mixed in through a send and a pan
 * for each of its two channels (same scales as a voice's). The source is asked for the
 * next `count` frames each time that many are mixed, whatever the send is, so a disc that
 * plays keeps its place while it is turned down; it returns how many it wrote, and the
 * rest count as silence. Both sends start at 0, which is off. */
typedef unsigned (*kr_mixer_cd_source)(int16_t *frames, unsigned count, void *user);
void kr_mixer_cd(kr_mixer_cd_source source, void *user);
void kr_mixer_cd_send(unsigned left, unsigned right);
void kr_mixer_cd_pan(unsigned left, unsigned right);

/* Mix up to this tick of the 44.1 kHz clock, regardless of the sink rate. */
void kr_mixer_render(uint64_t tick);

/* For tests and checks: where a voice is, and whether it sounds. */
int kr_mixer_playing(unsigned voice);
uint32_t kr_mixer_position(unsigned voice);

#ifdef __cplusplus
}
#endif
#endif /* KR_MIXER_H */
