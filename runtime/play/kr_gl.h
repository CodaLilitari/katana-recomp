/* Live renderer for PowerVR2 render requests on OpenGL 3.3 core.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_GL_H
#define KR_GL_H

#include <stdint.h>

typedef struct {
    uint64_t frames, failed;            /* render requests drawn, and requests with no usable scene */
    uint64_t triangles, batches;        /* totals over all frames */
    uint64_t texture_decodes;           /* textures decoded or re-decoded after their memory changed */
    uint64_t dropped;                   /* triangles skipped: a vertex at or behind the eye plane */
    uint64_t unsupported;               /* triangles drawn without a feature: see docs/play.md */
    const char *last_error;             /* why the latest failed request had no scene */
} kr_gl_stats;

/* Resolve OpenGL entry points with load (a wrapper around SDL_GL_GetProcAddress) on the
 * current context and create the renderer. scale multiplies the internal resolution,
 * which is the game's tile grid (640 x 480 for most games). Returns 0 and prints the
 * reason on failure. */
int kr_gl_init(void *(*load)(const char *name), unsigned scale);

/* Tile-accelerator input, forwarded from the runtime's host hooks. */
void kr_gl_ta_begin(int continuation, uint32_t ol_base, uint32_t glob_tile_clip, uint32_t alloc_ctrl);
void kr_gl_ta_parameter(const uint32_t *data, unsigned count, unsigned list);
void kr_gl_pvr_write(uint32_t address, uint32_t value);

/* Draw the scene a render request selects into the internal frame. On failure the
 * previous frame stays. */
void kr_gl_render(int incomplete);

/* Copy the internal frame to the window (the default framebuffer), keeping its shape. */
void kr_gl_present(int window_width, int window_height);

/* Internal frame size, and its pixels as top-down 8-bit RGB (3 * width * height bytes). */
void kr_gl_size(unsigned *width, unsigned *height);
int kr_gl_read_rgb(uint8_t *rgb);

/* The kr_host frame_read hook: the game is about to read video memory from lo to hi, where a
 * render was drawn. Writes the frame drawn there, at the tile grid's size and in the frame
 * buffer's write format, as the console's renderer would have. */
void kr_gl_frame_read(uint32_t lo, uint32_t hi);

/* Diagnostic: while set, every render request lists on standard error the polygons that
 * cover internal-frame pixel (x, y) at scale 1, in drawing order, with their state
 * words. Negative coordinates turn it off. */
void kr_gl_probe(int x, int y);

const kr_gl_stats *kr_gl_statistics(void);

#endif
