/* Voices: samples in sound memory that play in virtual time.
 *
 * The mixer (kr_mixer.h) makes them heard, if anybody listens. What is here also knows where each of them is whether
 * anybody does or not, so a game that looks at that sees the same in every run. Native code uses it in place of a
 * console's sound library; for a recompiled one, kr_aica.c turns the requests to its driver into the same calls.
 *
 * Every function first has what was asked before mixed up to the present, and then takes effect at once.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_VOICE_H
#define KR_VOICE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KR_VOICES          64u
#define KR_SOUND_MEMORY    (2u << 20)          /* bytes: as large as the console's */

/* Forget all of them, and use this caller-owned sound memory. kr_core.c does this once. */
void kr_voice_reset(uint8_t *memory);
void kr_voice_end(void);                       /* all of them, sounding or not */
void kr_voice_forget(void);                    /* The mixer goes on with those it has. */

/* Sound memory, at an offset or an SH-4 address there; NULL if it is somewhere else. What one is going to write over is
 * mixed first, as far as it is due, so the second is only good until virtual time goes on. */
const void *kr_voice_view(uint32_t at, uint32_t bytes);
void *kr_voice_edit(uint32_t at, uint32_t bytes);

/* A sample for a voice, which is then silent and has no mark. `at` is as above, `format` one of KR_MIXER_PCM16 and so on.
 * The pitch is an octave (0 is 44.1 kHz, -8 to 7) and a fraction of it in 1,024ths. */
void kr_voice_open(unsigned voice, uint32_t at, uint32_t bytes, unsigned format, int octave, unsigned fraction);
void kr_voice_close(unsigned voice);           /* has none any more */
void kr_voice_pitch(unsigned voice, int octave, unsigned fraction);
/* The same only for the ear, until the next of those: for the game the voice goes on as it does, and ends when it does. */
void kr_voice_pitch_heard(unsigned voice, int octave, unsigned fraction);
/* The two for a number of samples a second, with the rounding of the AUDIO64 library */
void kr_voice_pitch_of(uint32_t rate, int *octave, unsigned *fraction);

/* From its first sample. If it loops, it goes on at `from` whenever it reaches `to`; both 0 is all of it. */
void kr_voice_start(unsigned voice, int loops, uint32_t from, uint32_t to);
void kr_voice_start_again(unsigned voice, int loops);          /* with the loop that it has. 0 leaves whether it loops as it was. */
void kr_voice_loop(unsigned voice, uint32_t from, uint32_t to);        /* from now on */
void kr_voice_stop(unsigned voice);

/* As in kr_mixer.h: attenuation in 0.375 dB steps, pan as the chip has it, and 15 for all of it */
void kr_voice_level(unsigned voice, unsigned level);
void kr_voice_pan(unsigned voice, unsigned pan);
void kr_voice_send(unsigned voice, unsigned send);
void kr_voice_side(unsigned voice, unsigned side);             /* the pan on the scale of the AUDIO64 library: 0 right, 31 left */

/* The disc's own music (kr_mixer_cd): how loud each of its channels is, and where it is heard, 0 left and 127 right */
void kr_voice_disc_level(unsigned left, unsigned right);
void kr_voice_disc_side(unsigned left, unsigned right);

/* Where a voice is */
struct kr_voice_now {
    uint32_t position, length;                  /* samples */
    uint32_t loops;                             /* how often it has gone back */
    int playing;
};
void kr_voice_look(unsigned voice, struct kr_voice_now *now);
uint32_t kr_voice_position(unsigned voice);

/* Asks to be told once when a voice that plays gets to a sample, or past it. The last one is the end, or the way back.
 * kr_voice_come() is the lowest voice of those that are there, once each, or -1. */
void kr_voice_mark(unsigned voice, uint32_t sample);
int kr_voice_come(void);

#ifdef __cplusplus
}
#endif
#endif /* KR_VOICE_H */
