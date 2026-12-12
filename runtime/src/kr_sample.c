/* Largest-level sampling and fog for the CPU preview. See System
 * Architecture pp. 113-114, 122-123, 208-211, 347 and 353.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_sample.h"

#include <math.h>

typedef struct {
    unsigned first, next;
    double weight;
} axis;

/* Wrap or reflect each tap separately. The input fits in a few texture
 * widths, including the extra tap at either edge of a mirrored interval. */
static unsigned address(int i, int size, int clamp, int flip) {
    if (clamp) return i < 0 ? 0u : i >= size ? (unsigned)(size - 1) : (unsigned)i;
    int period = flip ? 2 * size : size;
    i %= period;
    if (i < 0) i += period;
    return (unsigned)(i < size ? i : period - 1 - i);
}

static axis taps(double coord, int scale, int size, int clamp, int flip,
                 int half, int bilinear) {
    /* Reduce before scaling or converting to an integer, even for very
     * large finite inputs. Stride affects storage, not the UV scale. */
    if (clamp) coord = coord < 0 ? 0 : coord > 1 ? 1 : coord;
    else if (coord < -2 || coord > 2)
        coord = fmod(coord, (flip ? 2.0 : 1.0) * size / scale);
    /* Combine the offsets first so a tiny negative U stays negative
     * when point sampling with the texture half-offset enabled. */
    double p = coord * scale + ((bilinear ? 0.0 : 0.5) - (half ? 0.5 : 0.0));
    int low = (int)floor(p);
    axis a = {address(low, size, clamp, flip), address(low + 1, size, clamp, flip),
              bilinear ? p - low : 0.0};
    return a;
}

static unsigned component(uint32_t color, unsigned shift) {
    return (color >> shift) & 255u;
}

static double lerp(double a, double b, double t) {
    return a + (b - a) * t;
}

int kr_sample(const kr_sampler *s, uint32_t tsp, uint32_t tcw, double u, double v,
              uint32_t *argb) {
    if (!s || !argb || !isfinite(u) || !isfinite(v)) return 0;
    unsigned w, h;
    if (!kr_texture_extent(tsp, tcw, s->texture.text_control, &w, &h)) return 0;
    int width = 8 << ((tsp >> 3) & 7u);
    unsigned filter = (tsp >> 13) & 3u;
    unsigned fmt = (tcw >> 27) & 7u;
    int mip = (tcw >> 31) && (fmt == 5 || fmt == 6 || !(tcw & (1u << 26)));
    /* For trilinear passes sample only the largest level. */
    int linear = filter == 1 || (filter >= 2 && mip);
    int half = (s->half_offset & 4u) != 0;
    axis x = taps(u, width, (int)w, tsp & (1u << 16), tsp & (1u << 18), half, linear);
    axis y = taps(v, (int)h, (int)h, tsp & (1u << 15), tsp & (1u << 17), half, linear);
    uint32_t a, b, c, d;
    if (!kr_texture_argb(&s->texture, tsp, tcw, x.first, y.first, &a)) return 0;
    if (!linear || (x.weight == 0 && y.weight == 0)) {
        *argb = a;
        return 1;
    }
    b = c = a;
    if (x.weight && !kr_texture_argb(&s->texture, tsp, tcw, x.next, y.first, &b)) return 0;
    if (y.weight && !kr_texture_argb(&s->texture, tsp, tcw, x.first, y.next, &c)) return 0;
    d = c;
    if (x.weight && y.weight && !kr_texture_argb(&s->texture, tsp, tcw, x.next, y.next, &d)) return 0;

    uint32_t out = 0;
    for (unsigned i = 0; i < 32; i += 8) {
        double top = lerp(component(a, i), component(b, i), x.weight);
        double bottom = lerp(component(c, i), component(d, i), x.weight);
        out |= (uint32_t)(lerp(top, bottom, y.weight) + 0.5) << i;
    }
    *argb = out;
    return 1;
}

static unsigned fog_alpha(const kr_sampler *s, double q) {
    int exponent = (int)(s->fog_density & 255u);
    if (exponent >= 128) exponent -= 256;
    double density = ldexp((double)component(s->fog_density, 8), exponent - 7);
    double z = q * density;
    if (!(z > 1)) return component(s->fog_table[0], 8);
    if (z >= 256) return component(s->fog_table[127], 0);

    /* Each power-of-two interval has sixteen bins. High byte is the
     * coefficient at the left end. Low byte supplies the right end. */
    int e;
    double scaled = frexp(z, &e) * 32.0 - 16.0;
    unsigned bin = (unsigned)scaled;
    uint32_t pair = s->fog_table[(unsigned)(e - 1) * 16u + bin];
    return (unsigned)(lerp(component(pair, 8), component(pair, 0), scaled - bin) + 0.5);
}

uint32_t kr_fog(const kr_sampler *s, uint32_t tsp, uint32_t shaded, uint32_t offset, double q) {
    if (tsp & (1u << 21)) {
        uint32_t clamped = 0;
        for (unsigned i = 0; i < 32; i += 8) {
            unsigned value = component(shaded, i);
            unsigned low = component(s->clamp_min, i), high = component(s->clamp_max, i);
            if (value < low) value = low;
            if (value > high) value = high;
            clamped |= value << i;
        }
        shaded = clamped;
    }
    unsigned mode = (tsp >> 22) & 3u;
    if (mode == 2) return shaded;
    unsigned a = mode == 1 ? offset >> 24 : fog_alpha(s, q);
    if (mode == 3) return (a << 24) | (s->fog_ram & 0xFFFFFFu);
    uint32_t rgb = mode == 1 ? s->fog_vert : s->fog_ram;
    uint32_t out = shaded & 0xFF000000u;
    for (unsigned i = 0; i < 24; i += 8) {
        unsigned sum = component(shaded, i) * (255u - a) + component(rgb, i) * a;
        out |= ((sum + 127u) / 255u) << i;
    }
    return out;
}
