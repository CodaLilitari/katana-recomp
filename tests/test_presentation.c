/* Disc-free checks of the actual OpenGL window, independently of the
 * screenshot path. All pixels are from our own hidden SDL framebuffer.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_gl.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* There is no guest or texture memory in this fixture. A guest texture
 * fetch would be a test failure. Do not link the entire machine here. */
uint32_t kr_vram64_to_32(uint32_t offset) {
    (void)offset;
    abort();
}

enum { W = 640, H = 480, WINDOW = 800 };
static uint32_t pixels[W * H];
static uint8_t original[3 * W * H], captured[3 * W * H], again[3 * W * H];
static uint8_t screen[WINDOW * H * 3];

static void *load(const char *name) { return (void *)SDL_GL_GetProcAddress(name); }

static void present(int w, int h) {
    void (APIENTRY *bind)(GLenum, GLuint) = (void (APIENTRY *)(GLenum, GLuint))load("glBindFramebuffer");
    void (APIENTRY *read_pixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *) =
        (void (APIENTRY *)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *))load("glReadPixels");
    GLenum (APIENTRY *error)(void) = (GLenum (APIENTRY *)(void))load("glGetError");
    assert(bind && read_pixels && error);
    kr_gl_present(w, h);
    bind(GL_READ_FRAMEBUFFER, 0);
    read_pixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, screen);
    assert(error() == GL_NO_ERROR);
}

static void compare_window(void) {
    /* A sloped green edge has intermediate values to refine. The binary
     * red and blue edges already sit on local extrema and must not ring. */
    static const unsigned greens[] = {90, 100, 160, 143};
    for (int i = 0; i < W * H; ++i)
        pixels[i] = 0xff000000u | ((i % 7 == 0 ? 140u : 80u) << 16) |
                    greens[i % 4] << 8 | (i / W < 137 ? 210u : 83u);
    assert(kr_gl_render_argb(pixels, W, H));
    assert(kr_gl_read_rgb(original));
    kr_gl_refine(1);
    assert(kr_gl_read_rgb(captured));
    int middle = (75 * W + 5) * 3 + 1;
    assert(original[middle] == 100 && abs((int)captured[middle] - 95) <= 1);
    for (int i = 0; i < W * H; ++i) {
        assert(captured[i*3] == original[i*3] && captured[i*3 + 2] == original[i*3 + 2]);
        assert(captured[i*3 + 1] >= 90 && captured[i*3 + 1] <= 160);
    }
    present(WINDOW, H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < WINDOW; ++x) {
            int col = x - (WINDOW - W) / 2;
            for (int k = 0; k < 3; ++k) {
                int expect = col < 0 || col >= W ? 0 : captured[(y * W + col) * 3 + k];
                int actual = screen[((H - 1 - y) * WINDOW + x) * 3 + k];
                assert(abs(actual - expect) <= 1);
            }
        }
    assert(kr_gl_read_rgb(again) && !memcmp(captured, again, sizeof captured));
    kr_gl_refine(0);
    assert(kr_gl_read_rgb(again) && !memcmp(original, again, sizeof original));
}

/* One red column and one blue row in five. The average must be exactly
 * 1/5 at 5:1, or alternate 2/5 and 0 at 5:2. Missing even one row shows. */
static void reduction(int factor) {
    int w = W * factor / 5, h = H * factor / 5;
    for (int i = 0; i < W * H; ++i)
        pixels[i] = 0xff000000u | (i % 5 == 0 ? 0xff0000u : 0u) | (i / W % 5 == 0 ? 0xffu : 0u);
    kr_gl_refine(1);
    assert(kr_gl_render_argb(pixels, W, H));
    present(w, h);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        uint8_t *p = screen + 3 * ((h - 1 - y) * w + x);
        assert(abs(p[0] - (x % factor ? 0 : 51 * factor)) <= 1);
        assert(p[1] == 0);
        assert(abs(p[2] - (y % factor ? 0 : 51 * factor)) <= 1);
    }
}

/* Check the magnification itself, without the final contrast pass. Part
 * of the movie is a sharp edge next to a constant field. A previous frame
 * must never affect a hard cut or an immediate return to the original. */
static void video(void) {
    const unsigned width = W / 2u, height = H / 2u;
    for (unsigned i = 0; i < width * height; i++)
        pixels[i] = i % width < width / 2 ? 0xff202020u : 0xffe0e0e0u;
    kr_gl_refine(0);
    assert(kr_gl_render_argb(pixels, width, height) && kr_gl_read_rgb(original));
    kr_gl_refine(1);
    assert(kr_gl_render_argb(pixels, width, height));
    kr_gl_refine(0);
    assert(kr_gl_read_rgb(captured));
    int centre = 3 * ((H / 2) * W + W / 2);
    assert(captured[centre - 3] < original[centre - 3]);
    assert(captured[centre] > original[centre]);
    for (unsigned i = 0; i < sizeof captured; i++)
        assert(captured[i] >= 32 && captured[i] <= 224);
    kr_gl_refine(1);
    for (unsigned i = 0; i < width * height; i++) pixels[i] = 0xff6633ccu;
    assert(kr_gl_render_argb(pixels, width, height) && kr_gl_read_rgb(again));
    for (unsigned i = 0; i < sizeof again; i += 3)
        assert(again[i] == 102 && again[i + 1] == 51 && again[i + 2] == 204);
}

int main(void) {
    assert(SDL_Init(SDL_INIT_VIDEO));
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window *window = SDL_CreateWindow("Presentation test", WINDOW, H, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    assert(window);
    SDL_GLContext context = SDL_GL_CreateContext(window);
    assert(context && kr_gl_init(load, 1));
    compare_window();
    video();
    reduction(1);
    reduction(2);
    SDL_GL_DestroyContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    puts("Presentation tests passed");
    return 0;
}
