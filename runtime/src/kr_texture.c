/* Dreamcast texture point reads. See System Architecture secs. 3.6.2-4
 * and 3.7.9.2-3. Integer coordinates address the largest level directly.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_texture.h"

uint32_t kr_vram64_to_32(uint32_t off);

/* Interleave from the V bit up. Once the shorter coordinate is exhausted,
 * the remaining bits of the longer coordinate stay in their original order. */
static unsigned twiddle(unsigned x, unsigned y, unsigned w, unsigned h) {
    unsigned result = 0, bit = 1;
    while (w > 1 || h > 1) {
        if (h > 1) {
            if (y & 1u) result |= bit;
            y >>= 1;
            h >>= 1;
            bit <<= 1;
        }
        if (w > 1) {
            if (x & 1u) result |= bit;
            x >>= 1;
            w >>= 1;
            bit <<= 1;
        }
    }
    return result;
}

/* Use texture-bus offsets until the last step. The bank conversion alone
 * would alias an invalid high address into the first 8 MiB. */
static int read_byte(const kr_texture_source *s, unsigned offset, unsigned *value) {
    if (offset >= 0x800000u) return 0;
    uint32_t pos = kr_vram64_to_32(offset);
    if (pos >= s->vram_size) return 0;
    *value = s->vram[pos];
    return 1;
}

static unsigned clamp_yuv(int value) {
    /* Units of 1/32. Discard any fractional part after clipping. */
    if (value < 0) return 0;
    if (value >= 255 * 32) return 255;
    return (unsigned)value / 32;
}

/* A horizontal pair shares U and V. Its two luma bytes occupy separate
 * 16-bit words. U0 is address bit 1 for twiddled texels, bit 0 for linear. */
static int yuv_pair(const kr_texture_source *s, unsigned base, unsigned index,
                    int linear, uint32_t *argb) {
    unsigned step = linear ? 1u : 2u;
    unsigned first = base + (index & ~step) * 2u;
    unsigned second = first + step * 2u;
    unsigned u, v, y0, y1;
    if (!read_byte(s, first, &u) || !read_byte(s, first + 1, &y0) ||
        !read_byte(s, second, &v) || !read_byte(s, second + 1, &y1)) return 0;
    int du = (int)u - 128, dv = (int)v - 128;
    int y = (int)((index & step) ? y1 : y0) * 32;
    unsigned r = clamp_yuv(y + 44 * dv);
    unsigned g = clamp_yuv(y - 11 * du - 22 * dv);
    unsigned b = clamp_yuv(y + 55 * du);
    *argb = 0xFF000000u | (r << 16) | (g << 8) | b;
    return 1;
}

static unsigned channel(unsigned value, unsigned bits, int linear) {
    value &= (1u << bits) - 1u;
    return (value << (8 - bits)) | (linear ? 0 : value >> (2 * bits - 8));
}

static uint32_t unpack(uint32_t value, unsigned format, int linear) {
    if (format == 3) return value;  /* ARGB8888 palette */
    unsigned a, r, g, b;
    if (format == 2) {
        a = channel(value >> 12, 4, linear);
        r = channel(value >> 8, 4, linear);
        g = channel(value >> 4, 4, linear);
        b = channel(value, 4, linear);
    } else {
        unsigned green = format == 1 ? 6 : 5;
        a = format == 1 || (value & 0x8000u) ? 255u : 0;
        r = channel(value >> (5 + green), 5, linear);
        g = channel(value >> 5, green, linear);
        b = channel(value, 5, linear);
    }
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static int linear_layout(uint32_t tcw, unsigned format) {
    return format != 5 && format != 6 && (tcw & (1u << 26));
}

int kr_texture_extent(uint32_t tsp, uint32_t tcw, uint32_t text_control,
                      unsigned *width, unsigned *height) {
    if (!width || !height) return 0;
    unsigned format = (tcw >> 27) & 7u;
    if (format == 4) return 0;  /* Bump map */
    int palette = format == 5 || format == 6;
    int compressed = (tcw >> 30) & 1u;
    /* TEXT_CONTROL, System Architecture p. 357. The runtime maps
     * default banks only and reads little-endian VQ indices and codewords. */
    if (text_control & (31u << 8)) return 0;
    if (compressed && (text_control & (3u << 16))) return 0;
    int linear = linear_layout(tcw, format);
    int mip = !linear && (tcw & (1u << 31));
    unsigned w = 8u << ((tsp >> 3) & 7u);
    unsigned h = mip ? w : 8u << (tsp & 7u);
    if (linear && (tcw & (1u << 25))) {
        unsigned stride = (text_control & 31u) * 32u;
        if (!stride || stride >= w) return 0;
        w = stride;
    }
    if (compressed && (linear || palette || format == 3 || w != h)) return 0;
    *width = w;
    *height = h;
    return 1;
}

int kr_texture_argb(const kr_texture_source *s, uint32_t tsp, uint32_t tcw,
                    unsigned u, unsigned v, uint32_t *argb) {
    unsigned w, h;
    if (!s || !s->vram || !argb || !kr_texture_extent(tsp, tcw, s->text_control, &w, &h)) return 0;
    if (u >= w || v >= h) return 0;
    unsigned base = (tcw & 0x1FFFFFu) << 3;
    unsigned format = (tcw >> 27) & 7u;
    int linear = linear_layout(tcw, format);
    int mip = !linear && (tcw & (1u << 31));
    int compressed = (tcw >> 30) & 1u;

    /* At most 1024 x 1024 texels. For a mipmapped square, sum the
     * smaller levels and their initial padding in the layout's units
     * (System Architecture p. 148). All offsets fit in 32 bits. */
    if (compressed) {
        unsigned index = twiddle(u >> 1, v >> 1, w >> 1, h >> 1);
        unsigned start = mip ? (w * w + 8u) / 12u : 0;
        unsigned code;
        if (!read_byte(s, base + 2048u + start + index, &code)) return 0;
        base += code * 8u + (u & 1u) * 4u + (v & 1u) * 2u;
    } else {
        unsigned index = linear ? v * w + u : twiddle(u, v, w, h);
        if (mip) index += (w * w + 8u) / 3u;
        if (format == 3) return yuv_pair(s, base, index, linear, argb);
        if (format == 5 || format == 6) {
            unsigned packed;
            int four = format == 5;
            if (!s->palette || !read_byte(s, base + (four ? index >> 1 : index), &packed)) return 0;
            unsigned entry = four ? (((tcw >> 21) & 63u) << 4) | ((packed >> (4 * (index & 1u))) & 15u)
                                  : (((tcw >> 25) & 3u) << 8) | packed;
            if (entry >= s->palette_entries) return 0;
            *argb = unpack(s->palette[entry], s->pal_ram_ctrl & 3u, 0);
            return 1;
        }
        base += 2u * index;
    }
    unsigned lo, hi;
    if (!read_byte(s, base, &lo) || !read_byte(s, base + 1, &hi)) return 0;
    *argb = unpack(lo | (hi << 8), format, linear);
    return 1;
}
