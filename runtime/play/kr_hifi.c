/* Desktop audio reconstruction. The game clock and mixer stay at 44,100 Hz.
 * Only the host sees the optional higher-rate output and sample cache.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_hifi.h"
#include "kr/kr.h"

#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    HALF = 32, TAPS = 2 * HALF, PHASES = 256, UP = 160, DOWN = 147,
    OUT_TAPS = 128, OUT_BLOCK = 512, MAX_SAMPLES = 131072,
    MAX_BYTES = 32 * 1024 * 1024, MAX_WAV = 2 * 1024 * 1024, SLOTS = 256
};
static double x4[4][TAPS], from_wav[PHASES + 1][TAPS], output[UP][OUT_TAPS];
static int prepared;
static char *directory;
static unsigned loaded, built;
static struct {
    int16_t frame[OUT_TAPS][2];
    unsigned cursor, phase;
} stream;

/* A normalized, centred Blackman-windowed sinc for one fractional
 * position. The two channels always use the same coefficients. */
static void kernel(double *row, int length, double fraction, double cutoff) {
    const double pi = 3.14159265358979323846;
    double sum = 0;
    for (int i = 0; i < length; ++i) {
        double t = (i + 1 - length/2) - fraction;
        double angle = 2.0 * pi * t / length;
        double window = 0.42 + 0.50 * cos(angle) + 0.08 * cos(2.0 * angle);
        double value = t == 0.0 ? cutoff : sin(pi * cutoff * t) / (pi * t);
        sum += row[i] = value * window;
    }
    for (int i = 0; i < length; ++i) row[i] /= sum;
}

static int16_t quantize(double v) {
    if (v >= 32767.0) return 32767;
    if (v <= -32768.0) return -32768;
    return (int16_t)(v + (v >= 0.0 ? 0.5 : -0.5));
}

/* Keep reconstructed peaks in the wider cache until the game has
 * applied each voice's gain. These normalized 64-tap kernels have an
 * absolute coefficient sum below four, even at half-sample phase. */
static int32_t convolve(const int16_t *in, unsigned frames, unsigned n, const double *row) {
    unsigned start = n < HALF - 1 ? HALF - 1 - n : 0;
    unsigned end = frames - n <= HALF ? frames - n + HALF - 1 : TAPS;
    double v = 0.0;
    _Static_assert(TAPS % 4 == 0, "Four taps per iteration");
    /* Interior samples dominate the cold cache cost. Four independent
     * accumulators let the compiler process consecutive samples together. */
    if (!start && end == TAPS) {
        const int16_t *x = in + (n + 1 - HALF);
        double a = 0.0, b = 0.0, c = 0.0, d = 0.0;
        for (unsigned k = 0; k < TAPS; k += 4) {
            a += x[k] * row[k];
            b += x[k + 1] * row[k + 1];
            c += x[k + 2] * row[k + 2];
            d += x[k + 3] * row[k + 3];
        }
        v = (a + b) + (c + d);
    } else {
        for (unsigned k = start; k < end; k++) v += in[n + k + 1 - HALF] * row[k];
    }
    return (int32_t)(v + (v >= 0.0 ? 0.5 : -0.5));
}

static void reconstruct(const int16_t *pcm, unsigned n, int32_t *wave) {
    for (unsigned i = 0; i < n; i++) {
        wave[4 * i] = pcm[i];
        for (unsigned k = 1; k < 4; k++)
            wave[4 * i + k] = convolve(pcm, n, i, x4[k]);
    }
}

static unsigned le16(const uint8_t *b) { return b[0] | (unsigned)b[1] << 8; }
static uint32_t le32(const uint8_t *b) { return le16(b) | (uint32_t)le16(b + 2) << 16; }

/* Accept only a canonical mono PCM16, 48 kHz RIFF file. Derive pitch
 * and duration from the original sample count, never from the host file.
 * An unmatched recording always has the built-in reconstruction available. */
static int from_pack(const void *data, size_t bytes, unsigned samples, int32_t *wave) {
    if (!directory) return 0;
    uint8_t hash[32];
    char key[65], *path;
    kr_sha256(data, bytes, hash);
    for (unsigned i = 0; i < 32; i++) snprintf(key + 2 * i, 3, "%02x", (unsigned)hash[i]);
    if (SDL_asprintf(&path, "%s/%s.wav", directory, key) < 0) return 0;
    SDL_IOStream *f = SDL_IOFromFile(path, "rb");
    SDL_free(path);
    if (!f) return 0;
    uint8_t h[44];
    Sint64 size = SDL_GetIOSize(f);
    int ok = 0;
    if (size >= 46 && size <= MAX_WAV && !(size & 1) && SDL_ReadIO(f, h, 44) == 44 &&
        !memcmp(h, "RIFF", 4) && le32(h + 4) == size - 8 && !memcmp(h + 8, "WAVEfmt ", 8) &&
        le32(h + 16) == 16 && le16(h + 20) == 1 && le16(h + 22) == 1 &&
        le32(h + 24) == KR_HIFI_RATE && le32(h + 28) == 2 * KR_HIFI_RATE &&
        le16(h + 32) == 2 && le16(h + 34) == 16 && !memcmp(h + 36, "data", 4) &&
        le32(h + 40) == size - 44) {
        unsigned frames = (unsigned)(size - 44) / 2;
        int16_t *pcm = frames >= samples && frames <= samples * 6u ? malloc(2u * frames) : NULL;
        if (pcm && SDL_ReadIO(f, pcm, 2u * frames) == 2u * frames) {
            const uint8_t *src = (const uint8_t *)pcm;
            for (unsigned i = 0; i < frames; ++i) pcm[i] = (int16_t)le16(src + i * 2);
            for (unsigned i = 0, n = 4u * samples; i < n; i++) {
                uint64_t pos = (uint64_t)i * frames;
                unsigned at = (unsigned)(pos / n);
                unsigned phase = (unsigned)(((pos % n) * PHASES + n / 2) / n);
                wave[i] = convolve(pcm, frames, at, from_wav[phase]);
            }
            ok = 1;
        }
        free(pcm);
    }
    SDL_CloseIO(f);
    if (!ok) fprintf(stderr, "sound: invalid HD recording %.16s, using built-in filter\n", key);
    return ok;
}

/* Cache by content rather than a bank address. Only this host cache is
 * evicted. The mixer still holds its own position and original decoder. */
typedef struct {
    unsigned samples, format;
    size_t bytes;
    uint64_t age;
    uint8_t *recording;
    int32_t *wave;
} entry;
static entry cache[SLOTS];
static uint64_t age;
static size_t used;

static void discard(entry *item) {
    used -= item->bytes;
    free(item->wave);
    free(item->recording);
    *item = (entry){0};
}

static entry *oldest(void) {
    entry *candidate = NULL;
    for (unsigned i = 0; i < SLOTS; ++i)
        if (cache[i].wave && (!candidate || candidate->age > cache[i].age)) candidate = &cache[i];
    return candidate;
}

static const int32_t *detail(const void *data, unsigned n, unsigned format) {
    if (!n || n > MAX_SAMPLES || (format != KR_MIXER_PCM16 && format != KR_MIXER_ADPCM)) return NULL;
    size_t len = format == KR_MIXER_PCM16 ? 2u * n : (n + 1u) / 2u;
    entry *item = NULL;
    for (unsigned i = 0; i < SLOTS; i++) {
        entry *e = cache + i;
        if (!e->wave) { if (!item) item = e; continue; }
        if (e->samples == n && e->format == format && !memcmp(e->recording, data, len)) {
            e->age = ++age;
            return e->wave;
        }
    }
    size_t wave_bytes = 4u * n * sizeof *item->wave;
    size_t bytes = len + wave_bytes;
    if (!item) { item = oldest(); discard(item); }
    while (used + bytes > MAX_BYTES) discard(oldest());
    item->recording = malloc(len);
    item->wave = malloc(wave_bytes);
    if (!item->recording || !item->wave) { discard(item); return NULL; }
    item->age = ++age;
    item->samples = n;
    item->format = format;
    used += item->bytes = bytes;
    memcpy(item->recording, data, len);
    if (from_pack(data, len, n, item->wave)) {
        ++loaded;
    } else {
        if (format == KR_MIXER_ADPCM) {
            int16_t *pcm = malloc(2u * n);
            if (!pcm) { discard(item); return NULL; }
            kr_mixer_decode_adpcm(data, n, pcm);
            reconstruct(pcm, n, item->wave);
            free(pcm);
        } else {
            reconstruct(data, n, item->wave);
        }
        ++built;
    }
    return item->wave;
}

/* Give loud coincident voices a soft knee before the mix is narrowed to
 * PCM16. Use one gain for both channels and leave quieter samples alone. */
static double peak_gain(double left, double right, double knee, double room) {
    double peak = fmax(fabs(left), fabs(right));
    if (peak <= knee) return 1.0;
    double over = peak - knee;
    return (knee + over * room / (room + over)) / peak;
}

static void peaks(int32_t *sum, unsigned count, void *user) {
    (void)user;
    for (unsigned i = 0; i < count; ++i, sum += 2) {
        double gain = peak_gain(sum[0], sum[1], 29000, 3300);
        if (gain < 1.0) {
            sum[0] = quantize(sum[0] * gain);
            sum[1] = quantize(sum[1] * gain);
        }
    }
}

void kr_hifi_clear(void) { memset(&stream, 0, sizeof stream); }

void kr_hifi_stop(void) {
    kr_mixer_set_detail(NULL, NULL);
    if (loaded || built)
        fprintf(stderr, "sound: HD recordings loaded %u, built-in reconstructions %u\n", loaded, built);
    loaded = built = 0;
    for (unsigned i = 0; i < SLOTS; ++i) discard(cache + i);
    age = 0;
    SDL_free(directory);
    directory = NULL;
    kr_hifi_clear();
}

void kr_hifi_start(const char *path) {
    kr_hifi_stop();
    if (!prepared) {
        for (int i = 1; i < 4; i++) kernel(x4[i], TAPS, i / 4.0, 1.0);
        for (int i = 0; i <= PHASES; i++) kernel(from_wav[i], TAPS, (double)i / PHASES, 0.88);
        for (int i = 0; i < UP; i++) kernel(output[i], OUT_TAPS, (double)i / UP, 0.95);
        prepared = 1;
    }
    SDL_PathInfo info;
    if (path && SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_DIRECTORY)
        directory = SDL_strdup(path);
    kr_mixer_set_detail(detail, peaks);
    fprintf(stderr, "sound: HD output at 48000 Hz%s\n", directory ? ", checking local sound pack" : ", built-in filter");
}

void kr_hifi_installed(enum kr_hifi_mode mode) {
    if (mode == KR_HIFI_OFF) { kr_hifi_stop(); return; }
    if (mode == KR_HIFI_FILTER) { kr_hifi_start(NULL); return; }
    const char *base = SDL_GetBasePath();
    char *folder = NULL;
    if (base && SDL_asprintf(&folder, "%ssounds-hd", base) < 0) folder = NULL;
    kr_hifi_start(folder);
    SDL_free(folder);
}

/* Rational conversion with 64 input frames of latency. Advance a shared
 * phase by 147/160 for every output frame, including across sink calls.
 * One 735-frame video tick therefore produces exactly 800 stereo frames. */
void kr_hifi_output(const int16_t *frames, unsigned count, kr_mixer_sink sink, void *user) {
    int16_t out[2 * OUT_BLOCK];
    unsigned n = 0;
    while (count--) {
        stream.frame[stream.cursor][0] = *frames++;
        stream.frame[stream.cursor][1] = *frames++;
        stream.cursor = (stream.cursor + 1) % OUT_TAPS;
        while (stream.phase < UP) {
            const double *row = output[stream.phase];
            double l = 0, r = 0;
            for (unsigned k = 0; k < OUT_TAPS; k++) {
                const int16_t *pair = stream.frame[(stream.cursor + k) % OUT_TAPS];
                l += pair[0] * row[k];
                r += pair[1] * row[k];
            }
            /* Sampling between source frames can exceed the original
             * peak. Catch just the last 0.21 dB here, including movies. */
            double gain = peak_gain(l, r, 32000, 720);
            out[2*n] = quantize(l * gain);
            out[2*n + 1] = quantize(r * gain);
            if (++n == OUT_BLOCK) { sink(out, n, user); n = 0; }
            stream.phase += DOWN;
        }
        stream.phase -= UP;
    }
    if (n) sink(out, n, user);
}
