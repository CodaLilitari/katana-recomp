/* Pictures for native code (kr/kr_picture.h).
 *
 * The renderers read what holds for a picture where the chip has it, in its registers, and the plane behind everything in video
 * memory. So that is where it is put, right before one is drawn. Which lists are drawn is said by a number in place of the region
 * array's address (kr_scene.h).
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_picture.h"
#include "kr/kr_state.h"
#include "kr_host.h"
#include "kr_scene.h"

uint8_t *kr_vram_ptr(void);
void kr_ta_write(kr_ctx *c, uint32_t physical, const uint32_t data[8]);

#define POLYGONS 0x10000000u                                    /* where the tile accelerator takes them */

enum {                                                          /* registers, from 0x005F8000 on */
    PARAM_BASE = 0x20, REGION_BASE = 0x2C, FB_W_CTRL = 0x48, FB_W_LINESTRIDE = 0x4C, FB_W_SOF1 = 0x60, FB_X_CLIP = 0x68, FB_Y_CLIP = 0x6C,
    FPU_CULL_VAL = 0x78, HALF_OFFSET = 0x80, ISP_BACKGND_D = 0x88, ISP_BACKGND_T = 0x8C, FOG_COL_RAM = 0xB0, FOG_COL_VERT = 0xB4,
    FOG_DENSITY = 0xB8, FOG_CLAMP_MAX = 0xBC, FOG_CLAMP_MIN = 0xC0, TEXT_CONTROL = 0xE4, PAL_RAM_CTRL = 0x108, PT_ALPHA_REF = 0x11C,
    FOG_TABLE = 0x200, PALETTE_RAM = 0x1000
};

void kr_picture_pass(unsigned picture, int first, unsigned columns, unsigned rows, int in_order) {
    kr_dev_picture_pass(!first, picture, columns, rows, in_order);
}

void kr_picture_send(kr_ctx *c, const uint32_t *blocks, unsigned count) {
    for (unsigned i = 0; i < count; i++) kr_ta_write(c, POLYGONS, blocks + 8u * i);
}

static uint32_t from_to(unsigned first, unsigned last) { return first | (uint32_t)last << 16; }

/* The chip finds the plane by an address and how many words each vertex has after its place. */
static uint32_t put_plane(const kr_picture_look *look) {
    uint32_t at = look->plane_at & 0x007FFFFCu;
    if (look->plane_words < 3u + 3u * 4u || look->plane_words > (0x00800000u - at) / 4u) return 0;
    kr_vram_written(at, 4u * look->plane_words);
    memcpy(kr_vram_ptr() + at, look->plane, 4u * look->plane_words);
    uint32_t more = (look->plane_words - 3u) / 3u - 3u;
    kr_dev_picture_set(PARAM_BASE, at & 0x00F00000u);
    return more << 24 | (at & 0x000FFFFCu) << 1;
}

void kr_picture_draw(unsigned picture, const kr_picture_look *look) {
    if (kr_aside) {                                             /* It takes as long, and that is all. */
        kr_dev_render();
        return;
    }
    kr_dev_picture_set(FB_W_SOF1, look->to);
    kr_dev_picture_set(FB_W_LINESTRIDE, look->row_bytes / 8u);
    kr_dev_picture_set(FB_W_CTRL, look->format);
    kr_dev_picture_set(FB_X_CLIP, from_to(look->left, look->right));
    kr_dev_picture_set(FB_Y_CLIP, from_to(look->top, look->bottom));
    kr_dev_picture_set(FPU_CULL_VAL, kr_f_bits(look->smallest));
    kr_dev_picture_set(HALF_OFFSET, look->sampled_at);
    kr_dev_picture_set(PT_ALPHA_REF, look->solid_from);
    kr_dev_picture_set(FOG_COL_RAM, look->fog_colour & 0x00FFFFFFu);
    kr_dev_picture_set(FOG_COL_VERT, look->vertex_fog_colour & 0x00FFFFFFu);
    kr_dev_picture_set(FOG_DENSITY, look->fog_density);
    kr_dev_picture_set(FOG_CLAMP_MAX, look->brightest);
    kr_dev_picture_set(FOG_CLAMP_MIN, look->darkest);
    kr_dev_picture_set(PAL_RAM_CTRL, look->palette_format);
    kr_dev_picture_set(TEXT_CONTROL, look->texture_row);
    for (uint32_t i = 0; i < 128; i++) kr_dev_picture_set(FOG_TABLE + 4u * i, look->fog[i]);
    for (uint32_t i = 0; i < 1024; i++) kr_dev_picture_set(PALETTE_RAM + 4u * i, look->palette[i]);
    kr_dev_picture_set(ISP_BACKGND_D, kr_f_bits(look->behind) & ~15u);      /* The chip has no last four bits of it. */
    kr_dev_picture_set(ISP_BACKGND_T, put_plane(look));
    kr_dev_picture_set(REGION_BASE, KR_SCENE_KEY | picture);
    kr_dev_render();
}

unsigned kr_picture_beside(unsigned width, unsigned height) { return kr_dev_picture_beside(width, height); }

int kr_picture_aside(kr_ctx *c, void (*draw)(kr_ctx *c, void *user), void *user) {
    if (kr_aside || !kr_dev_picture_aside(1)) return 0;
    int is_drawn = kr_state_aside(c, draw, user);
    kr_dev_picture_aside(0);
    return is_drawn;
}

void kr_picture_differs(const uint32_t *palette, unsigned left, unsigned top, unsigned right, unsigned bottom) {
    if (kr_aside) kr_dev_picture_differs(palette, left, top, right, bottom);
}
void kr_picture_leave_out(void) {
    if (kr_aside) kr_dev_picture_leave_out();
}

void kr_picture_keep(uint32_t to) {
    if (!kr_aside) kr_dev_picture_keep(to & 0x007FFFFFu);
}
int kr_picture_is_kept(void) { return kr_dev_picture_is_kept(); }
