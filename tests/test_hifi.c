/* Optional sound processing, tested with generated signals only.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_hifi.h"
#include "kr/kr.h"
#include <SDL3/SDL.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int16_t saved[96000 * 2];
static unsigned offset;

static void receive(const int16_t *pcm, unsigned n, void *unused) {
    (void)unused;
    assert(offset + n <= 96000);
    memcpy(saved + 2*offset, pcm, n*2*sizeof *pcm);
    offset += n;
}

/* Compare frame sizes independent of chunking, stereo channel alignment,
 * the phase at 1 kHz, the output length and silence after a seek. */
static void stream_test(void) {
    static int16_t input[44100 * 2], copy[48000 * 2];
    const double tau = 6.283185307179586;
    for (unsigned i = 0; i < 44100; ++i) {
        input[2*i] = (int16_t)lround(12000*sin(i*tau*1000/44100));
        input[2*i+1] = (int16_t)-input[2*i];
    }
    kr_hifi_clear();
    offset = 0;
    for (unsigned i = 0; i < 60; ++i) {
        kr_hifi_output(input + 2*i*735, 735, receive, NULL);
        assert(offset == (i+1)*800);
    }
    for (unsigned i = 170; i < offset-1; ++i) {
        double expected = 12000*sin(tau*1000*(i/48000.0-64.0/44100));
        assert(abs(saved[i*2] + saved[i*2+1]) <= 1);
        assert(fabs(saved[i*2] - expected) <= 2);
    }
    memcpy(copy, saved, sizeof copy);
    kr_hifi_clear();
    offset = 0;
    for (unsigned i = 0; i < 44100; ++i) kr_hifi_output(input + 2*i, 1, receive, NULL);
    assert(offset == 48000 && !memcmp(copy, saved, sizeof copy));
    /* SRC can create a second intersample peak, including on a stereo
     * movie that never visited the voice mixer. Preserve the 2:1 pan. */
    for (unsigned i = 0; i < 735; ++i) {
        input[2*i] = i & 2u ? -30000 : 30000;
        input[2*i + 1] = input[2*i] / 2;
    }
    kr_hifi_clear();
    offset = 0;
    kr_hifi_output(input, 735, receive, NULL);
    int maximum = 0;
    for (unsigned i = 0; i < offset; ++i) {
        assert(abs(saved[2*i] - 2 * saved[2*i + 1]) <= 1);
        if (abs(saved[2*i]) > maximum) maximum = abs(saved[2*i]);
    }
    assert(maximum > 32600 && maximum < 32767);
    kr_hifi_clear();
    offset = 0;
    memset(input, 0, sizeof input);
    kr_hifi_output(input, 735, receive, NULL);
    for (unsigned i = 0; i < offset*2; ++i) assert(saved[i] == 0);
}

static void reconstruction(void) {
    int16_t voice[1000];
    const double tau = 6.283185307179586;
    for (int i = 0; i < 1000; i++) voice[i] = (int16_t)lround(12000*sin(i*tau*0.36));
    const int32_t *wave = kr_mixer_detail_pcm(voice, 1000);
    assert(wave && wave == kr_mixer_detail_pcm(voice, 1000));
    for (unsigned i = 0; i < 1000; i++) assert(wave[4*i] == voice[i]);
    double normal = 0.0, error = 0.0;
    for (unsigned i = 128; i < 3872; ++i) {
        double ref = 12000*sin(i*tau*0.09);
        double linear = voice[i/4] + (voice[i/4+1]-voice[i/4])*(0.25*(i%4));
        normal += (ref-linear)*(ref-linear);
        error += (ref-wave[i])*(ref-wave[i]);
    }
    assert(error < normal / 10000.0);
    printf("Quarter-rate interpolation test, error energy reduced by %.1f dB\n", 10*log10(normal/error));
    for (unsigned i = 0; i < 270; ++i) {
        voice[0] = (int16_t)i;
        assert(kr_mixer_detail_pcm(voice, 1000)[0] == (int16_t)i);
    }
    /* A sine with its peaks halfway between the source samples. Those
     * peaks belong in the mix even if louder than a 16-bit sample. */
    for (unsigned i = 0; i < 1000; ++i) voice[i] = i & 2u ? -30000 : 30000;
    wave = kr_mixer_detail_pcm(voice, 1000);
    assert(wave && abs(wave[514] - 42426) < 4 && abs(wave[522] + 42426) < 4);
    assert(!kr_mixer_detail_pcm(voice, 0));
    assert(!kr_mixer_detail_pcm(NULL, 5));
}

static void compressed(void) {
    uint8_t data[] = {0x71,0xF0,0xC3,0x36,0x6A,0x87,0x81};
    int16_t pcm[sizeof data*2];
    for (unsigned pass = 0; pass < 3; ++pass) {
        offset = 0;
        if (pass == 1) data[2] ^= 7; /* same location, new content */
        if (pass == 2) kr_hifi_stop();
        kr_mixer_decode_adpcm(data, 2*sizeof data, pcm);
        kr_mixer_reset(data, sizeof data);
        kr_mixer_set_sink(receive, NULL);
        kr_mixer_open(0, 0, sizeof data, KR_MIXER_ADPCM, 14u<<11);
        kr_mixer_pan(0, 0x1f); /* left */
        kr_mixer_key_on(0, 0);
        kr_mixer_render(sizeof data * 8-1);
        assert(kr_mixer_playing(0));
        kr_mixer_render(sizeof data * 8);
        assert(!kr_mixer_playing(0) && offset == 8*sizeof data);
        for (unsigned i = 0; i < 2*sizeof data; ++i) {
            assert(saved[8*i] == pcm[i] && saved[8*i+1] == 0);
            if (pass == 2) {
                int next = i+1 < 2*sizeof data ? pcm[i+1] : 0;
                assert(saved[8*i+4] == pcm[i] + ((next-pcm[i]) >> 1));
            }
        }
    }
    assert(!kr_mixer_detail_pcm(pcm, 2*sizeof data));
    kr_mixer_set_sink(NULL, NULL);
}

/* A pitched loop ending before the end of the bank. The last fractional
 * sample must interpolate toward the loop start, never the following clip.
 * Deliberately split the render halfway through that transition. */
static const int32_t *loop_wave(const void *data, unsigned samples, unsigned format) {
    static const int32_t test[32] = {
        0,5,10,15, 100,105,110,115, 200,205,210,215, 300,305,310,315,
        400,405,410,415, 500,505,510,515, 20000,20000,20000,20000, 30000,30000,30000,30000
    };
    assert(data && samples == 8 && format == KR_MIXER_ADPCM);
    return test;
}

static void loop_test(void) {
    const uint8_t data[4] = {0};
    offset = 0;
    kr_mixer_set_detail(loop_wave, NULL);
    kr_mixer_reset(data, sizeof data);
    kr_mixer_set_sink(receive, NULL);
    kr_mixer_open(0, 0, sizeof data, KR_MIXER_ADPCM, 14u << 11);
    kr_mixer_loop_points(0, 2, 6);
    kr_mixer_pan(0, 0x1f);
    kr_mixer_key_on(0, 1);
    kr_mixer_render(22);
    kr_mixer_render(41);
    assert(offset == 41 && kr_mixer_playing(0) && kr_mixer_position(0) == 2);
    assert(saved[2] == 5 && saved[18] == 205);
    assert(saved[40] == 500 && saved[42] == 425 && saved[44] == 350 && saved[46] == 275);
    assert(saved[48] == 200 && !memcmp(saved + 16, saved + 48, 32 * sizeof *saved));
    kr_mixer_set_sink(NULL, NULL);
    kr_mixer_set_detail(NULL, NULL);
}

static const int32_t *loud(const void *data, unsigned samples, unsigned format) {
    static const int32_t test[8] = {95000, 0, 0, 0, -95000, 0, 0, 0};
    assert(data && samples == 2 && format == KR_MIXER_ADPCM);
    return test;
}

/* A channel can still be fading when its sample bank is reused. Closing it
 * must preserve the remaining sound, including across renderer blocks. */
static void released_bank(void) {
    uint8_t bank[128];
    int16_t reference[2 * 214];
    for (unsigned hd = 0; hd < 2; ++hd) {
        if (hd) kr_hifi_start(NULL);
        else kr_hifi_stop();
        for (unsigned swap = 0; swap < 2; ++swap) {
            for (size_t i = 0; i < sizeof bank; i++) bank[i] = (uint8_t)(0x14 + i * 39);
            offset = 0;
            kr_mixer_reset(bank, sizeof bank);
            kr_mixer_set_sink(receive, NULL);
            kr_mixer_open(3, 0, sizeof bank, KR_MIXER_ADPCM, 14u << 11);
            kr_mixer_key_on(3, 0);
            kr_mixer_render(55);
            kr_mixer_key_off(3);
            if (swap) {
                kr_mixer_close(3);
                memset(bank, 0x77, sizeof bank);
            }
            kr_mixer_render(80);
            if (swap) kr_mixer_close(3);
            kr_mixer_render(213);
            assert(kr_mixer_playing(3));
            kr_mixer_render(214);
            assert(offset == 214 && !kr_mixer_playing(3));
            if (swap) assert(!memcmp(saved, reference, sizeof reference));
            else memcpy(reference, saved, sizeof reference);
        }
    }
    kr_mixer_set_sink(NULL, NULL);
    kr_hifi_stop();
}

static void headroom(void) {
    const uint8_t data[] = {0};
    kr_mixer_set_detail(loud, NULL);
    for (unsigned pass = 0; pass < 2; ++pass) {
        offset = 0;
        kr_mixer_reset(data, sizeof data);
        kr_mixer_set_sink(receive, NULL);
        kr_mixer_open(0, 0, 1, KR_MIXER_ADPCM, 0);
        kr_mixer_send(0, pass ? 11 : 15);
        kr_mixer_key_on(0, 0);
        kr_mixer_render(2);
        assert(offset == 2);
        assert(saved[0] == (pass ? (95000 * 8231 >> 15) : 32767));
        assert(saved[2] == (pass ? (-95000 * 8231 >> 15) : -32768));
    }
    kr_mixer_set_sink(NULL, NULL);
    kr_mixer_set_detail(NULL, NULL);
}

static void local_file(const char *dir) {
    int16_t recording[735] = {0};
    uint8_t wav[44 + 3200*2] = {
        'R','I','F','F',36,25,0,0,'W','A','V','E','f','m','t',' ',
        16,0,0,0,1,0,1,0,0x80,0xbb,0,0,0,0x77,1,0,
        2,0,16,0,'d','a','t','a',0,25,0,0
    };
    for (size_t i = 45; i < sizeof wav; i += 2) wav[i] = 32;
    uint8_t digest[32];
    char id[65], *path;
    kr_sha256(recording, sizeof recording, digest);
    for (unsigned i = 0; i < 32; ++i) snprintf(id + 2*i, 3, "%02x", (unsigned)digest[i]);
    assert(SDL_asprintf(&path, "%s/%s.wav", dir, id) > 0);
    SDL_PathInfo info;
    assert(!SDL_GetPathInfo(path, &info));
    assert(SDL_SaveFile(path, wav, sizeof wav));
    kr_hifi_start(dir);
    assert(kr_mixer_detail_pcm(recording, 735)[1234] == 8192);
    recording[2] = 200;
    assert(kr_mixer_detail_pcm(recording, 735)[8] == 200);
    recording[2] = 0;
    for (int i = 0; i < 3; ++i) {
        wav[22] = i == 0 ? 2 : 1;
        wav[24] = i == 1 ? 0 : 0x80;
        assert(SDL_SaveFile(path, wav, i == 2 ? 48 : sizeof wav));
        kr_hifi_start(dir);
        assert(kr_mixer_detail_pcm(recording, 735)[1234] == 0);
    }
    assert(SDL_RemovePath(path));
    SDL_free(path);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    kr_hifi_start(NULL);
    stream_test();
    reconstruction();
    compressed();
    loop_test();
    released_bank();
    headroom();
    local_file(argv[1]);
    kr_hifi_stop();
    puts("HD audio tests passed");
    return 0;
}
