/* Optional local sound enhancement, included by kr_mixer.c after fetch().
 * No reads from the disc and no secondary clock for the game. The only data
 * looked up ahead of a voice come from a private copy of its decoder.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_MIXER_HD_H
#define KR_MIXER_HD_H

#include <math.h>

#define HD_BITS 10u
#define HD_PHASES (1u << HD_BITS)
#define HD_HALF 12u                     /* 24 source samples per voice */
#define HD_HIGH 6u                      /* half-width in source samples */
#define HD_OUT 32u                      /* 64 taps on the complete stereo mix */
#define HD_AHEAD 48u                    /* 1 ms at the sink */
#define HD_ONE 1048576                  /* Q20 */
#define HD_PEAK 29204                   /* -1 dBFS sample headroom */

/* Fraction of Nyquist in 160ths. Interpolate between adjacent filters
 * as pitch moves, so crossing a bank boundary never switches EQ suddenly. */
static const unsigned hd_cutoffs[] = {160, 144, 128, 112, 96, 80, 64, 48, 40, 32, 24, 16, 10, 5};
#define HD_BANKS (sizeof hd_cutoffs / sizeof hd_cutoffs[0])
static int32_t hd_voice_fir[HD_BANKS][HD_PHASES][2 * HD_HALF];
static int32_t hd_soft_fir[HD_PHASES][2 * HD_HALF];
static int32_t hd_bright_fir[HD_PHASES][4 * HD_HIGH];
static int32_t hd_bus_fir[160][2 * HD_OUT];
static int hd_enabled;

typedef struct {
    int32_t past[HD_HALF - 1u];        /* in playing order, including across a wrap */
    unsigned age;
} hd_history;

static struct {
    hd_history voice[KR_MIXER_VOICES];
    int32_t stereo[2 * HD_OUT][2];
    unsigned phase, filled;
    int32_t delay[HD_AHEAD][2], limit[HD_AHEAD], gain;
    unsigned head, queued;
} hd;

/* A Blackman-windowed sinc. All filters are prepared once outside the game.
 * Correct the rounded centre tap so DC gain is exact at every fraction. */
static double hd_kernel(double x, double cutoff, double radius) {
    const double pi = 3.14159265358979323846;
    if (x == 0) return cutoff;
    if (fabs(x) >= radius) return 0;
    double a = pi * x / radius;
    return sin(pi * x * cutoff) / (pi * x) * (.42 + .5 * cos(a) + .08 * cos(2 * a));
}

static void hd_fir(int32_t *coeff, unsigned half, double phase, double cutoff) {
    double taps[2 * HD_OUT], dc = 0;
    for (unsigned k = 0; k < 2 * half; k++) {
        double x = (double)k - half + 1 - phase;
        taps[k] = hd_kernel(x, cutoff, half);
        dc += taps[k];
    }
    int32_t sum = 0;
    for (unsigned k = 0; k < 2 * half; k++) {
        coeff[k] = (int32_t)lround(HD_ONE * taps[k] / dc);
        sum += coeff[k];
    }
    coeff[half - 1u + (phase >= .5)] += HD_ONE - sum;
}

static void hd_tables(void) {
    static int ready;
    if (ready) return;
    for (unsigned p = 0; p < HD_PHASES; p++) {
        double t = (double)p / HD_PHASES;
        for (unsigned b = 0; b < HD_BANKS; b++)
            hd_fir(hd_voice_fir[b][p], HD_HALF, t, hd_cutoffs[b] / 160.);
        /* A straight sinc can bring out too much hiss on very low-rate
         * effects compared to linear interpolation. Taper just the top
         * with a symmetric fourth difference, 1 - 5/16 sin^4(pi f/Fs).
         * Fold it into the filter so there is no delay or gain pumping. */
        int32_t sum = 0;
        int32_t a[2 * HD_HALF + 4] = {0};
        memcpy(a + 2, hd_voice_fir[0][p], sizeof hd_voice_fir[0][p]);
        for (unsigned k = 0; k < 2 * HD_HALF; k++) {
            int32_t diff = a[k] - 4*a[k+1] + 6*a[k+2] - 4*a[k+3] + a[k+4];
            hd_soft_fir[p][k] = a[k+2] - 5*diff/256;
            sum += hd_soft_fir[p][k];
        }
        hd_soft_fir[p][HD_HALF - 1u + (t >= .5)] += HD_ONE - sum;
        /* Rectifying a high-passed signal at twice its source rate gives
         * harmonics. Keep only a quiet band ABOVE the original Nyquist,
         * leaving the body of the recording alone. No model or EQ on CD. */
        sum = 0;
        for (unsigned k = 0; k < 4 * HD_HIGH; k++) {
            double x = (double)k - 2 * HD_HIGH + 1 - 2 * t;
            double band = hd_kernel(x, .88, 2 * HD_HIGH) - hd_kernel(x, .60, 2 * HD_HIGH);
            hd_bright_fir[p][k] = (int32_t)lround(.10 * HD_ONE * band);
            sum += hd_bright_fir[p][k];
        }
        hd_bright_fir[p][2 * HD_HIGH] -= sum;
    }
    for (unsigned p = 0; p < 160; p++) hd_fir(hd_bus_fir[p], HD_OUT, (double)p / 160, 1);
    ready = 1;
}

/* Keep the actual filter history for rollback. Quick states store only the
 * original voices. On an ordinary load, discard sound from the old timeline
 * and start the filters on the restored clock. Either setting loads either file. */
static size_t hd_size(void *user) { (void)user; return sizeof hd; }
static void hd_save(void *user, uint8_t *out) { (void)user; memcpy(out, &hd, sizeof hd); }
static int hd_load(void *user, const uint8_t *in, size_t n, int apply) {
    (void)user;
    if (in && n != sizeof hd) return 0;
    if (apply) {
        if (in) memcpy(&hd, in, sizeof hd);
        else memset(&hd, 0, sizeof hd);
    }
    return 1;
}

static void hd_reset(void) {
    static const kr_state_code code = {hd_size, hd_save, hd_load, NULL};
    if (!hd_enabled) return;
    hd_tables();
    memset(&hd, 0, sizeof hd);
    kr_state_part("mixer-hd", &code, KR_STATE_HOST | KR_STATE_REWIND_ONLY);
}

void kr_mixer_set_hd(int enabled) { hd_enabled = enabled != 0; }
unsigned kr_mixer_output_rate(void) { return hd_enabled ? KR_MIXER_HD_RATE : KR_MIXER_RATE; }

typedef struct {
    voice look;
    hd_history *history;
    unsigned bank, blend, soften, extend;
    int32_t x[2 * HD_HALF], high[4 * HD_HIGH];
} hd_window;

static int32_t hd_abs(int32_t v) { return v < 0 ? -v : v; }

/* Values at half-sample steps, from a cubic through the four nearest
 * samples. This is used only by the added band, never by the base audio. */
static int32_t hd_mid(const int32_t *s) {
    return (9 * (s[0] + s[1]) - s[-1] - s[2]) / 16;
}

static void hd_harmonics(hd_window *w) {
    for (unsigned k = 0; k < 2 * HD_HIGH; k++) {
        const int32_t *s = &w->x[HD_HALF - HD_HIGH + k];
        w->high[2*k] = hd_abs(2 * hd_mid(s - 1) - hd_mid(s - 2) - hd_mid(s)) / 2;
        w->high[2*k+1] = hd_abs(2 * s[0] - s[-1] - s[1]) / 2;
    }
}

/* Rebuild the forward half at each render call. A streaming buffer may
 * have been filled since the last call. Never advance the live decoder,
 * its loop predictor, or the reported end position speculatively. */
static void hd_begin(hd_window *w, const voice *v) {
    w->history = &hd.voice[v - voices];
    w->look = *v;
    w->bank = 0;
    w->blend = 0;
    /* Full taper up to 11.025 kHz. No taper from 22.05 kHz up. */
    w->soften = v->live.step <= PHASE_ONE / 4u ? 1024u :
        v->live.step >= PHASE_ONE / 2u ? 0 : (PHASE_ONE/2u - v->live.step) * 1024u / (PHASE_ONE/4u);
    if (v->live.step > PHASE_ONE) {
        uint64_t step = v->live.step;
        while (w->bank + 1u < HD_BANKS && hd_cutoffs[w->bank] * step > 160u * PHASE_ONE)
            w->bank++;
        uint64_t lo = hd_cutoffs[w->bank] * step, hi = hd_cutoffs[w->bank - 1u] * step;
        if (lo < 160u * PHASE_ONE)
            w->blend = (unsigned)((160u * PHASE_ONE - lo) * 1024u / (hi - lo));
    }
    /* Fade the added band away between 22.05 and 24.25 kHz. */
    w->extend = v->live.step <= PHASE_ONE / 2u ? 1024u :
        v->live.step >= 11u * PHASE_ONE / 20u ? 0 :
        (11u * PHASE_ONE / 20u - v->live.step) * 1024u / (PHASE_ONE / 20u);
    memcpy(w->x, w->history->past, sizeof w->history->past);
    w->x[HD_HALF - 1u] = v->s0;
    w->x[HD_HALF] = v->s1;
    for (unsigned i = HD_HALF + 1u; i < 2 * HD_HALF; i++) {
        fetch(&w->look);
        w->x[i] = w->look.s1;
    }
    if (w->extend) hd_harmonics(w);
}

static void hd_step(hd_window *w) {
    memmove(w->x, w->x + 1, sizeof w->x - sizeof w->x[0]);
    fetch(&w->look);
    w->x[2 * HD_HALF - 1u] = w->look.s1;
    if (w->extend) hd_harmonics(w);
}

static int32_t hd_round(int64_t value) {
    return (int32_t)((value + (value < 0 ? -HD_ONE / 2 : HD_ONE / 2)) / HD_ONE);
}

static int32_t hd_sample(hd_window *w, const voice *v) {
    /* No anticipation in digital silence or extra bright edge at key-on. */
    if (!v->s0 && !w->x[HD_HALF - 2u] && !w->x[HD_HALF - 3u]) return 0;
    unsigned p = v->phase >> (PHASE_BITS - HD_BITS);
    const int32_t *coeff = w->soften == 1024u ? hd_soft_fir[p] : hd_voice_fir[w->bank][p];
    int64_t base = 0;
    for (unsigned k = 0; k < 2 * HD_HALF; k++) base += (int64_t)w->x[k] * coeff[k];
    if (w->blend || (w->soften && w->soften < 1024u)) {
        const int32_t *other_fir = w->blend ? hd_voice_fir[w->bank - 1u][p] : hd_soft_fir[p];
        int64_t other = 0;
        for (unsigned k = 0; k < 2 * HD_HALF; k++) other += (int64_t)w->x[k] * other_fir[k];
        base += (other - base) * (w->blend ? w->blend : w->soften) / 1024;
    }
    if (w->history->age < 48u) w->history->age++;
    if (w->extend) {
        int64_t high = 0;
        for (unsigned k = 0; k < 4 * HD_HIGH; k++) high += (int64_t)w->high[k] * hd_bright_fir[p][k];
        base += high * w->extend * w->history->age / (1024 * 48);
    }
    return hd_round(base);
}

/* Reduce both sides together if an upcoming sample would overload.
 * The gain falls over the preceding millisecond and recovers over tens
 * of milliseconds. Otherwise this stage is exactly unity. */
static void hd_guard(int32_t l, int32_t r, int16_t *out, unsigned *n) {
    int32_t a = hd_abs(l), b = hd_abs(r), peak = a > b ? a : b;
    int32_t gain = peak <= HD_PEAK ? HD_ONE : (int32_t)((int64_t)HD_PEAK * HD_ONE / peak);
    if (gain < HD_ONE) {
        for (unsigned i = 1; i < HD_AHEAD; i++) {
            unsigned j = (hd.head + HD_AHEAD - i) % HD_AHEAD;
            int32_t before = gain + (HD_ONE - gain) * (int32_t)i / (int32_t)HD_AHEAD;
            if (before < hd.limit[j]) hd.limit[j] = before;
        }
    }
    if (hd.queued == HD_AHEAD) {
        hd.gain += (HD_ONE - hd.gain + 959) / 960;
        if (hd.gain > hd.limit[hd.head]) hd.gain = hd.limit[hd.head];
        for (unsigned c = 0; c < 2; c++)
            out[2 * *n + c] = (int16_t)hd_round((int64_t)hd.delay[hd.head][c] * hd.gain);
        (*n)++;
    } else hd.queued++;
    hd.delay[hd.head][0] = l;
    hd.delay[hd.head][1] = r;
    hd.limit[hd.head] = gain;
    hd.head = (hd.head + 1u) % HD_AHEAD;
}

/* Exact rational 160/147 conversion of the unclipped bus. Each input
 * position supplies either one or two output positions, independent of
 * how the game split the mix up. 32 input and 48 output frames of delay. */
static void hd_push(int32_t l, int32_t r, int16_t *out, unsigned *n) {
    if (!hd.filled) {
        hd.phase = (147u - (unsigned)(rendered % 147u) * 160u % 147u) % 147u;
        hd.gain = HD_ONE;
    }
    memmove(hd.stereo, hd.stereo + 1, sizeof hd.stereo - sizeof hd.stereo[0]);
    hd.stereo[2 * HD_OUT - 1u][0] = l;
    hd.stereo[2 * HD_OUT - 1u][1] = r;
    if (hd.filled < HD_OUT) { hd.filled++; return; }
    while (hd.phase < 160u) {
        int32_t y[2] = {0, 0};
        for (unsigned c = 0; c < 2; c++) {
            if (!(hd.stereo[HD_OUT - 3u][c] | hd.stereo[HD_OUT - 2u][c] | hd.stereo[HD_OUT - 1u][c])) continue;
            int64_t z = 0;
            for (unsigned k = 0; k < 2 * HD_OUT; k++) z += (int64_t)hd.stereo[k][c] * hd_bus_fir[hd.phase][k];
            /* Even a preclip callback that supplies INT32_MIN must be safe. */
            const int64_t bound = (int64_t)INT32_MAX * HD_ONE;
            y[c] = hd_round(z < -bound ? -bound : z > bound ? bound : z);
        }
        hd_guard(y[0], y[1], out, n);
        hd.phase += 147u;
    }
    hd.phase -= 160u;
}

static void hd_output(const int32_t *sum, unsigned count) {
    int16_t out[2 * ((CHUNK * 160u + 146u) / 147u)];
    unsigned n = 0;
    for (unsigned i = 0; i < count; i++) hd_push(sum[2*i], sum[2*i+1], out, &n);
    if (n) sink(out, n, sink_user);
}

void kr_mixer_finish(void) {
    if (!hd_enabled || !sink || !hd.filled) return;
    int16_t out[2 * (2 * HD_OUT + HD_AHEAD)];
    unsigned n = 0;
    for (unsigned i = 0; i < HD_OUT; i++) hd_push(0, 0, out, &n);
    for (unsigned i = 0; i < HD_AHEAD; i++) hd_guard(0, 0, out, &n);
    if (n) sink(out, n, sink_user);
    memset(&hd, 0, sizeof hd);
}
#endif
