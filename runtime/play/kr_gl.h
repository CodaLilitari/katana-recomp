/* Live renderer for PowerVR2 render requests on OpenGL 3.3 core.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_GL_H
#define KR_GL_H

#include <stdint.h>

#include "kr_texpack.h"

typedef struct {
    uint64_t frames, failed;            /* render requests drawn, and requests with no usable scene */
    uint64_t triangles, batches;        /* totals over all frames */
    uint64_t surface_images;            /* originals given fresh mip levels for the optional surface filter */
    uint64_t surface_batches;           /* opaque batches drawn using those levels */
    uint64_t texture_decodes;           /* textures decoded or re-decoded after their memory changed */
    uint64_t texture_replacements;      /* of those, drawn with an image from a texture pack */
    uint64_t texture_frame_copies;      /* of those, copies of a frame read back: never dumped */
    uint64_t texture_waits;             /* of those, drawn as they were until a pack's image was read */
    uint64_t cinema_draws, cinema_frames; /* enhanced movie draws, and frames reconstructed for them */
    uint64_t dropped;                   /* triangles skipped: a vertex at or behind the eye plane */
    uint64_t unsupported;               /* triangles drawn without a feature: see docs/play.md */
    uint64_t frames_read_back;          /* frames the game read back, drawn again on the CPU */
    uint64_t frames_not_read_back;      /* and ones whose lists were gone: video memory left as it was */
    uint64_t other_pictures;            /* render requests drawn as native code has made them for the window (kr_picture_aside) */
    uint64_t missed_pictures;           /* and not, though it would have (kr_gl_picture_aside) */
    const char *last_error;             /* why the latest failed request had no scene */
} kr_gl_stats;

/* Optional rendering enhancements, called before kr_gl_init: msaa is 0 (off) or 2/4/8
 * multisample anti-aliasing. */
void kr_gl_configure(unsigned msaa);

/* The shape that the window is to have, width to height: 16, 9 or a window's own size. The frame is then as high as the game's
 * picture and as wide as that asks for, up to four times as wide as high, with the picture in the middle. What a game draws
 * beside its picture is seen there: a menu's room goes on, and native code can draw more on purpose (kr/kr_picture.h). A shape
 * that is narrower than the picture, and 0, 0, is the picture's own. It may change at any time, and holds from the next picture on. */
void kr_gl_shape(unsigned width, unsigned height);
/* How many of its pixels there are beside a picture of this size then, at each side */
unsigned kr_gl_beside(unsigned width, unsigned height);

/* The kr_host hooks picture_aside, picture_differs, picture_leave_out, picture_keep and picture_is_kept. seen: whether the window
 * is going to show what comes, which it is not while frames are played again after a rollback. */
int kr_gl_picture_aside(int begins, int seen);
void kr_gl_picture_differs(const uint32_t *palette, unsigned left, unsigned top, unsigned right, unsigned bottom);
void kr_gl_picture_leave_out(void);
void kr_gl_picture_keep(uint32_t to, int seen);
int kr_gl_picture_is_kept(void);

/* Before init, request trilinear filtering up to this anisotropy on eligible original textures. Zero disables it. */
void kr_gl_surface_filter(unsigned limit);

/* Resolve OpenGL entry points with load (a wrapper around SDL_GL_GetProcAddress) on the
 * current context and create the renderer. scale multiplies the internal resolution,
 * which is the game's tile grid (640 x 480 for most games). Returns 0 and prints the
 * reason on failure. */
int kr_gl_init(void *(*load)(const char *name), unsigned scale);
/* Opt in after init. Failure keeps the normal linear presentation path. */
int kr_gl_hd_picture(void);
/* Optional presentation-only controls after kr_gl_hd_picture(). Both default
 * to zero. Linear light applies to reduction only. Sharpness is 0 to 100. */
void kr_gl_picture_quality(int linear_light, unsigned sharpness);
/* Independent movie reconstruction. 1080 or 2160 rows, opt in after init. */
int kr_gl_hd_cinematics(unsigned lines);

/* Tile-accelerator input, forwarded from the runtime's host hooks. */
void kr_gl_ta_begin(int continuation, uint32_t ol_base, uint32_t glob_tile_clip, uint32_t alloc_ctrl);
void kr_gl_picture_pass(int continuation, uint32_t key, unsigned columns, unsigned rows, int presorted);
void kr_gl_ta_parameter(const uint32_t *data, unsigned count, unsigned list);
void kr_gl_pvr_write(uint32_t address, uint32_t value);

/* Draw the scene a render request selects into the internal frame. On failure the
 * previous frame stays. */
void kr_gl_render(int incomplete);
/* The same render for what the game can see of it (a frame kept for reading back), with
 * nothing drawn: for frames played again unseen after a rollback. */
void kr_gl_render_quietly(int incomplete);

/* Copy the internal frame to the window (the default framebuffer), keeping its shape. Of a picture that
 * a game draws in parts it is the last whole one, and kr_gl_shown says which render request was that one's last. */
void kr_gl_present(int window_width, int window_height);
uint64_t kr_gl_shown(void);

/* Wait until everything asked of the driver so far is drawn. Before the context goes. */
void kr_gl_finish(void);

/* Internal frame size, and its pixels as top-down 8-bit RGB (3 * width * height bytes): as the last
 * render request left them, or what is shown. */
void kr_gl_size(unsigned *width, unsigned *height);
int kr_gl_read_rgb(uint8_t *rgb, int shown);
/* Only between present and swap. Reads the actual window back buffer,
 * including any bars, without exposing the display or other windows. */
int kr_gl_read_presented(uint8_t *rgb, unsigned width, unsigned height);

/* The kr_host frame_read hook: the game is about to read video memory from lo to hi, where a
 * render was drawn. Writes the frame drawn there, at the tile grid's size and in the frame
 * buffer's write format, as the console's renderer would have: drawn again by the CPU's
 * reference renderer, so that it is the same on every machine and at every scale. */
void kr_gl_frame_read(uint32_t lo, uint32_t hi);
/* Whether a frame that was drawn in parts is read back whole (it is, unless this says otherwise). Builds before
 * 23 December 2026 gave a game only the last part, and online both players have to do the same. */
void kr_gl_keep_parts(int on);

/* Diagnostic: while set, every render request lists on standard error the polygons that
 * cover internal-frame pixel (x, y) at scale 1, in drawing order, with their state
 * words. Negative coordinates turn it off. */
void kr_gl_probe(int x, int y);

const kr_gl_stats *kr_gl_statistics(void);

/* Texture packs (docs/play.md#texture-packs). With hooks set, every texture decoded from
 * texture memory gets its digest (kr_texpack.h). `replace` may return an image to draw
 * instead, any size, as ARGB8888 texels top row first: it is uploaded at once, so the
 * pointer need only last until the call returns. Returning NULL with *later set says that
 * an image is on its way: the texture is drawn as it is meanwhile, and replace is asked
 * again each render request that draws it, until it gives one or no longer sets *later.
 * `dump` gets the decoded texture, unless
 * it was replaced or has an image coming; one decoded again within 30 render requests of the last time (a
 * movie's next frame, say) only once it has stayed the same for a request. While probing
 * (kr_gl_probe) it also gets every texture under the pixel. A copy of a frame the game read
 * back (kr_texpack_frame_copy) is never dumped. `use` hears how each texture is drawn,
 * whenever a use adds something to what it was told about that texture before. Any hook may
 * be NULL. */
typedef struct {
    const uint32_t *(*replace)(void *context, uint64_t digest, unsigned *width, unsigned *height, int *later);
    void (*dump)(void *context, uint64_t digest, unsigned width, unsigned height, const uint32_t *argb);
    void *context;
    void (*use)(void *context, const kr_texpack_use *use);
    /* Optional handle from kr_gl_preload, kept for the life of the context. */
    unsigned (*resident)(void *context, uint64_t digest);
} kr_gl_texture_hooks;

/* Upload once per digest before the game starts, across texture cache resets.
 * Returns zero if the upload failed. Progress draws to the window only. */
unsigned kr_gl_preload(const uint32_t *argb, unsigned width, unsigned height);
void kr_gl_progress(int width, int height, float fraction);

void kr_gl_texture_hooks_set(const kr_gl_texture_hooks *hooks);

/* 2D overlay drawing into the internal FBO (virtual 640x480 space, centred in a wider one). */
void kr_gl_overlay_snapshot(void);
void kr_gl_overlay_restore(void);
void kr_gl_overlay_repack_vertical(float split_src_y, float top_dst_h, float bot_dst_y);
void kr_gl_overlay_repack_bands(float top_src_y0, float top_src_y1, float top_dst_y0, float top_dst_y1,
                                float bot_src_y0, float bot_src_y1, float bot_dst_y0, float bot_dst_y1);
unsigned kr_gl_overlay_texture(unsigned width, unsigned height, const uint32_t *rgba);
unsigned kr_gl_overlay_texture_linear(unsigned width, unsigned height, const uint32_t *rgba);
void kr_gl_overlay_rect(float x, float y, float w, float h, uint32_t rgba);
void kr_gl_overlay_blit(unsigned tex_id, float x, float y, float w, float h, uint32_t tint_rgba);
void kr_gl_overlay_blit_uv(unsigned tex_id, float x, float y, float w, float h,
                           float u0, float v0, float u1, float v1, uint32_t tint_rgba);
void kr_gl_window_to_virtual(int win_w, int win_h, float mx, float my, float *vx, float *vy);

#endif
