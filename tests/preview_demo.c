/* Afterglow. Original, disc-free scene for tools/preview.py.
 * Feed store queues and MMIO through the same path as a translated program.
 * No pre-rendered pixels, fonts, or input assets.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#ifdef AFTERGLOW_AGAIN
#include "kr/kr_overlay.h"
#include "kr/kr_port.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { WIDTH = 800, HEIGHT = 448, COLS = WIDTH/32, ROWS = HEIGHT/32 };
#define OPAQUE 0x20900000u  /* ONE, ZERO, no fog, use alpha */
#define OVER   0x94900000u  /* SRC_ALPHA, INV_SRC_ALPHA */
#define ADD    0x84900000u  /* SRC_ALPHA, ONE */
#define DEPTH  0xC0000000u  /* GEQUAL */
#define NO_Z   0x04000000u
#define VERTEX 0xE0000000u
#define END    0xF0000000u
#define PI     3.14159265358979323846

static kr_ctx *ctx;
static uint32_t seed = 0x77617665u;
static double depth;

static double random_unit(void) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) / 16777216.0;
}

static uint32_t mix(uint32_t a, uint32_t b, double t) {
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    /* A sine near 0.5 can land on either side of a byte tie in libm. */
    t = floor(t * 65536 + 0.5) / 65536;
    uint32_t out = 0;
    for (unsigned i = 0; i < 32; i += 8) {
        double x = (a >> i) & 255u, y = (b >> i) & 255u;
        out |= (uint32_t)(x + (y - x) * t + 0.5) << i;
    }
    return out;
}

static void block(const uint32_t data[8]) {
    for (unsigned i = 0; i < 8; ++i)
        kr_write32(ctx, 0xE0000000u + i * 4, data[i]);
    kr_pref(ctx, 0xE0000000u);
}

static void polygon(uint32_t tsp, double q) {
    uint32_t list = tsp == OPAQUE ? 0u : 2u;
    uint32_t pcw = 0x80800002u | (list << 24);
    block((uint32_t[8]){pcw, DEPTH | (list ? NO_Z : 0), tsp});
    depth = q;
}

/* Quantize generated positions to sixteenths of a pixel. */
static uint32_t xy(double x) {
    return kr_f_bits((float)(floor(x * 16 + 0.5) / 16));
}

static void point(double x, double y, uint32_t color, uint32_t type) {
    block((uint32_t[8]){type, xy(x), xy(y), kr_f_bits((float)depth), 0, 0, color});
}

static void box(double x0, double y0, double x1, double y1, uint32_t a, uint32_t b) {
    point(x0, y0, a, VERTEX);
    point(x1, y0, a, VERTEX);
    point(x0, y1, b, VERTEX);
    point(x1, y1, b, END);
}

static void triangle(double x, double y, double u, double v, double w, double h, uint32_t c) {
    point(x, y, c, VERTEX);
    point(u, v, c, VERTEX);
    point(w, h, c, END);
}

static void sky(void) {
    polygon(OPAQUE, 1);
    box(0, 0, WIDTH, 128, 0xff090e30, 0xff373974);
    box(0, 128, WIDTH, 214, 0xff373974, 0xffbd5686);
    box(0, 214, WIDTH, 280, 0xffbd5686, 0xffff995b);
    box(0, 280, WIDTH, 320, 0xffff995b, 0xffffdc89);

    for (unsigned i = 0; i < 430; ++i) {
        double x = floor(random_unit() * WIDTH);
        double y = floor(random_unit() * 208);
        double light = random_unit();
        uint32_t c = mix(0xff414581, 0xffffeed5, light * light);
        box(x, y, x+1, y+1, c, c);
        if (light > 0.98) {
            box(x-2, y, x+3, y+1, 0xffa2ceff, 0xffa2ceff);
            box(x, y-3, x+1, y+4, c, c);
        }
    }
}

/* Curved strips grade the lit limb into the dark side. */
static void planet(double x, double y, double radius, unsigned steps) {
    polygon(OPAQUE, 3);
    for (unsigned i = 0; i <= steps; ++i) {
        double a = PI * i / steps, h = cos(a), w = sin(a);
        double t = (h + 1) / 2, stripe = 0.025 * sin(t * 150) + 0.03 * sin(t * 63);
        double yy = y + radius * h, xx = radius * w;
        uint32_t left = mix(0xfff79477, 0xff251950, t + stripe);
        uint32_t right = mix(0xff3b2765, 0xff692658, t + stripe);
        point(x-xx, yy, left, VERTEX);
        point(x+xx, yy, right, i == steps ? END : VERTEX);
    }
    for (unsigned i = 0; i <= steps; ++i) {
        double a = PI * i / steps, w = sin(a), h = cos(a);
        double xx = x - radius * w, yy = y + radius * h;
        uint32_t rim = mix(0xfff89375, 0xffffedd0, w);
        point(xx, yy, rim, VERTEX);
        point(xx + w * radius * 0.045, yy, 0xffff987b, i == steps ? END : VERTEX);
    }
}

static void rings(void) {
    static const double band[] = {139, 142, 150, 159, 175, 183, 197, 201, 215, 222};
    static const uint32_t tint[] = {
        0xccffb791, 0x20ef678b, 0x91efa295, 0xe5ffd69d, 0x84ffc2af,
        0, 0xcfffe9c7, 0x7af899a7, 0x21ffb7b6, 0xb3ffdfb5
    };
    /* Send the near arc first. The planet must occlude only the far arc. */
    for (unsigned side = 0; side < 2; ++side) {
        polygon(OVER, side ? 2 : 4);
        for (unsigned b = 0; b < sizeof band / sizeof *band; ++b) {
            if (!tint[b]) continue;
            double width = b == 9 ? 1.4 : band[b+1] - band[b];
            for (unsigned i = 0; i <= 88; ++i) {
                double a = PI * (i / 88.0 + side);
                double x = cos(a), y = sin(a) * 0.214;
                for (unsigned j = 0; j < 2; ++j) {
                    double r = band[b] + j * width;
                    point(492 + r * (x + 0.31*y), 145 + r * (y - 0.31*x),
                          tint[b], (j && i == 88) ? END : VERTEX);
                }
            }
        }
    }
}

static void range(double y, double size, uint32_t top, uint32_t foot) {
    double last = y;
    for (int i = 0; i <= 40; ++i) {
        double x = i * 20;
        double peak = y + size * (0.28 * sin(i*0.87) + random_unit() - 0.5);
        point(x-20, last, top, VERTEX);
        point(x, peak, top, VERTEX);
        point(x-20, 312, foot, VERTEX);
        point(x, 312, foot, END);
        if (peak < last - 8)
            triangle(x-20, last, x, peak, x-12, last+6, mix(top, 0xffff9175, 0.33));
        last = peak;
    }
}

static void lake(void) {
    polygon(OPAQUE, 5);
    range(258, 48, 0xff9c446d, 0xfffd8769);
    range(281, 39, 0xff633365, 0xffbf557b);
    range(299, 22, 0xff321e4c, 0xff633068);
    box(0, 310, WIDTH, 354, 0xfff98662, 0xff85396e);
    box(0, 354, WIDTH, HEIGHT, 0xff85396e, 0xff171a44);

    for (unsigned i = 0; i < 1350; ++i) {
        double t = random_unit(), x = random_unit() * WIDTH;
        double w = (4 + random_unit()*33) * (0.32 + t);
        double y = floor(310 + 138*t);
        uint32_t c = mix(0xffd0616a, 0xff13183b, t + random_unit()*0.49);
        if (fabs(x - 461) < 16 + random_unit()*75) c = mix(0xffffeb9a, 0xffee467b, t);
        box(x-w, y, x+w, y+1, c, c);
    }
}

static void pine(double x, double y, double h, uint32_t color) {
    box(x-h*0.016, y-h*0.65, x+h*0.016, y, color, color);
    for (unsigned i = 0; i < 7; ++i) {
        double w = h * (0.035 + i*0.022), yy = y - h * (1 - i*0.105);
        triangle(x, yy, x-w, yy+0.26*h, x+w, yy+0.26*h, color);
    }
}

static void shore(double start, double step, unsigned count, double y, uint32_t c) {
    for (unsigned i = 0; i < count; ++i) {
        double x = start + i*step;
        double h = 20 + 61 * (1 - (double)i/count);
        double ground = y + i*1.1;
        box(x-7, ground, x+7, HEIGHT, c, c);
        if (i + 1 == count)
            triangle(x, ground, x + 10*step, HEIGHT, x, HEIGHT, c);
        double height = h*(0.18 + 0.97*random_unit());
        pine(x, ground+3, height, c);
    }
}

static void tower(void) {
    polygon(OPAQUE, 6);
    uint32_t ink = 0xff141332;
    triangle(-54, 250, 175, 239, 341, 329, ink);
    triangle(-54, 250, -54, 362, 341, 329, ink);
    box(151, 185, 167, 244, 0xffffbf84, 0xff63305a);
    box(151, 185, 159, 244, ink, 0xff231c41);
    box(144, 181, 174, 187, ink, ink);
    box(150, 168, 168, 181, ink, ink);
    box(152, 169, 166, 180, 0xfffba83f, 0xfffff5ba);
    triangle(145, 168, 159, 157, 173, 168, ink);
    box(158, 149, 160, 166, ink, ink);
    for (unsigned i = 0; i < 3; ++i)
        box(160, 194+i*14, 162, 199+i*14, 0xffffc568, 0xffffdc7d);
    box(175, 226, 203, 255, ink, ink);
    triangle(171, 226, 183, 216, 206, 226, ink);
    box(191, 230, 195, 236, 0xffffac55, 0xffffac55);
    for (int i = 0; i < 20; ++i) {
        double h = random_unit()*48 + 15;
        pine(i*7, 252, h, ink);
    }
    triangle(0, 349, 209, 379, 0, 395, ink);
    shore(0, 7, 29, 355, 0xff161534);
    shore(800, -6, 41, 326, 0xff191638);
    shore(800, -8, 25, 369, 0xff0a0c24);
    shore(0, 7, 45, 382, 0xff080b21);
}

/* One 64x64 twiddled indexed texture. The compact radial ramp is reused
 * for several lights with different colors, depths and sizes. */
static void make_lens(void) {
    kr_write32(ctx, 0x005F8108u, 3); /* ARGB8888 */
    for (unsigned i = 0; i < 256; ++i)
        kr_write32(ctx, 0x005F9000u + 4*i, (i << 24) | 0xffffff);
    for (unsigned y = 0; y < 64; ++y) {
        for (unsigned x = 0; x < 64; ++x) {
            int dx = 2*(int)x - 63, dy = 2*(int)y - 63;
            double r = 1 - sqrt(dx*dx + dy*dy) / 64;
            if (r < 0) r = 0;
            unsigned offset = 0;
            for (unsigned bit = 0; bit < 6; ++bit) {
                offset |= ((y >> bit) & 1u) << (bit*2);
                offset |= ((x >> bit) & 1u) << (bit*2 + 1);
            }
            kr_write8(ctx, 0xA4100000u + offset, (uint8_t)(255 * r * r * r + 0.5));
        }
    }
}

static void glow(double x, double y, double w, double h, float q, uint32_t tint) {
    /* ABC clockwise. D inherits depth and UV from the plane. */
    uint32_t z = kr_f_bits(q), one = 0x3f80;
    uint32_t tsp = ADD | (3u << 15) | (1u << 13) | (3u << 6) | (3u << 3) | 3u;
    block((uint32_t[8]){0xA2800008u, DEPTH | NO_Z, tsp, 0x30020000u, tint});
    block((uint32_t[8]){END, xy(x-w), xy(y-h), z, xy(x+w), xy(y-h), z, xy(x+w)});
    block((uint32_t[8]){xy(y+h), z, xy(x-w), xy(y+h), 0, 0, one << 16, (one << 16) | one});
}

#ifdef AFTERGLOW_AGAIN
/* Three small, opaque copies of a 64x64 striped image, each with different
 * sampling. Only the first requests both a mip chain and smooth filtering.
 * The repeated pattern covers the base level with or without a mip prefix. */
static void surface_samples(void) {
    for (unsigned i = 0; i < 3072; ++i)
        kr_write32(ctx, 0xA4120000u + 4*i, i & 4u ? 0xFFFFFFFFu : 0); /* twiddled RGB565 */
    uint32_t z = kr_f_bits(32.0f), one = 0x3f80;
    for (unsigned i = 0; i < 3; ++i) {
        double x = 40 + 32*i;
        uint32_t tsp = OPAQUE | (3u << 15) | (3u << 6) | (3u << 3) | 3u;
        uint32_t tcw = 0x08024000u;
        if (i != 1) tcw |= 1u << 31;
        if (i != 2) tsp |= 1u << 13;
        block((uint32_t[8]){0xA0800008u, DEPTH, tsp, tcw, 0xFFFFFFFFu});
        block((uint32_t[8]){END, xy(x), xy(40), z, xy(x+13), xy(40), z, xy(x+13)});
        block((uint32_t[8]){xy(53), z, xy(x), xy(53), 0, 0, one << 16, (one << 16) | one});
    }
}
#endif

static void light(void) {
    make_lens();
    glow(159, 175, 53, 50, 7, 0x9aff651f);
    glow(159, 175, 21, 22, 7, 0xffffa639);
    glow(455, 306, 305, 71, 5, 0x77ff843f);
    glow(375, 125, 94, 158, 3, 0x84fa8453);
    glow(396, 78, 65, 65, 3, 0x83ff9945);
    glow(652, 91, 90, 52, 4, 0x55fd8a81);
    polygon(ADD, 7);
    point(158, 175, 0xafffc578, VERTEX);
    point(522, 137, 0x00ff9040, VERTEX);
    point(522, 198, 0x00ff9040, END);
    point(158, 175, 0x94ffb549, VERTEX);
    point(-45, 151, 0x00ff8045, VERTEX);
    point(-45, 193, 0x00ff8045, END);
}

#define AGAIN 0x8C010100u   /* the loop drawing the scene again: a back edge, for safe points */

#ifdef AFTERGLOW_AGAIN
uint8_t *kr_vram_ptr(void);

/* For tools/test_play.py: read the frame back, as Demolition does for its transitions, and
 * write what the game would see to the file AFTERGLOW_READ_BACK names. The frame buffer is at
 * 2 MB in video memory (FB_W_SOF1 below), in the default 0555 format. */
static void read_back(kr_ctx *c, const char *path) {
    (void)kr_read32(c, 0xA5200000u);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(kr_vram_ptr() + 0x200000u, 2, (size_t)WIDTH * HEIGHT, f) != (size_t)WIDTH * HEIGHT || fclose(f))
        abort();
}

/* For tools/test_play.py: a menu over the game, open from one frame up to another as
 * AFTERGLOW_MENU=FROM:TO says, as a game's own overlay menu would be. */
static unsigned menu_from, menu_to;

/* For tools/test_play.py: a picture that comes in parts, as Demolition's do with four views, into two frame buffers by turns.
 * AFTERGLOW_PARTS=1. */
static void draw_part(kr_ctx *c, unsigned picture, int lower) {
    kr_write32(c, 0x005F8060u, 0x200000u + 0x100000u * (picture % 2u));
    kr_write32(c, 0x005F806Cu, lower ? (HEIGHT-1) << 16 | HEIGHT/2 : (HEIGHT/2-1) << 16);
    kr_write32(c, 0x005F8014u, 1);
}

/* The loop as a routine of a port, in C: frames end in the middle of it, and how far it is stands nowhere but on its
 * stack. It writes that down now and then, for a fingerprint. AFTERGLOW_IN_C=1. With 2 it can be saved: the generated loop
 * has its count in r8. */
static void draw_again_in_c(kr_ctx *c, int can_save) {
    kr_port_enter(c, 0x8C010200u);
    for (unsigned turn = 1;; turn++) {
        SPEND(1024);
        if (can_save) {
            c->r[8] = turn;
            CAN_SAVE(AGAIN);
        }
        if (turn % 3256u) continue;
        kr_write32(c, 0x005F8014u, 1);
        kr_write32(c, 0x8C200008u, turn);
    }
}

/* And frames without a safe point, as when native code waits for the game: AFTERGLOW_WAITS=FROM:TO */
static unsigned waits_from, waits_to;

static int between(unsigned from, unsigned to) {
    uint64_t frame = kr_cycles / KR_FRAME_CYCLES;
    return frame >= from && frame < to;
}

static int menu_open(void) { return between(menu_from, menu_to); }

/* Menus that one can point at, from one frame up to another: AFTERGLOW_POINTER=FROM:TO. The left button is A, the right one B, the middle
 * one X for as long as it is down, and the wheel goes up and down. Esc is Start there, and quits elsewhere. */
static unsigned pointer_from, pointer_to;
static int pointer_is_free(void) { return between(pointer_from, pointer_to); }
static uint16_t pointer_does(const kr_pointer *p) {
    if (p->moved || p->pressed || p->held || p->notches)
        fprintf(stderr, "pointer: frame %u, port %u, at %.1f %.1f%s, pressed %u, held %u, turned %d\n", (unsigned)(kr_cycles / KR_FRAME_CYCLES), p->port,
                (double)p->x, (double)p->y, p->moved ? ", moved" : "", p->pressed, p->held, p->notches);
    return (uint16_t)((p->pressed & KR_POINTER_LEFT ? 4u : 0) | (p->pressed & KR_POINTER_RIGHT ? 2u : 0) | (p->held & KR_POINTER_MIDDLE ? 0x400u : 0) |
                      (p->notches > 0 ? 0x10u : p->notches < 0 ? 0x20u : 0));
}
static int escape_does(uint16_t *buttons) {
    *buttons = 8;
    return pointer_is_free();
}

/* A menu that asks for a name: AFTERGLOW_WRITES=FROM:TO */
static unsigned writes_from, writes_to;
static int writes(unsigned port) { (void)port; return between(writes_from, writes_to); }
static void written(unsigned port, uint32_t character) {
    fprintf(stderr, "written: frame %u, port %u, %u\n", (unsigned)(kr_cycles / KR_FRAME_CYCLES), port, (unsigned)character);
}

/* What a game does with its controllers' motors: AFTERGLOW_SHAKES=PORT:FROM:TO:STRENGTH, several with commas */
static unsigned shakes(kr_ctx *c, unsigned port) {
    unsigned strongest = 0;
    (void)c;
    for (const char *s = getenv("AFTERGLOW_SHAKES"); s; s = strchr(s, ',') ? strchr(s, ',') + 1 : NULL) {
        unsigned whose, from, to, strength;
        if (sscanf(s, "%u:%u:%u:%u", &whose, &from, &to, &strength) != 4) abort();
        if (whose == port && between(from, to) && strength > strongest) strongest = strength;
    }
    return strongest;
}

static int menu_event(const kr_overlay_event *ev) {
    if (ev->type == KR_EV_TEXT) fprintf(stderr, "typed: %s\n", ev->text);
    return 1;
}
#endif

static void start(kr_ctx *c) {
    ctx = c;
#ifdef AFTERGLOW_AGAIN
    uint32_t resume = c->resume;
    c->resume = 0;
    if (resume == AGAIN) goto again;
    if (resume) {
        kr_bad_jump(c, 0x8C010000u, resume);
        return;
    }
    const char *waits = getenv("AFTERGLOW_WAITS");
    if (waits && sscanf(waits, "%u:%u", &waits_from, &waits_to) != 2) abort();
    const char *menu = getenv("AFTERGLOW_MENU");
    if (menu && sscanf(menu, "%u:%u", &menu_from, &menu_to) == 2) kr_overlay_register(NULL, menu_event, menu_open);
    kr_online_launch_req last;
    if (menu && kr_overlay_last_online(&last))
        fprintf(stderr, "last online: %d, \"%s\", port %u, %u players, delay %u, rollback %u\n", last.mode, last.addr, (unsigned)last.port,
                last.players, last.delay, last.rollback);
    if (getenv("AFTERGLOW_SHAKES")) kr_overlay_register_rumble(shakes);
    const char *writing = getenv("AFTERGLOW_WRITES");
    if (writing && sscanf(writing, "%u:%u", &writes_from, &writes_to) == 2) kr_overlay_register_writing(writes, written);
    const char *pointer = getenv("AFTERGLOW_POINTER");
    if (pointer && sscanf(pointer, "%u:%u", &pointer_from, &pointer_to) == 2) {
        kr_overlay_register_pointer(pointer_is_free, pointer_does);
        kr_overlay_register_escape(escape_does);
    }
#endif
    kr_write32(c, 0xFF000038u, 0x10);
#ifdef AFTERGLOW_AGAIN
    kr_write32(c, 0x005F8060u, 0x200000);   /* FB_W_SOF1: the frame buffer, clear of everything else */
#endif
    kr_write32(c, 0x005F802Cu, 0x1000); /* type 1 region array */
    kr_write32(c, 0x005F807Cu, 0);
    kr_write32(c, 0x005F8068u, (WIDTH-1) << 16);
    kr_write32(c, 0x005F806Cu, (HEIGHT-1) << 16);
    kr_write32(c, 0x005F8124u, 0x4000);
    kr_write32(c, 0x005F813Cu, ((ROWS-1) << 16) | (COLS-1));
    kr_write32(c, 0x005F8140u, 0x101);
    kr_write32(c, 0x005F8144u, 0x80000000u);
    for (unsigned i = 0; i < ROWS*COLS; ++i) {
        uint32_t a = 0xA5001000u + 20*i;
        uint32_t flags = i + 1 == ROWS*COLS ? 0x80000000u : 0;
        kr_write32(c, a, flags | ((i/COLS) << 8) | ((i%COLS) << 2));
        kr_write32(c, a+4,  0x4000 + 32*i);
        kr_write32(c, a+8,  0x80000000u);
        kr_write32(c, a+12, 0x4000 + 32*(i + ROWS*COLS));
        kr_write32(c, a+16, 0x80000000u);
    }
    sky();
    planet(492, 145, 118, 96);
    planet(287, 89, 19, 24);
    lake();
    tower();
#ifdef AFTERGLOW_AGAIN
    if (getenv("AFTERGLOW_SURFACES")) surface_samples();
#endif
    block((uint32_t[8]){0});
    light();
    rings();
    block((uint32_t[8]){0});
#ifdef AFTERGLOW_AGAIN
    if (getenv("AFTERGLOW_PARTS")) {
        draw_part(c, 0, 0);
        draw_part(c, 0, 1);
    } else
#endif
    kr_write32(c, 0x005F8014u, 1);
#ifdef AFTERGLOW_AGAIN
    /* For tools/test_play.py: the same scene drawn again about every frame, so that a texture
     * pack's image read in the background shows in a later one. Written as generated code
     * is, its count in a register and its poll at the back edge, so that a safe point can
     * be made there and a save state go on from it. */
    if (getenv("AFTERGLOW_IN_C")) draw_again_in_c(c, atoi(getenv("AFTERGLOW_IN_C")) == 2);
    c->r[8] = 1;
    KR_POLL_AT(1024, AGAIN);
again:
    if (waits_to) kr_safe_point_held = (unsigned)between(waits_from, waits_to);
    if (getenv("AFTERGLOW_PARTS")) {
        if (c->r[8] >= 3256u && c->r[8] % 1628u == 0) draw_part(c, c->r[8] / 3256u, c->r[8] / 1628u % 2u);
    } else if (c->r[8] % 3256u == 0) {
        kr_write32(c, 0x005F8014u, 1);
    }
    if (c->r[8] == 5000u && getenv("AFTERGLOW_READ_BACK")) read_back(c, getenv("AFTERGLOW_READ_BACK"));
    if (c->r[8] == 20000u && getenv("AFTERGLOW_DIFFER")) kr_write32(c, 0x8C200000u, 1);   /* a machine that differs */
    if (getenv("AFTERGLOW_FORGETS")) {              /* a game with something outside what a state holds */
        static uint32_t turns;
        kr_write32(c, 0x8C200004u, ++turns);
    }
    c->r[8]++;
    KR_POLL_AT(1024, AGAIN);
    goto again;
#else
    for (;;) KR_POLL(1024);
#endif
}

const kr_fn_entry kr_fn_table[] = {{0x8C010000u, start}};
const uint32_t kr_fn_count = 1;
/* What tools/recompile.py would write for the executable the play check boots: two zero bytes. */
const uint8_t kr_boot_sha256[32] = {
    0x96, 0xa2, 0x96, 0xd2, 0x24, 0xf2, 0x85, 0xc6, 0x7b, 0xee, 0x93, 0xc3, 0x0f, 0x8a, 0x30, 0x91,
    0x57, 0xf0, 0xda, 0xa3, 0x5d, 0xc5, 0xb8, 0x7e, 0x41, 0x0b, 0x78, 0x63, 0x0a, 0x09, 0xcf, 0xc7,
};
const uint32_t kr_boot_bytes = 2u, kr_boot_base = 0x8C010000u;
#ifdef AFTERGLOW_AGAIN
const kr_fn_entry kr_continuation_table[] = {{AGAIN, start}};
const uint32_t kr_continuation_count = 1;
#else
const kr_fn_entry kr_continuation_table[] = {{0, NULL}};
const uint32_t kr_continuation_count = 0;
#endif
