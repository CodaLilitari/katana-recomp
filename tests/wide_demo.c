/* A native game for the window's tests (tools/test_play.py): coloured bars, of which it is known at every place what is to be seen
 * in windows of all shapes. No disc's data, no input and no sound.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_console.h"
#include "kr/kr_native.h"
#include "kr/kr_overlay.h"
#include "kr/kr_picture.h"
#include "kr/kr_port.h"

#include <stdlib.h>

/* A boot file of two zero bytes */
const uint32_t kr_boot_base = 0x8C010000u, kr_boot_bytes = 2;
const uint8_t kr_boot_sha256[32] = {
    0x96, 0xa2, 0x96, 0xd2, 0x24, 0xf2, 0x85, 0xc6, 0x7b, 0xee, 0x93, 0xc3, 0x0f, 0x8a, 0x30, 0x91,
    0x57, 0xf0, 0xda, 0xa3, 0x5d, 0xc5, 0xb8, 0x7e, 0x41, 0x0b, 0x78, 0x63, 0x0a, 0x09, 0xcf, 0xc7
};

enum { WIDTH = 640, HEIGHT = 480, BAR = 32, BARS = 60, FIRST = -20 };      /* The first bar begins at -640. */
enum { MATCH = 10, TAKES_LONGER = 15, ONE_TOO_MANY = 18, UNFIT = 19, HALVES = 20, KEEPS = 30, LATE = 40 };     /* which picture is what */
#define NUMBER 0x8C200000u                      /* uint32_t, all three: which picture this is, */
#define BLANKS 0x8C200004u                      /* the blanks so far, */
#define DRAWN  0x8C200008u                      /* and the pictures drawn */
enum { LOOP = 1, IS_SENT };                     /* where a snapshot goes on */

static uint32_t number(void) { return *VIEW(uint32_t, NUMBER); }
static uint32_t frame_of(uint32_t picture) { return picture & 1u ? 0x200000u : 0x300000u; }

static void told(kr_ctx *c, unsigned what) {
    (void)c;
    if (what & KR_AT_BLANK) ++*EDIT(uint32_t, BLANKS);
    if (what & KR_PICTURE_DRAWN) ++*EDIT(uint32_t, DRAWN);
}

/* With F8, or from the start with BARS_IN_ONE=1, the window shows one picture in place of two halves. */
static int in_one;
static void view_key(void) { in_one = !in_one; }

__attribute__((constructor)) static void hear(void) {
    kr_events_to(told, 0);
    kr_overlay_register_view_key(view_key);
    in_one = getenv("BARS_IN_ONE") != NULL;
}

static void wait_for(kr_ctx *c, uint32_t counter, uint32_t more) {
    for (uint32_t before = *VIEW(uint32_t, counter); *VIEW(uint32_t, counter) - before < more;) IDLE(8);
}

/* ---- polygons ---- */

enum { SOLID = 0, SEE_THROUGH = 2 };
static void begin_list(kr_ctx *c, uint32_t list) {
    kr_picture_send(c, (const uint32_t[8]){0x80800002u | list << 24, 0xE0000000u, list ? 0x94900000u : 0x20900000u}, 1);
}
static void end_list(kr_ctx *c) { kr_picture_send(c, (const uint32_t[8]){0}, 1); }

/* With places on a texture from one corner to the other */
static void box(kr_ctx *c, float x0, float y0, float x1, float y1, uint32_t colour) {
    for (uint32_t i = 0; i < 4; i++)
        kr_picture_send(c, (const uint32_t[8]){i == 3 ? 0xF0000000u : 0xE0000000u, kr_f_bits(i & 1u ? x1 : x0), kr_f_bits(i & 2u ? y1 : y0),
                                               kr_f_bits(1.0f), kr_f_bits(i & 1u ? 1.0f : 0.0f), kr_f_bits(i & 2u ? 1.0f : 0.0f), colour}, 1);
}

/* Red in the game's own pictures, green in those that are drawn aside. The blue or red part says which bar it is. */
static uint32_t colour(int bar) {
    uint32_t level = 40u + (uint32_t)(bar * 29) % 200u;
    return kr_aside ? 0xFF00C800u | level : 0xFF00003Cu | level << 16;
}
static void bars(kr_ctx *c, float from, float to, float y0, float y1, int shift) {
    for (int i = 0; i < BARS; i++) {
        float x0 = (float)((FIRST + i) * BAR), x1 = x0 + BAR;
        if (x0 < from) x0 = from;
        if (x1 > to) x1 = to;
        if (x1 > x0) box(c, x0, y0, x1, y1, colour(i + shift));
    }
}

/* A strip in a colour of the palette, the same one from edge to edge */
enum { STRIP = 5, STRIP_TOP = 340, STRIP_BOTTOM = 360, PALETTE_8888 = 3 };
#define TEXTURE 0x7F0000u
static void make_texture(void) {                    /* 8 by 8, before anything is drawn aside: that would be undone */
    uint32_t texels[16];
    for (unsigned i = 0; i < 16; i++) texels[i] = STRIP * 0x01010101u;
    kr_vram_put(0xA4000000u | TEXTURE, texels, 16);
}
static void strip(kr_ctx *c, float from, float to) {
    kr_picture_send(c, (const uint32_t[8]){0x8080000Au, 0xE0000000u, 0x20900000u, 6u << 27 | TEXTURE >> 3}, 1);
    box(c, from, STRIP_TOP, to, STRIP_BOTTOM, 0xFFFFFFFFu);
}

static void draw_it(uint32_t picture, uint32_t top, uint32_t right, uint32_t bottom) {
    static const uint32_t none[1024], colours[1024] = {[STRIP] = 0xFFF05A00u};
    kr_picture_draw(picture, &(kr_picture_look){
        .to = frame_of(number()), .row_bytes = 2 * WIDTH, .format = 0x00FF000B, .right = (uint16_t)right, .top = (uint16_t)top,
        .bottom = (uint16_t)bottom, .sampled_at = 7, .solid_from = 255, .fog = none, .palette = colours, .palette_format = PALETTE_8888,
        .brightest = 0xFFFFFFFFu});
}

/* ---- the pictures ---- */

/* More of the bars than there is room for, as in a menu's room, and three shadows. One reaches from edge to edge, one is in two parts, of
 * which the first ends before its last pixel does, and one reaches from the first column to the last one, which it leaves out. */
static void draw_menu(kr_ctx *c, uint32_t picture) {
    kr_picture_pass(picture, 1, WIDTH / 32, HEIGHT / 32, 1);
    begin_list(c, SOLID);
    bars(c, -640, 1280, 0, HEIGHT, 0);
    end_list(c);
    begin_list(c, SEE_THROUGH);
    box(c, 0, 400, WIDTH, HEIGHT, 0x80000000u);
    box(c, 0, 300, 512 - 0.4f, 340 - 0.4f, 0x80000000u);
    box(c, 512, 300, 600, 340, 0x80000000u);
    box(c, 0, 370, WIDTH - 1, 390, 0x80000000u);
    end_list(c);
}

/* A picture that native code can draw wider. The game's own has something beside it that nobody should see, and leaves out its last
 * column and row, as Star Wars: Demolition does. Its bars depend on its number. One is drawn a frame after it was sent. Of those that
 * are drawn aside one is too small to be of use, and before that there is one that has no counterpart. */
static void draw_match(kr_ctx *c, void *user) {
    (void)user;
    float more = kr_aside ? (float)kr_picture_beside(WIDTH, HEIGHT) : (float)BAR;
    uint32_t n = number(), picture = n & 1u;
    kr_picture_pass(picture, 1, WIDTH / 32 - (kr_aside && n == UNFIT), HEIGHT / 32, 1);
    begin_list(c, SOLID);
    bars(c, -more, WIDTH + more, 0, HEIGHT, (int)(n & 3u));
    end_list(c);
    begin_list(c, SEE_THROUGH);
    box(c, 0, 400, WIDTH, HEIGHT, 0x80000000u);
    end_list(c);
    if (n == TAKES_LONGER) wait_for(c, BLANKS, 1);
    draw_it(picture, 0, WIDTH - 2, HEIGHT - 2);
    wait_for(c, DRAWN, 1);
    if (kr_aside && n == ONE_TOO_MANY) kr_picture_pass(picture, 1, WIDTH / 32, HEIGHT / 32, 1);
}

/* One in two parts, of which the lower one is drawn as the second. Its bars are the next ones, and in every other picture those
 * after that. */
static void draw_halves(kr_ctx *c, void *user) {
    (void)user;
    float more = kr_aside ? (float)kr_picture_beside(WIDTH, HEIGHT) : (float)BAR;
    for (uint32_t half = 0; half < 2; half++) {
        kr_picture_pass(half, 1, WIDTH / 32, HEIGHT / 32, 1);
        begin_list(c, SOLID);
        bars(c, -more, WIDTH + more, half ? HEIGHT / 2 : 0, half ? HEIGHT : HEIGHT / 2, (int)(half + 2u * (number() & 1u)));
        if (half) strip(c, -more, WIDTH + more);
        end_list(c);
        draw_it(half, half ? HEIGHT / 2 : 0, WIDTH - 1, half ? HEIGHT - 1 : HEIGHT / 2 - 1);
        wait_for(c, DRAWN, 1);
    }
}

/* And in one: a picture of the whole screen, whose palette has another colour for the strip */
static void draw_in_one(kr_ctx *c, void *user) {
    static const uint32_t colours[1024] = {[STRIP] = 0xFF005AF0u};
    (void)user;
    float more = (float)kr_picture_beside(WIDTH, HEIGHT);
    kr_picture_pass(0, 1, WIDTH / 32, HEIGHT / 32, 1);
    begin_list(c, SOLID);
    bars(c, -more, WIDTH + more, 0, HEIGHT, (int)(2u * (number() & 1u)));
    strip(c, -more, WIDTH + more);
    end_list(c);
    kr_picture_differs(colours, 0, 0, WIDTH - 1, HEIGHT - 1);
    draw_it(0, HEIGHT / 2, WIDTH - 1, HEIGHT - 1);
    wait_for(c, DRAWN, 1);
    kr_picture_leave_out();
}

/* The last of those, from the window, half as bright. The game's own is only grey. */
static void draw_kept(kr_ctx *c, void *user) {
    (void)user;
    float more = kr_aside ? (float)kr_picture_beside(WIDTH, HEIGHT) : 0;
    uint32_t picture = number() & 1u;
    kr_picture_pass(picture, 1, WIDTH / 32, HEIGHT / 32, 1);
    if (kr_aside) kr_picture_send(c, (const uint32_t[8]){0x8080000Au, 0xE0000000u, 0x2091A040u, KR_PICTURE_KEPT}, 1);
    else begin_list(c, SOLID);
    box(c, -more, 0, WIDTH + more, HEIGHT, 0xFF808080u);
    end_list(c);
    draw_it(picture, 0, WIDTH - 1, HEIGHT - 1);
    wait_for(c, DRAWN, 1);
}

static void game(kr_ctx *c, int is_sent) {
    for (;; is_sent = 0) {
        if (!is_sent) {
            CAN_SAVE(LOOP);
            uint32_t n = ++*EDIT(uint32_t, NUMBER);
            if (n == 1) make_texture();
            void (*draw)(kr_ctx *c, void *user) = n < MATCH ? NULL : n < HALVES ? draw_match : n < KEEPS ? draw_halves : n < LATE ? draw_kept : NULL;
            if (n == KEEPS) kr_picture_keep(0xA5000000u | frame_of(n - 1u));
            if (draw == draw_halves && in_one) kr_picture_aside(c, draw_in_one, NULL);
            else if (draw == draw_kept ? kr_picture_is_kept() : draw && kr_picture_beside(WIDTH, HEIGHT)) kr_picture_aside(c, draw, NULL);
            if (draw) {
                draw(c, NULL);
                wait_for(c, BLANKS, 1);
                continue;
            }
            draw_menu(c, n & 1u);
            if (n == LATE) wait_for(c, BLANKS, 2);              /* It is drawn some time after it was sent, */
        }
        CAN_SAVE(IS_SENT);
        draw_it(number() & 1u, 0, WIDTH - 1, HEIGHT - 1);
        wait_for(c, DRAWN, 1);
        wait_for(c, BLANKS, number() == LATE ? 20 : 1);         /* and then nothing else for a third of a second. */
    }
}

static int goes_on;
PORT(8c010000) {
    ENTER(0x8c010000u);
    kr_set_sr(c, KR_SR_MD);                                     /* It wants to hear of blanks. */
    game(c, goes_on == IS_SENT);
}

int kr_native_can_resume(const kr_ctx *c) { return c->resume == LOOP || c->resume == IS_SENT; }
void kr_native_resume(kr_ctx *c, uint32_t checkpoint) {
    goes_on = (int)checkpoint;
    port_8c010000(c);
}
