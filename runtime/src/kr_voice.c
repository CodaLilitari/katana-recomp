/* Voices: samples in sound memory that play in virtual time (kr_voice.h).
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_voice.h"
#include "kr/kr.h"
#include "kr/kr_mixer.h"
#include "kr/kr_state.h"

#include <math.h>
#include <string.h>

typedef struct {
    uint64_t tick;                              /* when `position` was right */
    uint32_t position, phase, step;
    uint32_t length, start, end, mark, loops;
    int loop, playing;
} voice;

static struct {
    voice voices[KR_VOICES];
    uint64_t marked, there;                     /* a bit for each: those with a mark, and those that have come to it */
} now;
static uint8_t *sound_memory;

#define BIT(v) (UINT64_C(1) << ((v) - now.voices))

static void mix(void) { if (kr_mixer_active()) kr_mixer_render(kr_audio_tick()); }

/* ---- where each one is ------------------------------------------------------------------------- */

/* One sample at natural pitch = 1024 fine steps, shifted by eight to preserve the phase even at octave -8. */
#define PHASE_ONE (1u << 18)

static uint32_t step_of(int octave, unsigned fraction) {
    return (1024u + (fraction & 1023u)) << (((unsigned)octave & 15u) ^ 8u);
}

static void advance(voice *v) {
    if (!v->playing) return;
    uint64_t tick = kr_audio_tick(), elapsed = tick - v->tick;
    v->tick = tick;
    uint64_t phase = (elapsed % PHASE_ONE) * v->step + v->phase;
    uint64_t next = v->position + (elapsed / PHASE_ONE) * v->step + phase / PHASE_ONE;
    v->phase = (uint32_t)(phase % PHASE_ONE);
    if (v->mark) {
        /* Test the unwrapped advance, including crossings between two looks. The mark at the very end is the way back. */
        uint32_t target = v->mark;
        if (target <= v->position && v->loop) target += v->end - v->start;
        if (next >= target) {
            now.there |= BIT(v);
            now.marked &= ~BIT(v);
            v->mark = 0;
        }
    }
    if (next >= v->end) {
        if (v->loop) {
            uint64_t span = v->end - v->start, over = next - v->end;
            v->loops += (uint32_t)(over / span + 1u);
            next = v->start + over % span;
        } else {
            next = v->end;
            v->playing = 0;
        }
    }
    v->position = (uint32_t)next;
}

static void forget_mark(voice *v) {
    now.marked &= ~BIT(v);
    now.there &= ~BIT(v);
    v->mark = 0;
}

static void from_the_beginning(voice *v) {
    v->tick = kr_audio_tick();
    v->position = v->phase = 0;
    v->playing = 1;
}

/* Banks give an offset, others an SH-4 address. */
static uint32_t offset_of(uint32_t at) {
    if (at < KR_SOUND_MEMORY) return at;
    if (at >= 0xE0000000u) return UINT32_MAX;
    at &= 0x1FFFFFFFu;
    return at >= 0x00800000u && at < 0x00800000u + KR_SOUND_MEMORY ? at - 0x00800000u : UINT32_MAX;
}

/* ---- what can be asked ---------------------------------------------------------------------------- */

void kr_voice_open(unsigned number, uint32_t at, uint32_t bytes, unsigned format, int octave, unsigned fraction) {
    if (number >= KR_VOICES) return;
    mix();
    voice *v = &now.voices[number];
    uint32_t offset = offset_of(at);
    kr_mixer_open(number, offset, bytes, format, ((unsigned)octave & 15u) << 11 | (fraction & 1023u));
    forget_mark(v);
    memset(v, 0, sizeof *v);
    if (!bytes || bytes > KR_SOUND_MEMORY || offset > KR_SOUND_MEMORY - bytes) return;
    switch (format) {
    case KR_MIXER_PCM16: v->length = bytes / 2u; break;
    case KR_MIXER_PCM8: v->length = bytes; break;
    case KR_MIXER_ADPCM: case KR_MIXER_ADPCM_STREAM: v->length = bytes * 2u; break;
    default: return;
    }
    v->end = v->length;
    v->step = step_of(octave, fraction);
}

void kr_voice_close(unsigned number) {
    if (number >= KR_VOICES) return;
    mix();
    kr_mixer_close(number);
    forget_mark(&now.voices[number]);
    memset(&now.voices[number], 0, sizeof(voice));
}

void kr_voice_pitch(unsigned number, int octave, unsigned fraction) {
    if (number >= KR_VOICES) return;
    mix();
    kr_mixer_pitch(number, (unsigned)octave, fraction);
    advance(&now.voices[number]);
    now.voices[number].step = step_of(octave, fraction);
}

void kr_voice_pitch_heard(unsigned number, int octave, unsigned fraction) {
    if (number >= KR_VOICES) return;
    mix();
    kr_mixer_pitch(number, (unsigned)octave, fraction);
}

void kr_voice_start(unsigned number, int loops, uint32_t from, uint32_t to) {
    if (number >= KR_VOICES) return;
    mix();
    if (from || to) kr_mixer_loop_points(number, from, to);
    kr_mixer_key_on(number, loops);
    voice *v = &now.voices[number];
    if (!v->length) return;
    forget_mark(v);
    if (from < to && to <= v->length) {
        v->start = from;
        v->end = to;
    }
    v->loop = loops != 0;
    from_the_beginning(v);
}

void kr_voice_start_again(unsigned number, int loops) {
    if (number >= KR_VOICES) return;
    mix();
    kr_mixer_key_on(number, loops);
    voice *v = &now.voices[number];
    if (!v->length) return;
    forget_mark(v);
    if (loops) v->loop = 1;
    from_the_beginning(v);
}

void kr_voice_loop(unsigned number, uint32_t from, uint32_t to) {
    if (number >= KR_VOICES) return;
    mix();
    kr_mixer_loop_points(number, from, to);
    voice *v = &now.voices[number];
    if (from >= to || to > v->length) return;
    advance(v);
    forget_mark(v);
    v->start = from;
    v->end = to;
    v->loop = 1;
}

void kr_voice_stop(unsigned number) {
    if (number >= KR_VOICES) return;
    mix();
    kr_mixer_key_off(number);
    voice *v = &now.voices[number];
    advance(v);
    forget_mark(v);
    v->playing = 0;
}

void kr_voice_level(unsigned number, unsigned level) { mix(); kr_mixer_level(number, level); }
void kr_voice_pan(unsigned number, unsigned pan) { mix(); kr_mixer_pan(number, pan); }
void kr_voice_send(unsigned number, unsigned send) { mix(); kr_mixer_send(number, send); }

/* The library's scale runs from 0 (right) through 16 (centre) to 31 (left). Its driver turns the half below 16 round before
 * it reaches the chip's scale, and sends 0 and 1 to the same end. */
void kr_voice_side(unsigned number, unsigned side) {
    side &= 31u;
    kr_voice_pan(number, side >= 16u ? side : side ? (16u - side) & 15u : 15u);
}

/* The disc's two channels have one side each on that scale, 0 (left) through 64 (centre) to 127 (right). The driver keeps
 * the top five bits and folds them onto the chip's scale. */
static unsigned side_of_disc(unsigned side) {
    uint32_t pan = (side >> 2) - 16u;
    if (pan & 0x80000000u) pan = (pan ^ 0xFFu) + 0x10u;
    return pan & 31u;
}
void kr_voice_disc_level(unsigned left, unsigned right) {
    mix();
    kr_mixer_cd_send((left & 0x7Fu) >> 3, (right & 0x7Fu) >> 3);
}
void kr_voice_disc_side(unsigned left, unsigned right) {
    mix();
    kr_mixer_cd_pan(side_of_disc(left), side_of_disc(right));
}

/* ---- what can be known ------------------------------------------------------------------------------- */

void kr_voice_look(unsigned number, struct kr_voice_now *at) {
    memset(at, 0, sizeof *at);
    if (number >= KR_VOICES) return;
    voice *v = &now.voices[number];
    advance(v);
    *at = (struct kr_voice_now){v->position, v->length, v->loops, v->playing};
}

uint32_t kr_voice_position(unsigned number) {
    struct kr_voice_now at;
    kr_voice_look(number, &at);
    return at.position;
}

void kr_voice_mark(unsigned number, uint32_t sample) {
    if (number >= KR_VOICES) return;
    voice *v = &now.voices[number];
    if (!v->playing || sample <= v->start || sample > v->end) return;
    advance(v);
    if (!v->playing) return;
    v->mark = sample;
    now.marked |= BIT(v);
}

int kr_voice_come(void) {
    if (!(now.marked | now.there)) return -1;
    for (unsigned i = 0; i < KR_VOICES; i++) {
        uint64_t bit = UINT64_C(1) << i;
        if (now.marked & bit) advance(&now.voices[i]);
        if (!(now.there & bit)) continue;
        now.there &= ~bit;
        return (int)i;
    }
    return -1;
}

/* As that library works it out, in single precision: the fraction is one more than it should be, unless it is 0 or nearly all
 * of the octave. Of all 1.1 million rates 131 from 176,400 on come out otherwise there: its logarithms and powers are not exact. */
void kr_voice_pitch_of(uint32_t rate, int *octave, unsigned *fraction) {
    float samples = (float)(rate < 2506u ? 2506u : rate);
    int o = 0;
    while (samples >= ldexpf(88200.0f, o)) o++;
    while (samples < ldexpf(44100.0f, o)) o--;
    float more = (samples / ldexpf(44100.0f, o) - 1.0f) * 1024.0f;
    *octave = o;
    *fraction = (unsigned)(more > 0.0f && more < 1023.0f ? more + 1.0f : more);
}

/* ---- all of them ------------------------------------------------------------------------------------------ */

void kr_voice_forget(void) { memset(&now, 0, sizeof now); }

void kr_voice_end(void) {
    if (kr_mixer_active()) {
        mix();
        for (unsigned i = 0; i < KR_VOICES; i++) {
            if (kr_mixer_playing(i)) kr_mixer_key_off(i);
            kr_mixer_close(i);
        }
    }
    kr_voice_forget();
}

const void *kr_voice_view(uint32_t at, uint32_t bytes) {
    uint32_t offset = offset_of(at);
    return offset < KR_SOUND_MEMORY && bytes <= KR_SOUND_MEMORY - offset ? sound_memory + offset : NULL;
}
void *kr_voice_edit(uint32_t at, uint32_t bytes) {
    if (!kr_voice_view(at, bytes)) return NULL;
    mix();
    kr_sound_ram_written(offset_of(at), bytes);
    return sound_memory + offset_of(at);
}

void kr_voice_reset(uint8_t *memory) {
    sound_memory = memory;
    kr_voice_forget();
    kr_mixer_reset(memory, KR_SOUND_MEMORY);
    kr_state_block("voices", &now, sizeof now, KR_STATE_GAME);
}
