/* The presentation clock must not advance a voice, a CD or a saved game.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_mixer.h"
#include "kr/kr_state.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t memory[8192];
static int16_t out[2 * 8192], copy[2 * 8192];
static unsigned frames, asked;

static unsigned count(unsigned n) { return (n * 160u + 146u) / 147u; }

static void sink(const int16_t *data, unsigned n, void *user) {
    assert(user == memory && n && frames + n <= 8192);
    memcpy(out + 2 * frames, data, n * 2 * sizeof *data);
    frames += n;
}

static void start(int hd) {
    frames = asked = 0;
    memset(memory, 0, sizeof memory);
    kr_mixer_set_hd(hd);
    kr_mixer_reset(memory, sizeof memory);
    kr_mixer_set_sink(sink, memory);
    kr_mixer_cd(NULL, NULL);
    kr_mixer_set_ramp(0);
    assert(kr_mixer_output_rate() == (hd ? 48000u : 44100u));
}

static void pcm(unsigned i, int s) {
    memory[2*i] = (uint8_t)s;
    memory[2*i+1] = (uint8_t)(s >> 8);
}

static void drain(void) {
    /* Both shorter than the lookahead and either side of a clock boundary. */
    for (unsigned n = 0; n <= 301; n++) {
        start(1);
        pcm(n ? n-1 : 0, 9000);
        kr_mixer_open(0, 0, 604, KR_MIXER_PCM16, 0);
        kr_mixer_key_on(0, 0);
        kr_mixer_render(n);
        kr_mixer_finish();
        kr_mixer_finish();
        assert(frames == count(n));
        unsigned heard = 0;
        for (unsigned i = 0; i < frames; i++) {
            assert(out[2*i] == out[2*i+1]);
            if (i < count(n-1)) assert(!out[2*i]);
            if (out[2*i]) heard++;
        }
        assert(!n || heard);
    }
}

static void loop(unsigned fmt) {
    start(1);
    for (unsigned i = 0; i < 31; i++) memory[i] = (uint8_t)(25 + 41*i);
    kr_mixer_open(5, 0, 31, fmt, (14u << 11) | 313u);
    kr_mixer_loop_points(5, 3, 27);
    kr_mixer_pan(5, 0x1f);
    kr_mixer_key_on(5, 1);
}

static void blocks(void) {
    for (unsigned fmt = KR_MIXER_PCM8; fmt <= KR_MIXER_ADPCM_STREAM; fmt++) {
        unsigned pos = 0;
        for (unsigned stride = 1; stride <= 1500; stride *= 37) {
            loop(fmt);
            for (unsigned i = 0; i < 3721; i += stride) kr_mixer_render(i);
            kr_mixer_render(3721);
            kr_mixer_pitch(5, 0, 71);
            kr_mixer_render(4053);
            kr_mixer_pitch(5, 2, 0);
            kr_mixer_render(4115);
            kr_mixer_finish();
            assert(kr_mixer_playing(5) && frames == count(4115));
            for (unsigned i = 0; i < frames; i++) assert(!out[2*i+1]);
            if (stride == 1) {
                pos = kr_mixer_position(5);
                memcpy(copy, out, frames * 2 * sizeof *out);
            } else {
                assert(kr_mixer_position(5) == pos);
                assert(!memcmp(copy, out, frames * 2 * sizeof *out));
            }
        }
    }
}

static void tone(void) {
    /* 1 kHz at both input rates. Check gain, pitch, start time, hard right
     * and the exact end tick, independent of the sink's latency. */
    const double tau = 6.283185307179586;
    for (unsigned k = 1; k <= 2; k++) {
        start(1);
        unsigned len = 4410u >> k;
        for (unsigned i = 0; i < len; i++)
            pcm(i, (int)lround(8000 * sin(tau * 1000 * (i << k) / 44100)));
        kr_mixer_open(2, 0, 2 * len, KR_MIXER_PCM16, (16u-k) << 11);
        kr_mixer_pan(2, 15);
        kr_mixer_key_on(2, 0);
        kr_mixer_render((len << k)-1);
        assert(kr_mixer_playing(2) && kr_mixer_position(2) == len-1);
        kr_mixer_render(len << k);
        assert(!kr_mixer_playing(2) && kr_mixer_position(2) == len);
        kr_mixer_finish();
        assert(frames == count(len << k));
        for (unsigned i = 100; i < frames-100; i++) {
            assert(!out[2*i]);
            double ref = 8000 * sin(tau * i / 48);
            assert(fabs(out[2*i+1] - ref) < 25);
        }
    }
}

/* Amplitude of one bin of the last render, on the right. Choose an
 * integer number of cycles well inside each signal. */
static double amplitude(unsigned hz, unsigned length) {
    const double tau = 6.283185307179586;
    double x = 0, y = 0;
    assert(frames > length + 200 && hz * length % 48000u == 0);
    for (unsigned i = 0; i < length; i++) {
        double value = out[2 * (i + 100) + 1], phase = tau * hz * i / 48000;
        x += value * cos(phase);
        y += value * sin(phase);
    }
    return 2 * sqrt(x*x + y*y) / length;
}

static void spectrum(void) {
    const double tau = 6.283185307179586;
    /* The low-rate path should keep the tone, suppress the reflected
     * image at 22,050-7,500 and add a quiet second harmonic instead. */
    start(1);
    for (unsigned i = 0; i < 2205; i++) pcm(i, (int)lround(8000 * sin(tau * i * 7500 / 22050)));
    kr_mixer_open(0, 0, 4410, KR_MIXER_PCM16, 15u << 11);
    kr_mixer_pan(0, 15);
    kr_mixer_key_on(0, 0);
    kr_mixer_render(4410);
    kr_mixer_finish();
    assert(fabs(amplitude(7500, 3840) - 8000) < 80);
    assert(amplitude(14550, 3840) < 32);
    assert(amplitude(15000, 3840) > 40 && amplitude(15000, 3840) < 800);
    /* At double speed the 17 kHz tone would alias to 10.1 kHz. */
    start(1);
    for (unsigned i = 0; i < 3528; i++)
        pcm(i, (int)lround(8000 * (sin(tau*i*17000/44100) + sin(tau*i*1500/44100))));
    kr_mixer_open(0, 0, 7056, KR_MIXER_PCM16, 1u << 11);
    kr_mixer_pan(0, 15);
    kr_mixer_key_on(0, 0);
    kr_mixer_render(1764);
    kr_mixer_finish();
    assert(fabs(amplitude(3000, 1440) - 8000) < 40);
    assert(amplitude(10100, 1440) < 40);
}

static unsigned cd(int16_t *dst, unsigned n, void *user) {
    assert(user == memory);
    asked += n;
    for (unsigned i = 0; i < n; i++) {
        dst[2*i] = 9000;
        dst[2*i+1] = -4500;
    }
    return n;
}

static void overload(int32_t *s, unsigned n, void *user) {
    assert(!user);
    for (unsigned i = 0; i < n; i++) {
        assert(s[2*i] == 9000 && s[2*i+1] == -4500);
        s[2*i] *= 6;
        s[2*i+1] *= 6;
    }
}

static void extreme(int32_t *s, unsigned n, void *user) {
    (void)user;
    for (unsigned i = 0; i < n; i++) {
        s[2*i] = i & 1 ? INT32_MIN : INT32_MAX;
        s[2*i+1] = INT32_MIN;
    }
}

static void whole_bus(void) {
    start(1);
    kr_mixer_cd(cd, memory);
    kr_mixer_cd_send(15, 15);
    kr_mixer_render(1025);
    kr_mixer_set_preclip(overload, NULL);
    kr_mixer_render(2049);
    kr_mixer_set_preclip(extreme, NULL);
    kr_mixer_render(3073);
    kr_mixer_finish();
    assert(asked == 3073 && frames == count(asked));
    for (unsigned i = 0; i < 2*frames; i++) assert(abs(out[i]) <= 29204);
    for (unsigned i = 100; i < 950; i++) assert(out[2*i] == 9000 && out[2*i+1] == -4500);
    for (unsigned i = 1250; i < 2000; i++) {
        assert(out[2*i] > 25000 && abs(out[2*i] + 2*out[2*i+1]) <= 2);
    }
}

static void rewind_audio(void) {
    kr_ctx c = {0};
    c.resume = 1;
    loop(KR_MIXER_ADPCM_STREAM);
    assert(kr_state_ring(3));
    kr_mixer_render(529);
    assert(kr_state_checkpoint(&c, 1));
    uint64_t game = kr_state_hash(&c, KR_STATE_GAME);
    size_t size = kr_state_size();
    uint8_t *file = malloc(size);
    assert(file && kr_state_save(&c, file, size) == size);
    unsigned a = frames;
    kr_mixer_render(2872);
    kr_mixer_finish();
    unsigned b = frames;
    assert(b == count(2872) && kr_state_hash(&c, KR_STATE_GAME) == game);
    memcpy(copy, out, frames * 2 * sizeof *out);
    assert(kr_state_rewind(&c, 1));
    frames = a;
    kr_mixer_render(663);
    kr_mixer_render(2872);
    kr_mixer_finish();
    assert(frames == b && !memcmp(copy, out, frames * 2 * sizeof *out));
    assert(kr_state_ring(0));
    /* Ordinary saves cross both settings. No old samples spill across a load. */
    start(0);
    assert(kr_state_size() == size && kr_state_load(&c, file, size));
    kr_mixer_render(670);
    assert(frames == 141 && kr_mixer_playing(5));
    assert(kr_state_save(&c, file, size) == size);
    start(1);
    kr_mixer_render(141);
    assert(kr_state_load(&c, file, size));
    frames = 0;
    kr_mixer_render(991);
    kr_mixer_finish();
    assert(frames == count(991) - count(670));
    free(file);
}

int main(void) {
    assert(kr_mixer_output_rate() == 44100);
    start(0);
    size_t size = kr_state_size();
    drain();
    assert(size == kr_state_size());
    blocks();
    tone();
    spectrum();
    whole_bus();
    rewind_audio();
    puts("Optional HD mixer tests passed");
    return 0;
}
