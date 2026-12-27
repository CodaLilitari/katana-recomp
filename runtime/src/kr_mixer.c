/* Native sound mixer. See kr/kr_mixer.h for what it is and is not.
 *
 * The scales are the ones a Katana sound driver hands through unchanged, as the sound
 * chip's user manual tabulates them: level in 0.375 dB steps, pan and send in 3 dB steps,
 * pitch as an octave and a 10-bit fraction, and the 4-bit Yamaha ADPCM whose decoder the
 * same manual gives as
 *     X(n) = X(n-1) + sign * (L3 + L2/2 + L1/4 + 1/8) * D(n)
 *     D(n+1) = f(L3 L2 L1) * D(n), 127 <= D <= 24576, D(0) = 127
 * with f = 0.8984375 for 0-3, then 1.19921875, 1.59765625, 2.0 and 2.3984375.
 * Written from that description and from what Demolition's driver is seen to do with its
 * requests. No emulator source was consulted.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_mixer.h"
#include "kr/kr_state.h"

#include <string.h>

#define PHASE_BITS   18u
#define PHASE_ONE    (1u << PHASE_BITS)
#define RELEASE      159u            /* 3.6 ms at 44.1 kHz: the fastest release rate */
#define CHUNK        512u

typedef struct {
    uint32_t base, length;           /* in sound memory; in samples */
    uint32_t start, end;             /* loop, [start, end) */
    uint32_t step;
    uint8_t format, loop;
} source;

typedef struct {
    source pending, live;
    uint32_t position, phase;        /* the sample being played and the fraction past it */
    uint32_t next_index;             /* which sample s1 holds */
    int32_t s0, s1;
    int32_t x, delta;                /* ADPCM decoder, after the sample in s1 */
    int32_t loop_x, loop_delta;      /* the decoder as it stood before the loop's first sample */
    uint8_t loop_saved, playing, ending;
    uint8_t level, pan, send;        /* as they sound now */
    uint8_t next_level, next_pan, next_send;     /* as the next key-on will set them */
    uint32_t release;                /* output samples left of a release, 0 when held */
    int32_t gain_l, gain_r;          /* Q15 */
    int32_t from_l, from_r;          /* where a ramp to gain_l and gain_r started */
    uint32_t ramp_left, ramp_total;  /* output samples of that ramp still to come, and its length */
    uint8_t closed_tail;              /* a closed bank may be replaced before the fade finishes */
    int32_t tail[RELEASE];            /* mono, indexed by the remaining release time minus one */
} voice;

static voice voices[KR_MIXER_VOICES];
static const uint8_t *ram;
static uint32_t ram_size;
static kr_mixer_sink sink;
static void *sink_user;
static kr_mixer_preclip preclip;
static void *preclip_user;
static kr_mixer_detail detail_wave;
static kr_mixer_preclip finish_mix;
static uint64_t rendered;
static int32_t level_gain[256];      /* Q15 */
static kr_mixer_cd_source cd_source;
static void *cd_user;
static unsigned ramp;                /* 0: a level, pan or send change is heard at once */
static uint8_t cd_send[2], cd_pans[2];
static int32_t cd_gain[2][2];        /* Q15: [disc channel][output side] */

/* 10^(-0.375 * 2^k / 20) in Q30, k = 0..7: one constant per bit of the level. */
static const uint32_t level_bits[8] = {
    1028371116u, 984917536u, 903441154u, 760150998u, 538145694u, 269711752u, 67748529u, 4274643u
};
/* 10^(-3 * (15 - n) / 20) in Q15; 0 is off. */
static const int32_t step_gain[16] = {
    0, 260, 368, 519, 734, 1036, 1464, 2068, 2920, 4125, 5827, 8231, 11627, 16423, 23198, 32768
};
static const int32_t adpcm_scale[8] = { 230, 230, 230, 230, 307, 409, 512, 614 };   /* f * 256 */

static void tables(void) {
    if (level_gain[0]) return;
    for (unsigned level = 0; level < 256; level++) {
        uint64_t gain = 1u << 30;
        for (unsigned bit = 0; bit < 8; bit++)
            if (level & (1u << bit)) gain = (gain * level_bits[bit] + (1u << 29)) >> 30;
        level_gain[level] = (int32_t)((gain + (1u << 14)) >> 15);
    }
}

static void pan_gain(unsigned pan, int64_t gain, int32_t *left, int32_t *right) {
    int32_t l = 32768, r = 32768;
    if (pan & 0x10u) r = step_gain[15u - (pan & 15u)];
    else l = step_gain[15u - (pan & 15u)];
    *left = (int32_t)((gain * l) >> 15);
    *right = (int32_t)((gain * r) >> 15);
}

/* The gain a voice last sounded at: part of the way from where a ramp started to its target. */
static int32_t ramped(int32_t from, int32_t to, const voice *v) {
    return v->ramp_left ? to + (int32_t)((int64_t)(from - to) * v->ramp_left / v->ramp_total) : to;
}

static void set_gain(voice *v) {
    int32_t was_l = v->gain_l, was_r = v->gain_r;
    int32_t now_l = ramped(v->from_l, was_l, v), now_r = ramped(v->from_r, was_r, v);
    int64_t gain = ((int64_t)level_gain[v->level] * step_gain[v->send & 15u]) >> 15;
    pan_gain(v->pan, gain, &v->gain_l, &v->gain_r);
    if (v->gain_l == was_l && v->gain_r == was_r) return;      /* the same setting again: let a ramp finish */
    v->ramp_left = 0;
    if (ramp && v->playing) {                                  /* from what is heard now, not from the old target */
        v->from_l = now_l;
        v->from_r = now_r;
        v->ramp_left = v->ramp_total = ramp;
    }
}

static void set_cd_gain(void) {
    for (unsigned ch = 0; ch < 2; ch++)
        pan_gain(cd_pans[ch], step_gain[cd_send[ch] & 15u], &cd_gain[ch][0], &cd_gain[ch][1]);
}

/* A driver keeps a copy of each voice's settings and hands the whole copy over at key-on.
 * Opening or closing a voice resets the copy only, so a voice that still sounds is not
 * touched. Level, pan, send and pitch requests change the copy and the sound together. */
static void defaults(voice *v) {
    memset(&v->pending, 0, sizeof v->pending);
    v->next_level = 0;
    v->next_pan = 0x10;
    v->next_send = 15;
}

void kr_mixer_reset(const uint8_t *memory, uint32_t size) {
    tables();
    kr_mixer_set_preclip(NULL, NULL);
    memset(voices, 0, sizeof voices);
    for (unsigned i = 0; i < KR_MIXER_VOICES; i++) {
        defaults(&voices[i]);
        voices[i].pan = 0x10;
        voices[i].send = 15;
        set_gain(&voices[i]);
    }
    ram = memory;
    ram_size = size;
    rendered = 0;
    cd_send[0] = cd_send[1] = 0;
    cd_pans[0] = 0x1F;               /* the disc's left to the left, its right to the right */
    cd_pans[1] = 0x0F;
    set_cd_gain();
    /* What is sounding is restored with a save state, so that sound goes on from there; the
     * game cannot observe it. */
    kr_state_block("mixer-voices", voices, sizeof voices, KR_STATE_HOST);
    kr_state_block("mixer-rendered", &rendered, sizeof rendered, KR_STATE_HOST);
}


void kr_mixer_set_preclip(kr_mixer_preclip callback, void *user) {
    preclip = callback;
    preclip_user = user;
}

void kr_mixer_set_detail(kr_mixer_detail detail, kr_mixer_preclip finish) {
    detail_wave = detail;
    finish_mix = finish;
}

const int32_t *kr_mixer_detail_pcm(const int16_t *pcm, unsigned samples) {
    return detail_wave && pcm && samples ? detail_wave(pcm, samples, KR_MIXER_PCM16) : NULL;
}

void kr_mixer_cd(kr_mixer_cd_source source, void *user) {
    cd_source = source;
    cd_user = user;
}

void kr_mixer_cd_send(unsigned left, unsigned right) {
    cd_send[0] = (uint8_t)(left & 15u);
    cd_send[1] = (uint8_t)(right & 15u);
    set_cd_gain();
}

void kr_mixer_cd_pan(unsigned left, unsigned right) {
    cd_pans[0] = (uint8_t)(left & 31u);
    cd_pans[1] = (uint8_t)(right & 31u);
    set_cd_gain();
}

void kr_mixer_set_ramp(unsigned frames) {
    ramp = frames > KR_MIXER_RATE / 10u ? KR_MIXER_RATE / 10u : frames;
}

void kr_mixer_set_sink(kr_mixer_sink out, void *user) {
    sink = out;
    sink_user = user;
}

int kr_mixer_active(void) { return sink != NULL && ram != NULL; }

/* ---- sample data ----------------------------------------------------------------------- */

static int32_t clamp16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

static int32_t pcm(const source *s, uint32_t index) {
    if (s->format == KR_MIXER_PCM16) {
        uint32_t at = s->base + 2u * index;
        if (at + 2u > ram_size) return 0;
        return (int16_t)((uint16_t)ram[at] | (uint16_t)ram[at + 1u] << 8);
    }
    uint32_t at = s->base + index;
    return at < ram_size ? (int32_t)(int8_t)ram[at] * 256 : 0;
}

static void decode_nibble(voice *v, unsigned nibble) {
    int32_t change = (int32_t)((2u * (nibble & 7u) + 1u) * (uint32_t)v->delta) >> 3;
    v->x = clamp16(nibble & 8u ? v->x - change : v->x + change);
    v->delta = (v->delta * adpcm_scale[nibble & 7u]) >> 8;
    if (v->delta < 127) v->delta = 127;
    if (v->delta > 24576) v->delta = 24576;
}

void kr_mixer_decode_adpcm(const uint8_t *data, unsigned samples, int16_t *out) {
    voice v = {.delta = 127};
    for (unsigned i = 0; i < samples; ++i) {
        decode_nibble(&v, (data[i >> 1] >> (4u * (i & 1u))) & 15u);
        out[i] = (int16_t)v.x;
    }
}

static void adpcm_decode(voice *v, uint32_t index) {
    uint32_t at = v->live.base + index / 2u;
    unsigned nibble = at < ram_size ? (ram[at] >> ((index & 1u) * 4u)) & 15u : 0;   /* low half first */
    decode_nibble(v, nibble);
}

/* Move s1 on to the sample that follows it in playing order. */
static void fetch(voice *v) {
    const source *s = &v->live;
    uint32_t index = v->next_index + 1u;
    if (index >= s->end) {
        if (!s->loop || s->start >= s->end) {
            v->ending = 1;                         /* nothing follows the last sample */
            v->next_index = s->end;
            v->s1 = 0;
            return;
        }
        index = s->start;
        if (s->format == KR_MIXER_ADPCM && v->loop_saved) {
            v->x = v->loop_x;
            v->delta = v->loop_delta;
        }
    }
    v->next_index = index;
    if (s->format < KR_MIXER_ADPCM) {
        v->s1 = pcm(s, index);
        return;
    }
    if (index == s->start && !v->loop_saved) {
        v->loop_x = v->x;
        v->loop_delta = v->delta;
        v->loop_saved = 1;
    }
    adpcm_decode(v, index);
    v->s1 = v->x;
}

/* ---- requests ----------------------------------------------------------------------------- */

static voice *get(unsigned index) { return index < KR_MIXER_VOICES ? &voices[index] : NULL; }

static uint32_t pitch_step(unsigned octave, unsigned fraction) {
    return (1024u + (fraction & 1023u)) << ((octave & 15u) ^ 8u);
}

void kr_mixer_open(unsigned index, uint32_t offset, uint32_t bytes, unsigned format, unsigned pitch) {
    voice *v = get(index);
    if (!v || !kr_mixer_active()) return;
    defaults(v);
    if (format > KR_MIXER_ADPCM_STREAM || !bytes || offset >= ram_size || bytes > ram_size - offset) return;
    source *s = &v->pending;
    s->base = offset;
    s->format = (uint8_t)format;
    s->length = format == KR_MIXER_PCM16 ? bytes / 2u : format == KR_MIXER_PCM8 ? bytes : bytes * 2u;
    s->start = 0;
    s->end = s->length;
    s->step = pitch_step(pitch >> 11, pitch);
}

void kr_mixer_loop_points(unsigned index, uint32_t start, uint32_t end) {
    voice *v = get(index);
    if (!v || !kr_mixer_active() || start >= end || end > v->pending.length) return;
    v->pending.start = start;
    v->pending.end = end;
    v->pending.loop = 1;
}

void kr_mixer_level(unsigned index, unsigned level) {
    voice *v = get(index);
    if (!v || !kr_mixer_active()) return;
    v->level = v->next_level = (uint8_t)level;
    set_gain(v);
}

void kr_mixer_pan(unsigned index, unsigned pan) {
    voice *v = get(index);
    if (!v || !kr_mixer_active()) return;
    v->pan = v->next_pan = (uint8_t)(pan & 31u);
    set_gain(v);
}

void kr_mixer_send(unsigned index, unsigned send) {
    voice *v = get(index);
    if (!v || !kr_mixer_active()) return;
    v->send = v->next_send = (uint8_t)(send & 15u);
    set_gain(v);
}

void kr_mixer_pitch(unsigned index, unsigned octave, unsigned fraction) {
    voice *v = get(index);
    if (!v || !kr_mixer_active()) return;
    uint32_t step = pitch_step(octave, fraction);
    if (v->live.step != step) v->closed_tail = 0;
    v->pending.step = v->live.step = step;
}

void kr_mixer_key_on(unsigned index, int loop) {
    voice *v = get(index);
    if (!v || !kr_mixer_active()) return;
    v->pending.loop = loop != 0;
    v->live = v->pending;
    v->level = v->next_level;
    v->pan = v->next_pan;
    v->send = v->next_send;
    set_gain(v);
    v->ramp_left = 0;                               /* a start is not a change: it begins at its own gain */
    v->playing = v->ending = 0;
    v->release = 0;
    v->closed_tail = 0;
    if (!v->live.length || v->live.start >= v->live.end) return;
    v->position = v->phase = 0;
    v->x = 0;
    v->delta = 127;
    v->loop_saved = 0;
    v->next_index = UINT32_MAX;                     /* so that the first fetch reads sample 0 */
    fetch(v);
    v->s0 = v->s1;
    fetch(v);
    v->playing = 1;
}

void kr_mixer_key_off(unsigned index) {
    voice *v = get(index);
    if (v && kr_mixer_active() && v->playing && !v->release) v->release = RELEASE;
}

int kr_mixer_playing(unsigned index) {
    const voice *v = get(index);
    return v && v->playing;
}

uint32_t kr_mixer_position(unsigned index) {
    const voice *v = get(index);
    return v ? v->position : 0;
}

/* ---- mixing ------------------------------------------------------------------------------- */

/* Resolve the current bytes at each block. A rewind can replace a bank
 * without a new key-on. Keep stepping the original decoder for the clock. */
static const int32_t *resolve_wave(const source *s) {
    const int32_t *wave = NULL;
    if (detail_wave && s->format == KR_MIXER_ADPCM &&
        s->length && s->length <= UINT32_MAX / 4u && !(s->length & 1u) &&
        s->base < ram_size && s->length / 2u <= ram_size - s->base)
        wave = detail_wave(ram + s->base, s->length, s->format);
    return wave;
}

static int32_t interpolate(const voice *v, const int32_t *wave) {
    const source *s = &v->live;
    int32_t a = v->s0, b = v->s1;
    uint32_t phase = v->phase;
    if (wave && v->position < s->end && (v->next_index < v->position + 1u ||
                                         (v->ending && s->end < s->length))) {
        /* A discontinuity in source time. Interpolate across the loop
         * boundary itself, without reading beyond the requested end. */
        a = wave[4u * v->position];
        b = v->ending ? 0 : wave[4u * v->next_index];
    } else if (wave && v->position < s->end) {
        phase *= 4u;
        uint32_t j = 4u * v->position + (phase >> PHASE_BITS);
        a = wave[j];
        b = j + 1u < 4u * s->length ? wave[j + 1u] : 0;
        phase &= PHASE_ONE - 1u;
    }
    return a + (int32_t)(((int64_t)(b - a) * (int32_t)phase) >> PHASE_BITS);
}

static void advance(voice *v) {
    v->phase += v->live.step;
    for (uint32_t steps = v->phase >> PHASE_BITS; steps && v->playing; steps--) {
        if (v->ending) {                       /* s0 was the last sample */
            v->position = v->live.end;
            v->playing = 0;
            break;
        }
        v->position = v->next_index;
        v->s0 = v->s1;
        fetch(v);
    }
    v->phase &= PHASE_ONE - 1u;
}

/* A driver can key off, close and immediately load another bank into
 * the same memory. Keep only the remaining 3.6 ms of a released ADPCM
 * voice. Playback time, channel gain and pan still advance in mix().
 * The samples belong to the host snapshot, never to a cache pointer. */
void kr_mixer_close(unsigned index) {
    voice *v = get(index);
    if (!v || !kr_mixer_active()) return;
    if (v->playing && v->release && v->release <= RELEASE && !v->closed_tail &&
        v->live.format == KR_MIXER_ADPCM) {
        voice cursor = *v;
        const int32_t *wave = resolve_wave(&cursor.live);
        for (unsigned i = v->release; i; i--) {
            v->tail[i - 1] = cursor.playing ? interpolate(&cursor, wave) : 0;
            if (cursor.playing) advance(&cursor);
        }
        v->closed_tail = 1;
    }
    defaults(v);
}

static void mix(voice *v, int32_t *out, unsigned count) {
    int held = v->closed_tail && v->release && v->release <= RELEASE;
    const int32_t *wave = held ? NULL : resolve_wave(&v->live);
    for (unsigned i = 0; i < count && v->playing; i++) {
        int32_t sample = held ? v->tail[v->release - 1] : interpolate(v, wave);
        int32_t left = v->gain_l, right = v->gain_r;
        if (v->ramp_left) {
            v->ramp_left--;
            left = ramped(v->from_l, left, v);
            right = ramped(v->from_r, right, v);
        }
        if (v->release) {
            left = (int32_t)((int64_t)left * v->release / RELEASE);
            right = (int32_t)((int64_t)right * v->release / RELEASE);
            if (!--v->release) v->playing = 0;
        }
        out[2u * i] += (int32_t)(((int64_t)sample * left) >> 15);
        out[2u * i + 1u] += (int32_t)(((int64_t)sample * right) >> 15);

        advance(v);
    }
}

void kr_mixer_render(uint64_t tick) {
    if (!kr_mixer_active()) return;
    while (rendered < tick) {
        unsigned count = tick - rendered > CHUNK ? CHUNK : (unsigned)(tick - rendered);
        int32_t sum[2u * CHUNK];
        int16_t out[2u * CHUNK];
        memset(sum, 0, sizeof(int32_t) * 2u * count);
        for (unsigned i = 0; i < KR_MIXER_VOICES; i++)
            if (voices[i].playing) mix(&voices[i], sum, count);
        if (cd_source) {
            /* Always ask: the disc turns whether or not anything of it is let through. */
            unsigned got = cd_source(out, count, cd_user);
            if (got > count) got = count;
            if (cd_gain[0][0] | cd_gain[0][1] | cd_gain[1][0] | cd_gain[1][1])
                for (unsigned i = 0; i < got; i++) {
                    int32_t l = out[2u * i], r = out[2u * i + 1u];
                    sum[2u * i] += (l * cd_gain[0][0] + r * cd_gain[1][0]) >> 15;
                    sum[2u * i + 1u] += (l * cd_gain[0][1] + r * cd_gain[1][1]) >> 15;
                }
        }
        if (preclip) preclip(sum, count, preclip_user);
        if (finish_mix) finish_mix(sum, count, NULL);
        for (unsigned i = 0; i < 2u * count; i++) out[i] = (int16_t)clamp16(sum[i]);
        sink(out, count, sink_user);
        rendered += count;
    }
}
