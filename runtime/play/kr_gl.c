/* Live renderer: draws one PowerVR2 render request on the GPU (OpenGL 3.3 core).
 *
 * It takes the same inputs as the CPU preview in runtime/src (kr_raster.c), which stays
 * the reference: the recorded tile-accelerator parameters, the region array that picks
 * the submissions to draw, texture memory and the PowerVR2 registers at the render
 * request. kr_scene.c and kr_geometry.c turn those into triangles with their ISP/TSP
 * state; this file maps that state onto GPU state and one shader pair.
 *
 * How the PowerVR2 model maps:
 *   - Vertices arrive in screen space with q = 1/w. They are sent to the GPU as clip
 *     coordinates (x*w, y*w, 0, w), so colours and texture coordinates interpolate with
 *     perspective correction exactly as the hardware's plane equations do.
 *   - Depth is q itself: larger is nearer. The fragment shader writes q / (1 + q) to a
 *     32-bit float depth buffer, which keeps the ordering and the far-range precision.
 *   - Lists are drawn per pass in hardware order: opaque, punch-through, translucent. A
 *     tile visited twice by the region array is a second pass, with depth cleared when
 *     the region header asks.
 *   - Translucent polygons that the hardware would sort per pixel are sorted per
 *     triangle here (farthest first, submission order on ties). That is the main
 *     difference from the CPU reference.
 *   - Textures are decoded from texture memory with the runtime's own reader
 *     (kr_texture.c) into RGBA and cached; a hash of the source bytes, checked once per
 *     frame in use, catches uploads and movie frames. A texture pack's image, found by
 *     the decoded texture's digest, is drawn in its place, with mipmaps of its own.
 *
 * Not done yet, each counted in `unsupported`: modifier volumes, two-volume polygons
 * (area 0 only), the secondary accumulation buffer, "outside" user clipping, bump maps.
 *
 * Sources: Dreamcast/Dev.Box System Architecture (tile accelerator and CORE sections
 * 3.7.x, register descriptions in section 8.4); the CPU preview in this repository.
 * No code from other Dreamcast projects.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_gl.h"
#include "kr_present.h"
#include "kr_host.h"

#include "kr/kr.h"
#include "kr/kr_picture.h"
#include "kr/kr_state.h"
#include "kr/kr_texture.h"
#include "kr_geometry.h"
#include "kr_material.h"
#include "kr_raster.h"
#include "kr_scene.h"
#include "kr_sprite.h"
#include "kr_texpack.h"

#include <SDL3/SDL_opengl.h>

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* storage owned by the runtime core */
uint32_t *kr_holly_ptr(uint32_t phys);
uint8_t *kr_vram_ptr(void);

/* ---- OpenGL entry points ------------------------------------------------------------------------
 * Everything is resolved through the loader, including the OpenGL 1.1 calls, so the
 * program links against no OpenGL library. */

#define GL_API(X) \
    X(void, ActiveTexture, (GLenum)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(void, BindRenderbuffer, (GLenum, GLuint)) \
    X(void, BindSampler, (GLuint, GLuint)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, BindVertexArray, (GLuint)) \
    X(void, BlendFunc, (GLenum, GLenum)) \
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, Clear, (GLbitfield)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, ClearDepth, (GLdouble)) \
    X(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, CompileShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, DeleteTextures, (GLsizei, const GLuint *)) \
    X(void, DepthFunc, (GLenum)) \
    X(void, DepthMask, (GLboolean)) \
    X(void, Disable, (GLenum)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, Enable, (GLenum)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, FramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(void, GenBuffers, (GLsizei, GLuint *)) \
    X(void, GenerateMipmap, (GLenum)) \
    X(void, GenFramebuffers, (GLsizei, GLuint *)) \
    X(void, GenRenderbuffers, (GLsizei, GLuint *)) \
    X(void, GenSamplers, (GLsizei, GLuint *)) \
    X(void, GenTextures, (GLsizei, GLuint *)) \
    X(void, GenVertexArrays, (GLsizei, GLuint *)) \
    X(void, GetFloatv, (GLenum, GLfloat *)) \
    X(GLenum, GetError, (void)) \
    X(void, GetIntegerv, (GLenum, GLint *)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(const GLubyte *, GetString, (GLenum)) \
    X(const GLubyte *, GetStringi, (GLenum, GLuint)) \
    X(GLint, GetUniformLocation, (GLuint, const GLchar *)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, PixelStorei, (GLenum, GLint)) \
    X(void, Finish, (void)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    X(void, RenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, SamplerParameterf, (GLuint, GLenum, GLfloat)) \
    X(void, SamplerParameteri, (GLuint, GLenum, GLint)) \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, Uniform1f, (GLint, GLfloat)) \
    X(void, Uniform1i, (GLint, GLint)) \
    X(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, Uniform3f, (GLint, GLfloat, GLfloat, GLfloat)) \
    X(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, UseProgram, (GLuint)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei))

static struct {
#define X(ret, name, args) ret (APIENTRY *name) args;
    GL_API(X)
#undef X
} gl;

/* ---- shaders -------------------------------------------------------------------------------------- */

static const char vertex_source[] =
    "#version 330 core\n"
    "layout(location = 0) in vec3 a_position;\n"   /* x, y in pixels, q = 1/w */
    "layout(location = 1) in vec2 a_uv;\n"
    "layout(location = 2) in vec4 a_base;\n"       /* bytes B, G, R, A */
    "layout(location = 3) in vec4 a_offset;\n"
    "layout(location = 4) in vec4 a_rect;\n"       /* a sprite's texture rectangle: u, v low, then high */
    "uniform vec4 u_view;\n"                       /* 2/view_width, 2/height, position bias, what is beside the grid */
    "uniform vec2 u_uv_scale;\n"
    "out vec2 v_uv;\n"
    "out vec4 v_base;\n"
    "out vec4 v_offset;\n"
    "flat out vec4 v_rect;\n"
    "void main() {\n"
    "    float w = 1.0 / a_position.z;\n"
    "    vec2 p = vec2(a_position.x + u_view.w + u_view.z, a_position.y + u_view.z) * u_view.xy;\n"
    "    gl_Position = vec4((p.x - 1.0) * w, (1.0 - p.y) * w, 0.0, w);\n"
    "    v_uv = a_uv * u_uv_scale;\n"
    "    v_rect = a_rect * u_uv_scale.xyxy;\n"
    "    v_base = a_base.bgra;\n"
    "    v_offset = a_offset.bgra;\n"
    "}\n";

/* u_flags: 1 textured, 2 offset colour, 4 use vertex alpha, 8 ignore texture alpha,
 * 16 punch-through, 32 colour clamp. The order of operations follows kr_shade and
 * kr_fog in the CPU reference.
 *
 * v_rect, when its low u is not above its high u, is the texture rectangle of a sprite
 * drawn finer than the console draws (see add_sprite): its samples are kept half a texel inside it. */
static const char fragment_source[] =
    "#version 330 core\n"
    "in vec2 v_uv;\n"
    "in vec4 v_base;\n"
    "in vec4 v_offset;\n"
    "flat in vec4 v_rect;\n"
    "uniform sampler2D u_texture;\n"
    "uniform sampler2D u_fog_table;\n"
    "uniform int u_flags;\n"
    "uniform int u_shading;\n"
    "uniform int u_fog;\n"
    "uniform float u_alpha_ref;\n"
    "uniform vec3 u_fog_ram;\n"
    "uniform vec3 u_fog_vert;\n"
    "uniform float u_fog_density;\n"
    "uniform vec4 u_clamp_min;\n"
    "uniform vec4 u_clamp_max;\n"
    "out vec4 o_color;\n"
    "float fog_alpha(float q) {\n"
    "    float z = q * u_fog_density;\n"
    "    if (!(z > 1.0)) return texelFetch(u_fog_table, ivec2(0, 0), 0).r;\n"
    "    if (z >= 256.0) return texelFetch(u_fog_table, ivec2(127, 0), 0).g;\n"
    "    float e = clamp(floor(log2(z)), 0.0, 7.0);\n"
    "    float scaled = clamp((z / exp2(e) - 1.0) * 16.0, 0.0, 15.9999);\n"
    "    float bin = floor(scaled);\n"
    "    vec2 pair = texelFetch(u_fog_table, ivec2(int(e) * 16 + int(bin), 0), 0).rg;\n"
    "    return mix(pair.r, pair.g, scaled - bin);\n"
    "}\n"
    "void main() {\n"
    "    float q = gl_FragCoord.w;\n"
    "    vec4 base = v_base;\n"
    "    if ((u_flags & 4) == 0) base.a = 1.0;\n"
    "    vec4 c = base;\n"
    "    if ((u_flags & 1) != 0) {\n"
    "        vec2 dx = dFdx(v_uv), dy = dFdy(v_uv);\n"
    "        vec4 t;\n"
    "        if (v_rect.x <= v_rect.z) {\n"
    "            vec2 half_texel = 0.5 / vec2(textureSize(u_texture, 0));\n"
    "            vec2 low = v_rect.xy + half_texel;\n"
    "            t = textureGrad(u_texture, clamp(v_uv, low, max(v_rect.zw - half_texel, low)), dx, dy);\n"
    "        } else {\n"
    "            t = texture(u_texture, v_uv);\n"
    "        }\n"
    "        if ((u_flags & 8) != 0) t.a = 1.0;\n"
    "        if (u_shading == 0) c = t;\n"
    "        else if (u_shading == 1) c = vec4(base.rgb * t.rgb, t.a);\n"
    "        else if (u_shading == 2) c = vec4(mix(base.rgb, t.rgb, t.a), base.a);\n"
    "        else c = vec4(base.rgb * t.rgb, base.a * t.a);\n"
    "        if ((u_flags & 2) != 0) c.rgb = min(c.rgb + v_offset.rgb, vec3(1.0));\n"
    "    }\n"
    "    if ((u_flags & 16) != 0 && floor(c.a * 255.0 + 0.5) < u_alpha_ref) discard;\n"
    "    if ((u_flags & 32) != 0) c = clamp(c, u_clamp_min, u_clamp_max);\n"
    "    if (u_fog == 0) c.rgb = mix(c.rgb, u_fog_ram, fog_alpha(q));\n"
    "    else if (u_fog == 1) c.rgb = mix(c.rgb, u_fog_vert, v_offset.a);\n"
    "    else if (u_fog == 3) c = vec4(u_fog_ram, fog_alpha(q));\n"
    "    if ((u_flags & 16) != 0) c.a = 1.0;\n"
    "    o_color = c;\n"
    "    gl_FragDepth = q / (1.0 + q);\n"
    "}\n";

/* ---- state ------------------------------------------------------------------------------------------ */

#define MAX_TRIANGLES 131072u
#define MAX_PASSES 8u
#define LISTS 5u
#define TEXTURE_SLOTS 2048u          /* open addressing; a scene uses a few hundred at most */
#define TILE 32u

typedef struct {
    float x, y, q, u, v;
    uint32_t base, offset;
    float rect[4];          /* a sprite's texture rectangle above scale 1 (u, v low, u, v high); else 1, 1, 0, 0 */
} vertex;

typedef struct {
    kr_triangle tri;
    double key;             /* sort key for translucent polygons: mean q */
    unsigned next;          /* one-based chain within (segment, list); zero ends it */
} primitive;

typedef struct {
    unsigned first, count;                   /* vertices */
    uint32_t pcw, isp, tsp, tcw;
    unsigned list, clip, xmin, ymin, xmax, ymax;
    int sorted, background, depth_only, clear_depth;
} batch;

/* A frame the game may read back: where it went and in what format, and what drew it: a
 * digest of the lists and every register the reference renderer reads. It holds no pointer,
 * so that it is part of a save state. */
typedef struct {
    uint32_t lo, hi, stride, control;        /* where in video memory (32-bit path), FB_W_LINESTRIDE, FB_W_CTRL */
    uint32_t width, height;
    uint64_t age;                            /* zero: unused */
    uint64_t scene;                          /* digest of the lists drawn (scene_digest) */
    uint32_t region, param_cfg, isp_feed;    /* REGION_BASE, FPU_PARAM_CFG, ISP_FEED_CFG */
    uint32_t background_base, background_tag, background_depth, clip_x, clip_y, cull;
    uint32_t fog_ram, fog_vert, fog_density, clamp_max, clamp_min, text_control, pal_ram_ctrl;
    uint32_t alpha_ref, half_offset;
    uint32_t fog_table[128];
    uint32_t palette[1024];
} kept_frame;

typedef struct { kr_scene lists; void *held; } undigested_lists;
#define FRAMES 4

/* What is in one of the console's frame buffers. Most games have two, and show one while the next picture goes into the other. */
#define IMAGES 3
typedef struct {
    uint32_t at;                             /* where it is in video memory */
    uint64_t age;                            /* zero: unused */
    uint64_t render;                         /* the last one that drew into it, counted from 1 */
    GLuint fbo, color;
} image;

typedef struct {
    uint64_t key, hash, checked;             /* checked: frame number + 1 of the last hash */
    uint64_t decoded;                        /* frame number + 1 of the last decode */
    uint64_t digest;                         /* of the decoded texture, if known */
    GLuint id;
    unsigned width, height;
    float u_scale;
    int used, replaced;                      /* replaced: a pack's image, with mipmaps */
    int mipmaps;                             /* generated for the current original image */
    int dump_later;                          /* decoded again soon after the last time: dump it if it stays */
    int known, frame_copy;                   /* digest known; a copy of a frame read back */
    int pending;                             /* a pack's image is on its way */
    GLuint resident;                         /* shared by digest, independent of this slot's id */
    unsigned noted;                          /* use bits told to the use hook since the decode */
} texture;

static struct {
    int ready;
    unsigned scale, width, height;           /* internal frame: view_width x grid_height times scale */
    unsigned grid_width, grid_height;        /* the tile grid in pixels, 640 x 480 for most games */
    unsigned beside, view_width;             /* what the frame has at each side of the grid, in its pixels, and all of it */
    struct { unsigned width, height; } shape;       /* that the window is to have: 0, 0 is the picture's own */
    unsigned requested_msaa, samples;        /* multisample anti-aliasing sample count (0 = off) */
    kr_recorder *recorder;
    uint32_t alpha_ref, half_offset;

    GLuint program, vao, vbo, fbo, depth, fog_table, white;     /* fbo: of images[drawn] */
    GLuint msaa_fbo, msaa_color, msaa_depth;
    GLuint present_program, present_vao;
    GLint present_footprint;
    GLuint samplers[3][2][3][3];             /* [base / pack / filtered original][linear][wrap s][wrap t] */
    float surface_filter;                    /* original mipmapped surfaces only, off by default */
    float anisotropy;                        /* for the mipmapped ones: 1 is none */
    GLint u_view, u_uv_scale, u_flags, u_shading, u_fog, u_alpha_ref;
    GLint u_fog_ram, u_fog_vert, u_fog_density, u_clamp_min, u_clamp_max;

    primitive *items;
    unsigned count, capacity, segment;
    unsigned first[KR_MAX_SEGMENTS][LISTS], last[KR_MAX_SEGMENTS][LISTS];
    double cull;

    vertex *vertices;
    unsigned vertex_count, vertex_capacity;
    batch *batches;
    unsigned batch_count, batch_capacity;
    unsigned *order;
    unsigned order_capacity;

    texture textures[TEXTURE_SLOTS];
    kr_gl_texture_hooks hooks;
    kr_texture_source source;
    uint32_t *texels;
    size_t texel_capacity;

    kr_gl_stats stats;

    image images[IMAGES];
    uint64_t image_age;
    unsigned drawn, shown;                   /* the one drawn into last, and the one to be seen */
    unsigned part, parts, waited;            /* render(): how many parts have come, how many are expected, and pictures since */
    int put_off;                             /* render() has left out a picture from before a snapshot was loaded */
    int is_other;                            /* or draws one that was made for the window, */
    int cut_beside;                          /* or the game's own, which has not all that would be seen beside it */

    /* Frames the game may read back from video memory: for four places the render that went there last, and, if that was only
     * a part of a picture, in kept[FRAMES + i] the one before it. */
    kept_frame kept[2 * FRAMES];
    uint64_t kept_age;
    undigested_lists undigested[2 * FRAMES]; /* what kept[i].scene is still to be made from, if held */
    int no_parts;                            /* kr_gl_keep_parts */
    struct { uint32_t *argb; unsigned width, height; } read_back[2];   /* the last two it did, top down */
    unsigned read_backs;
    int probing;
    double probe_x, probe_y;

    /* Lazy 2D overlay pipeline (allocated only when a game registers overlays). */
    GLuint ov_prog, ov_vao, ov_vbo, ov_white;
    GLint ov_u_tint, ov_u_tex;
    GLuint ov_backup_fbo, ov_backup_tex;
    unsigned ov_backup_w, ov_backup_h;
    int ov_has_backup;
} g;

static uint32_t reg(uint32_t offset) { return *kr_holly_ptr(0x005F8000u + offset); }

const kr_gl_stats *kr_gl_statistics(void) { return &g.stats; }

void kr_gl_texture_hooks_set(const kr_gl_texture_hooks *hooks) {
    if (hooks) g.hooks = *hooks;
    else memset(&g.hooks, 0, sizeof g.hooks);
}

void kr_gl_size(unsigned *width, unsigned *height) {
    *width = g.width;
    *height = g.height;
}

/* ---- the picture's shape ------------------------------------------------------------------------ */

#define WIDEST 4u                            /* times as wide as high */

void kr_gl_shape(unsigned width, unsigned height) {
    if (width && height && width / height >= WIDEST) width = WIDEST, height = 1;
    g.shape.width = height ? width : 0;
    g.shape.height = width ? height : 0;
}

unsigned kr_gl_beside(unsigned width, unsigned height) {
    if (!g.shape.height) return 0;
    uint64_t wide = ((uint64_t)height * g.shape.width + g.shape.height / 2u) / g.shape.height;
    return wide > width ? (unsigned)(wide - width + 1u) / 2u : 0;
}

/* ---- pictures for the window alone (kr/kr_picture.h) ----------------------------------------------
 * What native code draws aside is recorded here, apart from what the game sees, and numbered. The next pictures that the game
 * begins are drawn as these, one for one. So for each that is on its way it is noted which one that is.
 *
 * The recorder has the last four, as many as a game has on their way that draws each picture in two parts. */

enum { NONE = -1, MISSED = -2, FROM_BEFORE = -3 };      /* in place of a number: the game draws no other; it would have, but was
                                                         * told that nobody would see it; and nobody knows (a snapshot) */
static struct {
    kr_recorder *recorder;                   /* made when it is needed */
    int open;                                /* one is being drawn */
    struct {
        int32_t next, waiting;               /* the number of the next one, and of the first that is for none yet */
        int32_t made, missing;               /* how many it was the last time, and how many of the game's there are none for now */
        int32_t kept;                        /* how often one was kept (kr_picture_keep) */
        unsigned beside[4];                  /* the shape that each was made for, by its number */
        struct differs {                     /* and what it has of its own (kr_picture_differs, kr_picture_leave_out) */
            enum { IN_NOTHING, IN_THIS, LEAVES_OUT } is;
            uint32_t across, down;           /* as the chip has them in FB_X_CLIP and FB_Y_CLIP */
            uint32_t palette[1024];
        } differs[4];
        struct noted { int32_t other; unsigned beside; } of[KR_PICTURES];       /* and what the game's own are, by theirs */
    } now;
} aside;

int kr_gl_picture_aside(int begins, int seen) {
    aside.open = 0;
    if (!begins) {
        aside.now.made = aside.now.next - aside.now.waiting;
        return 0;
    }
    aside.now.waiting = aside.now.next;      /* What is left of the last time is for nobody. */
    aside.now.missing = 0;
    if (!g.ready) return 0;
    if (!seen || (!aside.recorder && !(aside.recorder = kr_recorder_create()))) {
        aside.now.missing = aside.now.made ? aside.now.made : 1;
        return 0;
    }
    if (aside.now.next > INT32_MAX / 2) aside.now.next = aside.now.waiting = 0;
    return aside.open = 1;
}

static void pass_aside(int continuation, unsigned columns, unsigned rows, int presorted) {
    if (!aside.open) return;
    if (!continuation) {
        aside.now.differs[aside.now.next % 4].is = IN_NOTHING;
        aside.now.beside[aside.now.next++ % 4] = kr_gl_beside(columns * TILE, rows * TILE);
    }
    kr_scene_pass(aside.recorder, continuation, (uint32_t)aside.now.next - 1u, columns, rows, presorted);
}

void kr_gl_picture_differs(const uint32_t *palette, unsigned left, unsigned top, unsigned right, unsigned bottom) {
    if (!aside.open || aside.now.next == aside.now.waiting) return;
    struct differs *d = &aside.now.differs[(aside.now.next - 1) % 4];
    d->is = IN_THIS;
    d->across = (right & 2047u) << 16 | (left & 2047u);
    d->down = (bottom & 1023u) << 16 | (top & 1023u);
    memcpy(d->palette, palette, sizeof d->palette);
}
void kr_gl_picture_leave_out(void) {
    if (!aside.open) return;
    aside.now.differs[aside.now.next % 4].is = LEAVES_OUT;
    aside.now.beside[aside.now.next++ % 4] = 0;
}
/* What the last four have of their own; NULL for the game's pictures, and for one of before */
static const struct differs *what_differs(int32_t which) {
    return which >= 0 && aside.now.next - which <= 4 ? &aside.now.differs[which % 4] : NULL;
}

/* The one that was kept last, and which one that was. It stays the same if frames are played again. */
static struct { GLuint color, fbo; unsigned width, height; int32_t number; } keepsake = {.number = -1};

/* What was noted as the game began a picture. The window can have another shape since. */
static struct noted what_is(uint32_t region_base, unsigned width, unsigned height) {
    uint32_t key = region_base & ~KR_SCENE_KEY;
    struct noted n = {NONE, kr_gl_beside(width, height)};
    if (!(region_base & KR_SCENE_KEY) || key >= KR_PICTURES) return n;
    if (aside.now.of[key].other != FROM_BEFORE) return aside.now.of[key];
    n.other = FROM_BEFORE;
    return n;
}
/* The one to draw in place of the game's, if there is one as large */
static const kr_scene *the_other(int32_t which, const kr_scene *own) {
    const kr_scene *other = kr_scene_select(aside.recorder, NULL, 0, KR_SCENE_KEY | (uint32_t)which, 0, 0, 0, NULL);
    return other && other->width == own->width && other->height == own->height ? other : NULL;
}

/* In rewind checkpoints as they are, and in no snapshot: after one is loaded nobody knows how those would look that are on their
 * way (PUT_OFF in render). */
static size_t aside_size(void *user) { (void)user; return 0; }
static void aside_save(void *user, uint8_t *out) { (void)user; (void)out; }
static int aside_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    (void)in;
    if (size) return 0;
    for (unsigned i = 0; apply && i < KR_PICTURES; i++) aside.now.of[i].other = FROM_BEFORE;
    if (!apply) return 1;
    aside.now.waiting = aside.now.next;
    aside.now.missing = 0;
    keepsake.number = -1;
    return 1;
}
#define ASIDE_BYTES (sizeof aside.now + 1u + kr_scene_keep_size())
static void aside_keep(void *user, uint8_t *out) {
    (void)user;
    memcpy(out, &aside.now, sizeof aside.now);
    out[sizeof aside.now] = aside.recorder != NULL;
    if (aside.recorder) kr_scene_keep(aside.recorder, out + sizeof aside.now + 1);
}
static void aside_back(void *user, const uint8_t *in) {
    (void)user;
    memcpy(&aside.now, in, sizeof aside.now);
    if (in[sizeof aside.now]) kr_scene_back(aside.recorder, in + sizeof aside.now + 1);
}
static void aside_drop(void *user, const uint8_t *in) {
    (void)user;
    if (in[sizeof aside.now]) kr_scene_drop(aside.recorder, in + sizeof aside.now + 1);
}

/* ---- tile-accelerator input ------------------------------------------------------------------- */

void kr_gl_ta_begin(int continuation, uint32_t ol_base, uint32_t glob_tile_clip, uint32_t alloc_ctrl) {
    if (g.recorder) kr_scene_begin(g.recorder, continuation, ol_base, glob_tile_clip, alloc_ctrl);
}

void kr_gl_picture_pass(int continuation, uint32_t key, unsigned columns, unsigned rows, int presorted) {
    if (kr_aside) {
        pass_aside(continuation, columns, rows, presorted);
        return;
    }
    if (!continuation && key < KR_PICTURES) {
        struct noted n = {NONE, kr_gl_beside(columns * TILE, rows * TILE)};
        if (aside.now.waiting < aside.now.next) {
            n.other = aside.now.waiting++;
            n.beside = aside.now.beside[n.other % 4];
        } else if (aside.now.missing) {
            aside.now.missing--;
            n.other = MISSED;
        }
        aside.now.of[key] = n;
    }
    if (g.recorder) kr_scene_pass(g.recorder, continuation, key, columns, rows, presorted);
}

void kr_gl_ta_parameter(const uint32_t *data, unsigned count, unsigned list) {
    if (!kr_aside) kr_scene_submit(g.recorder, data, count, list);
    else if (aside.open) kr_scene_submit(aside.recorder, data, count, list);
}

/* The two reset values the hardware starts with, until the game writes its own. */
void kr_gl_pvr_write(uint32_t address, uint32_t value) {
    if (address == 0x005F811Cu) g.alpha_ref = value & 255u;
    if (address == 0x005F8080u) g.half_offset = value & 7u;
}

/* ---- set-up ----------------------------------------------------------------------------------------- */

static GLuint compile(GLenum type, const char *source) {
    GLuint shader = gl.CreateShader(type);
    gl.ShaderSource(shader, 1, &source, NULL);
    gl.CompileShader(shader);
    GLint ok = 0;
    gl.GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        gl.GetShaderInfoLog(shader, sizeof log, NULL, log);
        fprintf(stderr, "katana-recomp: shader compilation failed:\n%s\n", log);
        return 0;
    }
    return shader;
}

static GLuint target(GLuint id, GLenum internal, GLenum format, GLenum type, unsigned w, unsigned h) {
    if (!id) gl.GenTextures(1, &id);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, id);
    gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)internal, (GLsizei)w, (GLsizei)h, 0, format, type, NULL);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return id;
}

#include "kr_cinema_gl.h"

void kr_gl_finish(void) {
    if (gl.Finish) gl.Finish();
    if (cinema.width) cinema_release();
}

int kr_gl_hd_cinematics(unsigned lines) {
    if (!g.ready) return 0;
    int ok = cinema_init(lines);
    gl.UseProgram(g.program);
    return ok;
}

/* An image of the internal frame's size, all black */
static int make_image(image *m) {
    if (!m->fbo) gl.GenFramebuffers(1, &m->fbo);
    m->color = target(m->color, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, g.width, g.height);
    gl.BindFramebuffer(GL_FRAMEBUFFER, m->fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m->color, 0);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g.depth, 0);
    m->age = 0;
    GLenum status = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "katana-recomp: incomplete %u x %u framebuffer (status 0x%x, GL error 0x%x)\n",
                g.width, g.height, (unsigned)status, (unsigned)gl.GetError());
        return 0;
    }
    gl.Disable(GL_SCISSOR_TEST);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.ClearColor(0, 0, 0, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    return 1;
}

/* Size the internal frame for a tile grid of grid_width x grid_height pixels, and so many more at each side. */
static int resize(unsigned grid_width, unsigned grid_height, unsigned beside) {
    g.grid_width = grid_width;
    g.grid_height = grid_height;
    g.beside = beside;
    g.view_width = grid_width + 2u * beside;
    g.width = g.view_width * g.scale;
    g.height = grid_height * g.scale;
    g.depth = target(g.depth, GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, g.width, g.height);
    g.drawn = g.shown = g.part = g.parts = 0;
    for (unsigned i = 0; i < IMAGES; i++)                   /* the others as they are needed (image_for) */
        if ((!i || g.images[i].fbo) && !make_image(&g.images[i])) {
            fprintf(stderr, "katana-recomp: cannot create the %u x %u frame\n", g.width, g.height);
            return 0;
        }
    g.fbo = g.images[0].fbo;
    if (g.samples > 1) {
        if (!g.msaa_fbo) gl.GenFramebuffers(1, &g.msaa_fbo);
        if (!g.msaa_color) gl.GenRenderbuffers(1, &g.msaa_color);
        if (!g.msaa_depth) gl.GenRenderbuffers(1, &g.msaa_depth);
        gl.BindRenderbuffer(GL_RENDERBUFFER, g.msaa_color);
        gl.RenderbufferStorageMultisample(GL_RENDERBUFFER, (GLsizei)g.samples, GL_RGBA8, (GLsizei)g.width,
                                          (GLsizei)g.height);
        gl.BindRenderbuffer(GL_RENDERBUFFER, g.msaa_depth);
        gl.RenderbufferStorageMultisample(GL_RENDERBUFFER, (GLsizei)g.samples, GL_DEPTH_COMPONENT32F,
                                          (GLsizei)g.width, (GLsizei)g.height);
        gl.BindFramebuffer(GL_FRAMEBUFFER, g.msaa_fbo);
        gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g.msaa_color);
        gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g.msaa_depth);
        if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            fprintf(stderr, "katana-recomp: MSAA %ux framebuffer incomplete; falling back to no MSAA\n", g.samples);
            g.samples = 0;
        }
    }
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    gl.Viewport(0, 0, (GLsizei)g.width, (GLsizei)g.height);
    return 1;
}

void kr_gl_picture_keep(uint32_t to, int seen) {
    aside.now.kept++;
    const image *m = NULL;
    for (unsigned i = 0; i < IMAGES; i++)
        if (g.images[i].age && g.images[i].at == to) m = &g.images[i];
    if (!g.ready || !seen || !m) return;
    if (!keepsake.fbo) gl.GenFramebuffers(1, &keepsake.fbo);
    if (keepsake.width != g.width || keepsake.height != g.height) {
        keepsake.color = target(keepsake.color, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, g.width, g.height);
        keepsake.width = g.width;
        keepsake.height = g.height;
        gl.BindFramebuffer(GL_FRAMEBUFFER, keepsake.fbo);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, keepsake.color, 0);
    }
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, m->fbo);
    gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, keepsake.fbo);
    gl.Disable(GL_SCISSOR_TEST);
    GLint w = (GLint)g.width, h = (GLint)g.height;
    gl.BlitFramebuffer(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);    /* the top row first, as in a texture */
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, keepsake.color);
    gl.GenerateMipmap(GL_TEXTURE_2D);
    gl.BindTexture(GL_TEXTURE_2D, 0);
    keepsake.number = aside.now.kept;
}
int kr_gl_picture_is_kept(void) { return keepsake.number == aside.now.kept; }

void kr_gl_configure(unsigned msaa) { g.requested_msaa = msaa; }

void kr_gl_surface_filter(unsigned limit) { g.surface_filter = (float)limit; }

static void register_state(void);

int kr_gl_init(void *(*load)(const char *name), unsigned scale) {
    if (!load || scale < 1 || scale > 8) return 0;
#define X(ret, name, args) \
    gl.name = (ret (APIENTRY *) args)load("gl" #name); \
    if (!gl.name) { fprintf(stderr, "katana-recomp: OpenGL 3.3 is required (gl" #name " is missing)\n"); return 0; }
    GL_API(X)
#undef X

    GLuint vs = compile(GL_VERTEX_SHADER, vertex_source);
    GLuint fs = compile(GL_FRAGMENT_SHADER, fragment_source);
    if (!vs || !fs) return 0;
    g.program = gl.CreateProgram();
    gl.AttachShader(g.program, vs);
    gl.AttachShader(g.program, fs);
    gl.LinkProgram(g.program);
    GLint ok = 0;
    gl.GetProgramiv(g.program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        gl.GetProgramInfoLog(g.program, sizeof log, NULL, log);
        fprintf(stderr, "katana-recomp: shader link failed:\n%s\n", log);
        return 0;
    }
    gl.UseProgram(g.program);
    g.u_view = gl.GetUniformLocation(g.program, "u_view");
    g.u_uv_scale = gl.GetUniformLocation(g.program, "u_uv_scale");
    g.u_flags = gl.GetUniformLocation(g.program, "u_flags");
    g.u_shading = gl.GetUniformLocation(g.program, "u_shading");
    g.u_fog = gl.GetUniformLocation(g.program, "u_fog");
    g.u_alpha_ref = gl.GetUniformLocation(g.program, "u_alpha_ref");
    g.u_fog_ram = gl.GetUniformLocation(g.program, "u_fog_ram");
    g.u_fog_vert = gl.GetUniformLocation(g.program, "u_fog_vert");
    g.u_fog_density = gl.GetUniformLocation(g.program, "u_fog_density");
    g.u_clamp_min = gl.GetUniformLocation(g.program, "u_clamp_min");
    g.u_clamp_max = gl.GetUniformLocation(g.program, "u_clamp_max");
    gl.Uniform1i(gl.GetUniformLocation(g.program, "u_texture"), 0);
    gl.Uniform1i(gl.GetUniformLocation(g.program, "u_fog_table"), 1);

    gl.GenVertexArrays(1, &g.vao);
    gl.BindVertexArray(g.vao);
    gl.GenBuffers(1, &g.vbo);
    gl.BindBuffer(GL_ARRAY_BUFFER, g.vbo);
    /* A context and a linked shader do not ensure that even one triangle fits. On a
     * busy driver the first upload can fail, and drawing with no storage can then
     * crash in the driver. Check once, before the waiting room or the first scene. */
    static const vertex triangle[3] = {0};
    gl.BufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof triangle, triangle, GL_STREAM_DRAW);
    GLenum error = gl.GetError();
    if (error != GL_NO_ERROR) {
        fprintf(stderr, "katana-recomp: cannot prepare the first vertex buffer (GL error 0x%x)%s\n",
                (unsigned)error, error == GL_OUT_OF_MEMORY ? ", out of graphics memory" : "");
        return 0;
    }
    gl.EnableVertexAttribArray(0);
    gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(vertex), (const void *)offsetof(vertex, x));
    gl.EnableVertexAttribArray(1);
    gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(vertex), (const void *)offsetof(vertex, u));
    gl.EnableVertexAttribArray(2);
    gl.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(vertex), (const void *)offsetof(vertex, base));
    gl.EnableVertexAttribArray(3);
    gl.VertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(vertex), (const void *)offsetof(vertex, offset));
    gl.EnableVertexAttribArray(4);
    gl.VertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(vertex), (const void *)offsetof(vertex, rect));

    g.scale = scale;
    g.samples = 0;
    if (g.requested_msaa > 1) {
        GLint max_samples = 0;
        gl.GetIntegerv(0x8D57 /* GL_MAX_SAMPLES */, &max_samples);
        if (max_samples >= 2)
            g.samples = g.requested_msaa <= (unsigned)max_samples ? g.requested_msaa : (unsigned)max_samples;
    }
    if (!resize(640, 480, kr_gl_beside(640, 480))) return 0;

    g.fog_table = target(0, GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 128, 1);
    static const uint32_t white = 0xFFFFFFFFu;
    g.white = target(0, GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE, 1, 1);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_BGRA, GL_UNSIGNED_BYTE, &white);

    /* A pack's images have mipmaps: shrunk on screen they are filtered between levels. Seen at a
     * glancing angle (the ground ahead), filtering between levels alone blurs them far more
     * than the console's single level looked, so they are also filtered anisotropically, up
     * to 16 samples, where the driver can (GL 4.6, and an extension everywhere before it). */
    float anisotropy = 0;
    GLint extensions = 0;
    gl.GetIntegerv(0x821D /* GL_NUM_EXTENSIONS */, &extensions);
    for (GLint i = 0; i < extensions; i++) {
        const char *name = (const char *)gl.GetStringi(0x1F03 /* GL_EXTENSIONS */, (GLuint)i);
        if (name && (!strcmp(name, "GL_ARB_texture_filter_anisotropic") ||
                     !strcmp(name, "GL_EXT_texture_filter_anisotropic"))) {
            gl.GetFloatv(0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY */, &anisotropy);
            break;
        }
    }
    if (anisotropy > 16.0f) anisotropy = 16.0f;
    g.anisotropy = anisotropy > 1.0f ? anisotropy : 1.0f;
    static const GLint wraps[3] = {GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE};
    static const GLint shrink[2][2] = {{GL_NEAREST, GL_LINEAR}, {GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR}};
    if (g.surface_filter > g.anisotropy) g.surface_filter = g.anisotropy;
    for (unsigned m = 0; m < (g.surface_filter ? 3u : 2u); m++)
        for (unsigned f = 0; f < 2; f++)
            for (unsigned s = 0; s < 3; s++)
                for (unsigned t = 0; t < 3; t++) {
                    GLuint id;
                    gl.GenSamplers(1, &id);
                    gl.SamplerParameteri(id, GL_TEXTURE_MIN_FILTER, shrink[m != 0][f]);
                    gl.SamplerParameteri(id, GL_TEXTURE_MAG_FILTER, f ? GL_LINEAR : GL_NEAREST);
                    gl.SamplerParameteri(id, GL_TEXTURE_WRAP_S, wraps[s]);
                    gl.SamplerParameteri(id, GL_TEXTURE_WRAP_T, wraps[t]);
                    float limit = m == 2 ? g.surface_filter : g.anisotropy;
                    if (m && f && limit > 1.0f)
                        gl.SamplerParameterf(id, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, limit);
                    g.samplers[m][f][s][t] = id;
                }

    g.recorder = kr_recorder_create();
    if (!g.recorder) {
        fprintf(stderr, "katana-recomp: out of memory for the scene recorder\n");
        return 0;
    }
    g.alpha_ref = 255;
    g.half_offset = 7;
    for (unsigned i = 0; i < KR_PICTURES; i++) aside.now.of[i].other = NONE;
    register_state();
    g.ready = 1;
    char shape[32] = "";
    if (g.beside) snprintf(shape, sizeof shape, " (%u:%u)", g.shape.width, g.shape.height);
    fprintf(stderr, "katana-recomp: OpenGL %s on %s, %u x %u%s%s, %s %gx\n", (const char *)gl.GetString(GL_VERSION),
            (const char *)gl.GetString(GL_RENDERER), g.width, g.height, shape,
            g.samples == 8 ? " MSAA 8x" : g.samples == 4 ? " MSAA 4x" : g.samples == 2 ? " MSAA 2x" : "",
            "anisotropic filtering of pack images", (double)g.anisotropy);
    if (g.surface_filter)
        fprintf(stderr, "katana-recomp: surface filter: trilinear, %gx anisotropy on original mipmapped surfaces\n",
                (double)g.surface_filter);
    return 1;
}

/* ---- textures --------------------------------------------------------------------------------------- */

static uint64_t mix_hash(uint64_t h, const uint8_t *p, size_t n) {
    while (n >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ w) * UINT64_C(0x9E3779B97F4A7C15);
        h ^= h >> 29;
        p += 8;
        n -= 8;
    }
    while (n--) h = (h ^ *p++) * UINT64_C(0x100000001B3);
    return h;
}

/* Hash the texture's source bytes. Texture addresses are on the 64-bit bus, where
 * consecutive 32-bit words alternate between the two 4 MB banks, so a texture is one
 * contiguous slice of each bank in the runtime's 32-bit layout. The span runs from the
 * texture's base to the end of its largest level, which also covers a VQ code book. */
static uint64_t source_hash(uint32_t tsp, uint32_t tcw, unsigned w, unsigned h) {
    unsigned format = (tcw >> 27) & 7u;
    int linear = format != 5 && format != 6 && (tcw & (1u << 26));
    int mip = !linear && (tcw & (1u << 31));
    size_t texels = (size_t)w * h + (mip ? ((size_t)w * w + 8u) / 3u : 0);
    size_t bytes;
    if (tcw & (1u << 30)) bytes = 2048u + texels / 4u + 8u;
    else if (format == 5) bytes = texels / 2u + 8u;
    else if (format == 6) bytes = texels + 8u;
    else bytes = 2u * texels + 8u;

    size_t start = ((size_t)(tcw & 0x1FFFFFu) << 3) >> 1;      /* offset within each bank */
    size_t length = (bytes + 7u) / 8u * 4u;
    if (start >= 0x400000u) return 0;
    if (length > 0x400000u - start) length = 0x400000u - start;
    uint64_t hash = UINT64_C(0xCBF29CE484222325) ^ tsp;
    hash = mix_hash(hash, g.source.vram + start, length);
    hash = mix_hash(hash, g.source.vram + 0x400000u + start, length);
    if (format == 5 || format == 6) {
        unsigned first = format == 5 ? ((tcw >> 21) & 63u) << 4 : ((tcw >> 25) & 3u) << 8;
        unsigned n = format == 5 ? 16u : 256u;
        hash = mix_hash(hash ^ (g.source.pal_ram_ctrl & 3u), (const uint8_t *)(g.source.palette + first),
                        n * sizeof *g.source.palette);
    }
    return hash;
}

/* Decode a texture's largest level into g.texels as ARGB8888, top row first. */
static int decode(uint32_t tsp, uint32_t tcw, unsigned w, unsigned h) {
    size_t count = (size_t)w * h;
    if (count > g.texel_capacity) {
        uint32_t *texels = realloc(g.texels, count * sizeof *texels);
        if (!texels) return 0;
        g.texels = texels;
        g.texel_capacity = count;
    }
    for (unsigned v = 0; v < h; v++)
        for (unsigned u = 0; u < w; u++)
            if (!kr_texture_argb(&g.source, tsp, tcw, u, v, &g.texels[(size_t)v * w + u]))
                g.texels[(size_t)v * w + u] = 0;
    return 1;
}

/* Is the texture in g.texels a copy of a frame the game read back? Such a copy is whatever was
 * on screen at that moment: no use in a pack, which would match it only at that moment. */
static int frame_copy(unsigned w, unsigned h) {
    for (unsigned i = 0; i < 2u; i++)
        if (g.read_back[i].argb && kr_texpack_frame_copy(g.read_back[i].argb, g.read_back[i].width,
                                                         g.read_back[i].height, g.texels, w, h))
            return 1;
    return 0;
}

/* Give a texture its texels: decoded from texture memory, or a pack's image with mipmaps. */
static void upload(texture *t, const uint32_t *image, unsigned w, unsigned h, int replaced) {
    if (t->id && t->replaced != replaced) {         /* drop the levels of the image before */
        gl.DeleteTextures(1, &t->id);
        t->id = 0;
    }
    if (!t->id) gl.GenTextures(1, &t->id);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, t->id);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_BGRA, GL_UNSIGNED_BYTE, image);
    if (replaced) {
        gl.GenerateMipmap(GL_TEXTURE_2D);
        g.stats.texture_replacements++;
    }
    t->mipmaps = 0;
    t->replaced = replaced;
}

unsigned kr_gl_preload(const uint32_t *argb, unsigned w, unsigned h) {
    GLint limit = 0;
    gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);
    if (limit <= 0 || !argb || !w || !h || w > (unsigned)limit || h > (unsigned)limit) return 0;
    /* Report failure instead of handing out a name for an incomplete image. */
    if (gl.GetError() != GL_NO_ERROR) return 0;
    GLuint id = 0;
    gl.GenTextures(1, &id);
    if (!id) return 0;
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, id);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_BGRA, GL_UNSIGNED_BYTE, argb);
    gl.GenerateMipmap(GL_TEXTURE_2D);
    if (gl.GetError() == GL_NO_ERROR) return id;
    gl.DeleteTextures(1, &id);
    return 0;
}

void kr_gl_progress(int w, int h, float fraction) {
    if (w < 8 || h < 8) return;
    int length = w / 2, height = h / 144 + 2;
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.Disable(GL_SCISSOR_TEST);
    gl.ClearColor(.025f, .04f, .069f, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    gl.Enable(GL_SCISSOR_TEST);
    gl.Scissor(w/4, h/2, length, height);
    gl.ClearColor(.14f, .18f, .22f, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    gl.Scissor(w/4, h/2, (int)(length * fraction), height);
    gl.ClearColor(1.f, .74f, .26f, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    gl.Disable(GL_SCISSOR_TEST);
    gl.ClearColor(0, 0, 0, 1);
}

/* Returns the texture to bind for a polygon's TSP and TCW words, decoding or
 * re-decoding it when its source bytes changed. NULL if the layout is unsupported. */
static texture *lookup(uint32_t tsp, uint32_t tcw) {
    unsigned w, h;
    if (!kr_texture_extent(tsp, tcw, g.source.text_control, &w, &h)) return NULL;
    uint64_t key = (uint64_t)tcw | (uint64_t)(tsp & 0x3Fu) << 32 |
                   (uint64_t)(g.source.text_control & 31u) << 40 | UINT64_C(1) << 63;
    unsigned slot = (unsigned)((key * UINT64_C(0x9E3779B97F4A7C15)) >> 40) % TEXTURE_SLOTS;
    texture *t = NULL;
    for (unsigned i = 0; i < TEXTURE_SLOTS; i++) {
        texture *probe = &g.textures[(slot + i) % TEXTURE_SLOTS];
        if (!probe->used || probe->key == key) { t = probe; break; }
    }
    if (!t) {                                   /* table full: start again with an empty cache */
        for (unsigned i = 0; i < TEXTURE_SLOTS; i++)
            if (g.textures[i].id) gl.DeleteTextures(1, &g.textures[i].id);
        memset(g.textures, 0, sizeof g.textures);
        t = &g.textures[slot];
    }
    if (t->used && t->checked == g.stats.frames + 1) return t;

    uint64_t hash = source_hash(tsp, tcw, w, h);
    if (!t->used || t->hash != hash || !(t->id || t->resident)) {
        if (!decode(tsp, tcw, w, h)) return NULL;
        const uint32_t *image = g.texels;
        unsigned image_w = w, image_h = h;
        int replaced = 0, was_used = t->used;
        t->known = t->frame_copy = t->pending = 0;
        t->resident = 0;
        t->noted = 0;
        t->dump_later = 0;
        if (g.hooks.replace || g.hooks.resident || g.hooks.dump || g.hooks.use) {
            uint64_t digest = kr_texpack_digest(w, h, g.texels);
            unsigned rw = 0, rh = 0;
            int later = 0;
            if (g.hooks.resident) t->resident = g.hooks.resident(g.hooks.context, digest);
            const uint32_t *r = !t->resident && g.hooks.replace ?
                g.hooks.replace(g.hooks.context, digest, &rw, &rh, &later) : NULL;
            t->digest = digest;
            t->known = 1;
            if (t->resident) {
                g.stats.texture_replacements++;
            } else if (r && rw && rh) {
                image = r;
                image_w = rw;
                image_h = rh;
                replaced = 1;
            } else if (later) {                     /* drawn as it is until its image is in */
                t->pending = 1;
                g.stats.texture_waits++;
            } else if ((g.hooks.dump || g.hooks.use) && frame_copy(w, h)) {
                t->frame_copy = 1;
                g.stats.texture_frame_copies++;
            } else if (g.hooks.dump) {
                /* A texture decoded again within 30 render requests is a movie's or an
                 * animation's next frame, until it stays the same for a request. */
                t->dump_later = was_used && t->decoded && t->decoded + 30u > g.stats.frames + 1;
                if (!t->dump_later) g.hooks.dump(g.hooks.context, digest, w, h, g.texels);
            }
        }
        if (!t->resident) upload(t, image, image_w, image_h, replaced);
        t->decoded = g.stats.frames + 1;
        g.stats.texture_decodes++;
    } else if (t->pending && g.hooks.replace) {
        unsigned rw = 0, rh = 0;
        int later = 0;
        const uint32_t *r = g.hooks.replace(g.hooks.context, t->digest, &rw, &rh, &later);
        if (r && rw && rh) upload(t, r, rw, rh, 1);
        t->pending = !(r && rw && rh) && later;
    } else if (t->dump_later && g.hooks.dump) {
        t->dump_later = 0;                      /* it stayed: write it out now */
        if (decode(tsp, tcw, w, h)) g.hooks.dump(g.hooks.context, kr_texpack_digest(w, h, g.texels), w, h, g.texels);
    }
    t->used = 1;
    t->key = key;
    t->hash = hash;
    t->checked = g.stats.frames + 1;
    t->width = w;
    t->height = h;
    t->u_scale = (float)(8u << ((tsp >> 3) & 7u)) / (float)w;   /* a stride narrower than the nominal width */
    return t;
}

static void keep_frame(const kr_scene *scene);

/* ---- triangles ------------------------------------------------------------------------------------- */

static double signed_area(const kr_vertex *v) {
    return (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[1].y - v[0].y) * (v[2].x - v[0].x);
}

static int collect(void *context, const kr_triangle *tri) {
    (void)context;
    if (tri->list != 0 && tri->list != 2 && tri->list != 4) return 1;
    if (kr_culled(tri->isp, signed_area(tri->v), g.cull)) return 1;
    for (unsigned i = 0; i < 3; i++)
        if (!(tri->v[i].q > 0) || !isfinite(tri->v[i].q) || !isfinite(tri->v[i].x) || !isfinite(tri->v[i].y)) {
            g.stats.dropped++;
            return 1;
        }
    if (g.count == MAX_TRIANGLES) return 1;
    if (g.count == g.capacity) {
        unsigned n = g.capacity ? g.capacity * 2 : 4096;
        primitive *items = realloc(g.items, n * sizeof *items);
        if (!items) return 0;
        g.items = items;
        g.capacity = n;
    }
    primitive *item = &g.items[g.count++];
    item->tri = *tri;
    item->key = (tri->v[0].q + tri->v[1].q + tri->v[2].q) / 3.0;
    item->next = 0;
    unsigned *last = &g.last[g.segment][tri->list];
    if (*last) g.items[*last - 1].next = g.count;
    else g.first[g.segment][tri->list] = g.count;
    *last = g.count;
    if ((tri->tsp & (3u << 24)) || ((tri->pcw >> 16) & 3u) == 3u) g.stats.unsupported++;
    return 1;
}

static vertex *reserve_vertices(unsigned n) {
    if (g.vertex_count + n > g.vertex_capacity) {
        unsigned cap = g.vertex_capacity ? g.vertex_capacity * 2 : 65536;
        while (cap < g.vertex_count + n) cap *= 2;
        vertex *v = realloc(g.vertices, cap * sizeof *v);
        if (!v) return NULL;
        g.vertices = v;
        g.vertex_capacity = cap;
    }
    vertex *out = g.vertices + g.vertex_count;
    g.vertex_count += n;
    return out;
}

static batch *new_batch(void) {
    if (g.batch_count == g.batch_capacity) {
        unsigned cap = g.batch_capacity ? g.batch_capacity * 2 : 1024;
        batch *b = realloc(g.batches, cap * sizeof *b);
        if (!b) return NULL;
        g.batches = b;
        g.batch_capacity = cap;
    }
    batch *b = &g.batches[g.batch_count++];
    memset(b, 0, sizeof *b);
    b->first = g.vertex_count;
    return b;
}

static void put(vertex *out, const kr_vertex *v) {
    out->x = (float)v->x;
    out->y = (float)v->y;
    out->q = (float)v->q;
    out->u = (float)v->u;
    out->v = (float)v->v;
    out->base = v->base;
    out->offset = v->offset;
    out->rect[0] = out->rect[1] = 1.0f;       /* no rectangle */
    out->rect[2] = out->rect[3] = 0.0f;
}

/* A repeating texture looks the same when a triangle's coordinates all move by a whole
 * number of periods. Moving them next to zero keeps the single-precision interpolation
 * on the GPU as exact as the reference's for ground that tiles hundreds of times. */
static void uv_origin(const kr_triangle *t, double *du, double *dv) {
    *du = *dv = 0;
    if (!(t->pcw & 8u)) return;
    unsigned format = (t->tcw >> 27) & 7u;
    if (format != 5 && format != 6 && (t->tcw & (1u << 26)) && (t->tcw & (1u << 25))) return;   /* stride: period is not 1 */
    const kr_vertex *v = t->v;
    if (!(t->tsp & (1u << 16))) {
        double low = floor(fmin(v[0].u, fmin(v[1].u, v[2].u)));
        *du = (t->tsp & (1u << 18)) ? 2 * floor(low / 2) : low;       /* mirrored: period 2 */
    }
    if (!(t->tsp & (1u << 15))) {
        double low = floor(fmin(v[0].v, fmin(v[1].v, v[2].v)));
        *dv = (t->tsp & (1u << 17)) ? 2 * floor(low / 2) : low;
    }
}

#define ISP_STATE 0xFC000000u        /* depth mode and depth-write disable; culling is done here */
#define PCW_STATE 0x0003000Cu        /* user clip mode, texture, offset */

static int same_state(const batch *b, const kr_triangle *t) {
    return b->pcw == (t->pcw & PCW_STATE) && b->isp == (t->isp & ISP_STATE) && b->tsp == t->tsp &&
           b->tcw == t->tcw && b->xmin == t->xmin && b->ymin == t->ymin && b->xmax == t->xmax &&
           b->ymax == t->ymax;
}

static int by_depth(const void *left, const void *right) {
    unsigned a = *(const unsigned *)left, b = *(const unsigned *)right;
    double ka = g.items[a].key, kb = g.items[b].key;
    if (ka != kb) return ka < kb ? -1 : 1;
    return (a > b) - (a < b);                 /* submission order on ties */
}

void kr_gl_probe(int x, int y) {
    g.probing = x >= 0 && y >= 0;
    g.probe_x = x + 0.5;
    g.probe_y = y + 0.5;
}

/* Diagnostic: describe a triangle that covers the probed pixel, in drawing order. */
static void probe(const kr_triangle *t, unsigned segment, int sorted) {
    const kr_vertex *v = t->v;
    double area = signed_area(v);
    double w[3];
    for (unsigned k = 0; k < 3; k++) {
        const kr_vertex *a = &v[(k + 1) % 3], *b = &v[(k + 2) % 3];
        w[k] = ((a->x - g.probe_x) * (b->y - g.probe_y) - (a->y - g.probe_y) * (b->x - g.probe_x)) / area;
        if (!(w[k] >= 0)) return;
    }
    double q = w[0] * v[0].q + w[1] * v[1].q + w[2] * v[2].q;
    double u = (w[0] * v[0].q * v[0].u + w[1] * v[1].q * v[1].u + w[2] * v[2].q * v[2].u) / q;
    double tv = (w[0] * v[0].q * v[0].v + w[1] * v[1].q * v[1].v + w[2] * v[2].q * v[2].v) / q;
    unsigned tw = 0, th = 0;
    uint64_t digest = 0;                        /* a texture pack's name for it */
    if ((t->pcw & 8u) && kr_texture_extent(t->tsp, t->tcw, g.source.text_control, &tw, &th) &&
        decode(t->tsp, t->tcw, tw, th)) {
        digest = kr_texpack_digest(tw, th, g.texels);
        if (g.hooks.dump && !frame_copy(tw, th)) g.hooks.dump(g.hooks.context, digest, tw, th, g.texels);
    }
    fprintf(stderr, "katana-recomp: probe segment=%u list=%u%s pcw=%08x isp=%08x tsp=%08x tcw=%08x "
            "q=%.9g u=%.6f v=%.6f texture=%ux%u digest=%016llx base=%08x offset=%08x\n",
            segment, t->list, sorted ? " sorted" : "", t->pcw, t->isp, t->tsp, t->tcw, q, u, tv, tw, th,
            (unsigned long long)digest, v[2].base, v[2].offset);
}

/* A sprite above scale 1, or with smooth edges, covers exactly the pixels it covers at scale 1 (kr_sprite.h):
 * Demolition's menu text has slivers between letters, less than a pixel wide and zero
 * texels wide, that draw nothing at 640 x 480 and drew thin lines at twice that. Its
 * samples are also kept half a texel inside its texture rectangle, which its moved edges
 * could otherwise reach past. The rectangle comes from one triangle: a sprite's two
 * triangles share the diagonal between opposite corners, so each spans the whole of it.
 * So do polygons that are laid out like one: Demolition ends its pictures 0.4 of a pixel
 * early, and where two of them meet there was a thin line.
 * Returns 0 to leave the triangle as it is (no area to take planes from). */
static int add_sprite(const kr_triangle *t, vertex *out) {
    kr_sprite_corner in[3], moved[3];
    for (unsigned k = 0; k < 3; k++)
        in[k] = (kr_sprite_corner){t->v[k].x, t->v[k].y, t->v[k].q, out[k].u, out[k].v};
    if ((t->pcw >> 29) != 5u && !kr_sprite_is_laid_out(in)) return 0;
    int textured = (t->pcw & 8u) != 0;
    if (!kr_sprite_snap(in, (g.half_offset & 1u) ? 0.0 : 0.5, textured, moved)) return 0;
    if (textured) {
        float rect[4] = {fminf(out[0].u, fminf(out[1].u, out[2].u)), fminf(out[0].v, fminf(out[1].v, out[2].v)),
                         fmaxf(out[0].u, fmaxf(out[1].u, out[2].u)), fmaxf(out[0].v, fmaxf(out[1].v, out[2].v))};
        for (unsigned k = 0; k < 3; k++) memcpy(out[k].rect, rect, sizeof rect);
    }
    for (unsigned k = 0; k < 3; k++) {
        out[k].x = (float)moved[k].x;
        out[k].y = (float)moved[k].y;
        out[k].q = (float)moved[k].q;
        out[k].u = (float)moved[k].u;
        out[k].v = (float)moved[k].v;
    }
    return 1;
}

/* What has no texture and covers the game's picture from its left edge to its right one, as when the screen goes dark, covers what is
 * beside it as well. The game may count to its last column and not to the end of that. */
static void go_on_beside(vertex *corners) {
    float right = (float)g.grid_width, more = (float)g.beside;
    for (unsigned k = 0; k < 3; k++)
        if (corners[k].x != 0.0f && !(corners[k].x >= right - 1.0f && corners[k].x <= right)) return;
    for (unsigned k = 0; k < 3; k++) corners[k].x = corners[k].x == 0.0f ? -more : right + more;
}

/* Append one list of one segment to the frame's vertex and batch arrays. */
static int add_list(unsigned segment, unsigned list, int sorted, int depth_only) {
    unsigned n = 0;
    for (unsigned i = g.first[segment][list]; i; i = g.items[i - 1].next) n++;
    if (!n) return 1;
    if (n > g.order_capacity) {
        unsigned *order = realloc(g.order, n * sizeof *order);
        if (!order) return 0;
        g.order = order;
        g.order_capacity = n;
    }
    n = 0;
    for (unsigned i = g.first[segment][list]; i; i = g.items[i - 1].next) g.order[n++] = i - 1;
    if (sorted) qsort(g.order, n, sizeof *g.order, by_depth);

    batch *current = NULL;
    for (unsigned i = 0; i < n; i++) {
        const kr_triangle *t = &g.items[g.order[i]].tri;
        if (depth_only && (t->isp & (1u << 26))) { current = NULL; continue; }
        if (g.probing && !depth_only) probe(t, segment, sorted);
        if (!current || !same_state(current, t)) {
            current = new_batch();
            if (!current) return 0;
            current->pcw = t->pcw & PCW_STATE;
            current->isp = t->isp & ISP_STATE;
            current->tsp = t->tsp;
            current->tcw = t->tcw;
            current->list = list;
            current->clip = (t->pcw >> 16) & 3u;
            current->xmin = t->xmin; current->ymin = t->ymin;
            current->xmax = t->xmax; current->ymax = t->ymax;
            current->sorted = sorted;
            current->depth_only = depth_only;
        }
        vertex *out = reserve_vertices(3);
        if (!out) return 0;
        double du, dv;
        uv_origin(t, &du, &dv);
        for (unsigned k = 0; k < 3; k++) {
            put(out + k, &t->v[k]);
            out[k].u = (float)(t->v[k].u - du);
            out[k].v = (float)(t->v[k].v - dv);
        }
        if (g.scale > 1 || g.samples > 1) add_sprite(t, out);
        if (g.beside && !g.is_other && !(t->pcw & 8u)) go_on_beside(out);
        current->count += 3;
    }
    return 1;
}

/* The background is a plane through three vertices, drawn over the whole screen with
 * no edge tests. Evaluate it at the four screen corners: q is linear in screen space,
 * and everything else is perspective-interpolated, as the reference does per pixel. */
static int add_background(const kr_triangle *plane, unsigned width, unsigned height) {
    const kr_vertex *v = plane->v;
    double area = signed_area(v);
    if (!isfinite(area) || area == 0) return 0;
    kr_vertex corner[4];
    for (unsigned i = 0; i < 4; i++) {
        double x = i & 1 ? (double)width + g.beside : -(double)g.beside, y = (i & 2) ? height : 0;
        double wb = ((x - v[0].x) * (v[2].y - v[0].y) - (y - v[0].y) * (v[2].x - v[0].x)) / area;
        double wc = ((v[1].x - v[0].x) * (y - v[0].y) - (v[1].y - v[0].y) * (x - v[0].x)) / area;
        double w[3] = {1 - wb - wc, wb, wc};
        double q = w[0] * v[0].q + w[1] * v[1].q + w[2] * v[2].q;
        if (!(q > 0) || !isfinite(q)) return 0;
        kr_vertex *c = &corner[i];
        memset(c, 0, sizeof *c);
        c->x = x; c->y = y; c->q = q;
        for (unsigned k = 0; k < 3; k++) {
            double p = w[k] * v[k].q / q;
            c->u += p * v[k].u;
            c->v += p * v[k].v;
        }
        for (unsigned shift = 0; shift < 32; shift += 8) {
            double b = 0, o = 0;
            for (unsigned k = 0; k < 3; k++) {
                double p = (plane->pcw & 2u) ? w[k] * v[k].q / q : (k == 2);
                b += p * ((v[k].base >> shift) & 255u);
                o += p * ((v[k].offset >> shift) & 255u);
            }
            c->base |= (uint32_t)(b < 0 ? 0 : b > 255 ? 255 : b + 0.5) << shift;
            c->offset |= (uint32_t)(o < 0 ? 0 : o > 255 ? 255 : o + 0.5) << shift;
        }
    }
    batch *b = new_batch();
    vertex *out = reserve_vertices(6);
    if (!b || !out) return 0;
    static const unsigned quad[6] = {0, 1, 2, 2, 1, 3};
    for (unsigned k = 0; k < 6; k++) put(out + k, &corner[quad[k]]);
    b->count = 6;
    b->pcw = plane->pcw & PCW_STATE;
    b->tsp = plane->tsp;
    b->tcw = (plane->pcw & 8u) ? plane->tcw : 0;
    b->background = 1;
    b->xmax = 63; b->ymax = 15;
    return 1;
}

/* ---- drawing ---------------------------------------------------------------------------------------- */

static void rgb(GLint location, uint32_t color) {
    gl.Uniform3f(location, (float)((color >> 16) & 255u) / 255.0f, (float)((color >> 8) & 255u) / 255.0f,
                 (float)(color & 255u) / 255.0f);
}

static void argb(GLint location, uint32_t color) {
    gl.Uniform4f(location, (float)((color >> 16) & 255u) / 255.0f, (float)((color >> 8) & 255u) / 255.0f,
                 (float)(color & 255u) / 255.0f, (float)(color >> 24) / 255.0f);
}

static GLenum blend_factor(unsigned mode, int source) {
    switch (mode) {
    case 0: return GL_ZERO;
    case 1: return GL_ONE;
    case 2: return source ? GL_DST_COLOR : GL_SRC_COLOR;                    /* the other input */
    case 3: return source ? GL_ONE_MINUS_DST_COLOR : GL_ONE_MINUS_SRC_COLOR;
    case 4: return GL_SRC_ALPHA;
    case 5: return GL_ONE_MINUS_SRC_ALPHA;
    case 6: return GL_DST_ALPHA;
    default: return GL_ONE_MINUS_DST_ALPHA;
    }
}

/* A texture format's name in a dump's list of uses (kr_texpack.h). */
static void format_name(char out[KR_TEXPACK_FORMAT_MAX], uint32_t tcw) {
    static const char *const formats[8] = {"1555", "565", "4444", "yuv422", "bump", "pal4", "pal8", "reserved"};
    static const char *const palettes[4] = {"1555", "565", "4444", "8888"};
    unsigned format = (tcw >> 27) & 7u;
    const char *vq = (tcw & (1u << 30)) ? "-vq" : "";
    if (format == 5 || format == 6)
        snprintf(out, KR_TEXPACK_FORMAT_MAX, "%s-%s%s", formats[format], palettes[g.source.pal_ram_ctrl & 3u], vq);
    else
        snprintf(out, KR_TEXPACK_FORMAT_MAX, "%s%s", formats[format], vq);
}

/* Tell the use hook how a batch draws its texture, if that adds to what it was told. */
static void note_use(texture *t, const batch *b) {
    unsigned wrap_u = (b->tsp & (1u << 16)) ? KR_TEXPACK_CLAMP : (b->tsp & (1u << 18)) ? KR_TEXPACK_MIRROR
                                                                                     : KR_TEXPACK_REPEAT;
    unsigned wrap_v = (b->tsp & (1u << 15)) ? KR_TEXPACK_CLAMP : (b->tsp & (1u << 17)) ? KR_TEXPACK_MIRROR
                                                                                     : KR_TEXPACK_REPEAT;
    unsigned list = b->list == 4 ? KR_TEXPACK_PUNCH_THROUGH : b->list == 2 ? KR_TEXPACK_TRANSLUCENT : KR_TEXPACK_OPAQUE;
    unsigned filter = ((b->tsp >> 13) & 3u) ? KR_TEXPACK_FILTERED : KR_TEXPACK_POINT;
    /* Alpha is seen unless the polygon ignores it, or draws on the opaque list with an
     * instruction other than "decal alpha" (which blends the texture by it). */
    unsigned alpha = !(b->tsp & (1u << 19)) && (b->list != 0 || ((b->tsp >> 6) & 3u) == 2u);
    unsigned bits = wrap_u | wrap_v << 3 | list << 6 | filter << 9 | alpha << 11;
    if ((t->noted | bits) == t->noted) return;
    t->noted |= bits;
    kr_texpack_use use = {.digest = t->digest, .width = t->width, .height = t->height, .wrap_u = wrap_u,
                          .wrap_v = wrap_v, .lists = list, .filters = filter, .alpha = alpha};
    format_name(use.format, b->tcw);
    g.hooks.use(g.hooks.context, &use);
}

/* Only inside these pixels of the tile grid, both ends included, and what is beside it if they go up to there and it is to be seen.
 * Returns 0 if that is nothing. */
static int only_inside(unsigned x0, unsigned y0, unsigned x1, unsigned y1) {
    if (x0 > x1 || y0 > y1) return 0;
    GLint sx0 = x0 == 0 && !g.cut_beside ? 0 : (GLint)((x0 + g.beside) * g.scale);
    GLint sx1 = x1 >= g.grid_width - 1 && !g.cut_beside ? (GLint)g.width : (GLint)((x1 + 1 + g.beside) * g.scale);
    if (sx1 <= sx0) return 0;
    gl.Scissor(sx0, (GLint)(g.height - (y1 + 1) * g.scale),
               (GLsizei)(sx1 - sx0), (GLsizei)((y1 - y0 + 1) * g.scale));
    return 1;
}

/* Filter only an unambiguous movie quad. Its geometry, modulation, scissor
 * and position in the draw list stay the game's, including in a wide view.
 * The CPU renderer and the frame kept for readback never see these pixels. */
static const batch *movie_surface(void) {
    const batch *film = NULL;
    unsigned w = 0, h = 0;
    for (unsigned i = 0; i < g.batch_count; i++) {
        const batch *b = &g.batches[i];
        if (b->count != 6 || b->list || b->background || b->depth_only ||
            !(b->pcw & 8u) || (b->tcw & 0xfe000000u) != 0x1e000000u) continue;
        unsigned stride, rows;
        if (!kr_texture_extent(b->tsp, b->tcw, g.source.text_control, &stride, &rows)) continue;
        kr_cinema_corner p[6];
        for (unsigned j = 0; j < 6; j++) {
            const vertex *v = &g.vertices[b->first + j];
            p[j] = (kr_cinema_corner){v->x, v->y, v->q, v->u * (8u << ((b->tsp >> 3) & 7u)),
                                      v->v * (8u << (b->tsp & 7u))};
        }
        unsigned active = kr_cinema_rows(b->tsp, b->tcw, stride, rows, p);
        if (!active) continue;
        if (film) return NULL;
        film = b;
        w = stride;
        h = active;
    }
    if (!film || !cinema_reserve(w, h) ||
        !kr_cinema_copy(cinema.incoming, g.source.vram, g.source.vram_size, film->tcw, w, h)) return NULL;
    int result = cinema_frame();
    if (result == 2) g.stats.cinema_frames++;
    return result ? film : NULL;
}

static void draw(const batch *b, const batch *film, unsigned fb_x0, unsigned fb_y0, unsigned fb_x1, unsigned fb_y1) {
    static const GLenum depth_func[8] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL,
                                         GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    if (b->clear_depth) {
        gl.Scissor(0, 0, (GLsizei)g.width, (GLsizei)g.height);
        gl.DepthMask(GL_TRUE);
        gl.Clear(GL_DEPTH_BUFFER_BIT);
        return;
    }
    if (!b->count) return;

    /* Framebuffer clip, narrowed by an "inside" user clip given in tiles. */
    unsigned x0 = fb_x0, y0 = fb_y0, x1 = fb_x1, y1 = fb_y1;      /* inclusive */
    if (b->clip == 2) {
        if (b->xmin * TILE > x0) x0 = b->xmin * TILE;
        if (b->ymin * TILE > y0) y0 = b->ymin * TILE;
        if (b->xmax * TILE + TILE - 1 < x1) x1 = b->xmax * TILE + TILE - 1;
        if (b->ymax * TILE + TILE - 1 < y1) y1 = b->ymax * TILE + TILE - 1;
    }
    if (!only_inside(x0, y0, x1, y1)) return;

    int flags = 0;
    float u_scale = 1.0f, v_scale = 1.0f;
    GLuint id = g.white, sampler = g.samplers[0][0][2][2];
    if (b->pcw & 8u) {
        int is_kept = g.is_other && (b->tcw & KR_PICTURE_KEPT) == KR_PICTURE_KEPT && keepsake.color;
        texture *t = b == film || is_kept ? NULL : lookup(b->tsp, b->tcw);
        if (t && t->known && !t->frame_copy && !t->dump_later && g.hooks.use) note_use(t, b);   /* listed once dumped */
        if (b == film) {
            id = cinema.rgb;
            sampler = g.samplers[0][1][2][2];
            u_scale = (float)(8u << ((b->tsp >> 3) & 7u)) / cinema.width;
            v_scale = (float)(8u << (b->tsp & 7u)) / cinema.height;
            g.stats.cinema_draws++;
        } else if (is_kept) {
            id = keepsake.color;
            sampler = g.samplers[1][1][2][2];
        } else if (t) {
            unsigned format = (b->tcw >> 27) & 7u, filter = (b->tsp >> 13) & 3u;
            int mip = (b->tcw >> 31) && (format == 5 || format == 6 || !(b->tcw & (1u << 26)));
            int linear = filter == 1 || (filter >= 2 && mip);
            unsigned s = (b->tsp & (1u << 16)) ? 2u : (b->tsp & (1u << 18)) ? 1u : 0u;
            unsigned v = (b->tsp & (1u << 15)) ? 2u : (b->tsp & (1u << 17)) ? 1u : 0u;
            id = t->resident ? t->resident : t->id;
            unsigned bank = t->resident || t->replaced;
            /* Only the opaque list, with a game-requested mip chain and smooth sampling.
             * Generate new levels once per upload from the same decoded base image.
             * Other draws using this texture still use its ordinary base-level sampler. */
            if (g.surface_filter && !bank && b->list == 0 && mip && linear && format != 3) {
                if (!t->mipmaps) {
                    gl.ActiveTexture(GL_TEXTURE0);
                    gl.BindTexture(GL_TEXTURE_2D, id);
                    gl.GenerateMipmap(GL_TEXTURE_2D);
                    t->mipmaps = 1;
                    g.stats.surface_images++;
                }
                g.stats.surface_batches++;
                bank = 2;
            }
            sampler = g.samplers[bank][linear][s][v];
            u_scale = t->u_scale;
        }
        flags |= 1;
        if (b->pcw & 4u) flags |= 2;
        if (b->tsp & (1u << 19)) flags |= 8;
    }
    if (b->tsp & (1u << 20)) flags |= 4;
    if (b->list == 4) flags |= 16;
    if (b->tsp & (1u << 21)) flags |= 32;
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, id);
    gl.BindSampler(0, sampler);
    gl.Uniform1i(g.u_flags, flags);
    gl.Uniform1i(g.u_shading, (GLint)((b->tsp >> 6) & 3u));
    gl.Uniform1i(g.u_fog, (GLint)((b->tsp >> 22) & 3u));
    gl.Uniform2f(g.u_uv_scale, u_scale, v_scale);

    if (b->background) {
        gl.BlendFunc(GL_ONE, GL_ZERO);
        gl.DepthFunc(GL_ALWAYS);
        gl.DepthMask(GL_FALSE);
    } else {
        /* Punch-through and hardware-sorted translucent polygons test against what is
         * already there with "nearer or equal"; other lists use the polygon's own mode. */
        if (b->list == 4) gl.BlendFunc(GL_ONE, GL_ZERO);
        else gl.BlendFunc(blend_factor(b->tsp >> 29, 1), blend_factor((b->tsp >> 26) & 7u, 0));
        gl.DepthFunc(b->list == 4 || b->sorted ? GL_GEQUAL : depth_func[b->isp >> 29]);
        /* Sorted fragments all reach the accumulation buffer, so their own depth must
         * not hide each other; a depth-only pass afterwards records it for later passes. */
        gl.DepthMask(b->sorted && !b->depth_only ? GL_FALSE : !(b->isp & (1u << 26)));
    }
    GLboolean colour = b->depth_only ? GL_FALSE : GL_TRUE;
    gl.ColorMask(colour, colour, colour, colour);
    gl.DrawArrays(GL_TRIANGLES, (GLint)b->first, (GLsizei)b->count);
    g.stats.batches++;
}

static void fail(const char *why) {
    cinema_reset();
    g.stats.failed++;
    g.stats.last_error = why;
}

/* The frame buffer's clip (FB_X_CLIP and FB_Y_CLIP): nothing is written outside it, both ends included. */
typedef struct { unsigned x0, y0, x1, y1; } rectangle;
static rectangle clip_of(uint32_t x, uint32_t y, unsigned width, unsigned height) {
    rectangle r = {x & 2047u, y & 1023u, (x >> 16) & 2047u, (y >> 16) & 1023u};
    if (r.x1 > width - 1) r.x1 = width - 1;
    if (r.y1 > height - 1) r.y1 = height - 1;
    return r;
}
static int covers(rectangle r, unsigned width, unsigned height) {
    return !r.x0 && !r.y0 && r.x1 == width - 1 && r.y1 == height - 1;
}

/* The image for a frame buffer: the one that is there already, or the oldest that nobody sees */
static image *image_for(uint32_t at, int *is_new) {
    unsigned slot = IMAGES;
    *is_new = 0;
    for (unsigned i = 0; i < IMAGES; i++)
        if (g.images[i].age && g.images[i].at == at) return &g.images[i];
    for (unsigned i = 0; i < IMAGES; i++)
        if ((i != g.shown || !g.images[i].age) && (slot == IMAGES || g.images[i].age < g.images[slot].age)) slot = i;
    image *m = &g.images[slot];
    *is_new = 1;
    if (!m->fbo && !make_image(m)) return NULL;
    m->at = at;
    return m;
}

enum { UNSEEN, SEEN, PUT_OFF };             /* for whom a render is: only for what the game reads back, for the window, or for that at last */
static void render(int incomplete, int how);
void kr_gl_render(int incomplete) { render(incomplete, SEEN); }
void kr_gl_render_quietly(int incomplete) { render(incomplete, UNSEEN); }

static void render(int incomplete, int how) {
    if (!g.ready) return;
    g.put_off = 0;
    uint8_t *vram = kr_vram_ptr();
    const char *error = NULL;
    const kr_scene *scene = kr_scene_select(g.recorder, vram, 8u << 20, reg(0x2C), reg(0x7C), reg(0x98),
                                            incomplete, &error);
    if (!scene) { fail(error ? error : "no_scene"); return; }
    if (scene->width > 1280 || scene->height > 480) { fail("tile_grid"); return; }
    /* What the game can see of a render is kept before any drawing, so that it does not
     * depend on the GPU, and a frame played again unseen (a rollback) keeps it too. */
    if (how != PUT_OFF) keep_frame(scene);
    if (how == UNSEEN) { cinema_reset(); return; }
    struct noted is = what_is(reg(0x2C), scene->width, scene->height);
    const struct differs *own = what_differs(is.other);
    if (own && own->is == LEAVES_OUT) { cinema_reset(); return; }
    const kr_scene *other = is.other >= 0 ? the_other(is.other, scene) : NULL;
    if (!other || (own && own->is != IN_THIS)) own = NULL;
    if (is.other >= 0 && !other) is.beside = kr_gl_beside(scene->width, scene->height);
    if (is.other == FROM_BEFORE && is.beside && how == SEEN) {
        g.put_off = 1;                      /* What is shown stays for that long, or until it turns out that nothing else comes. */
        return;
    }
    g.is_other = other != NULL;
    g.cut_beside = !other && (is.other >= 0 || is.other == MISSED);
    g.stats.other_pictures += (uint64_t)g.is_other;
    g.stats.missed_pictures += (uint64_t)g.cut_beside;
    if (other) scene = other;
    if ((scene->width != g.grid_width || scene->height != g.grid_height || is.beside != g.beside) &&
        !resize(scene->width, scene->height, is.beside)) { fail("frame_size"); return; }

    g.source = (kr_texture_source){vram, 8u << 20, own ? own->palette : kr_holly_ptr(0x005F9000u), 1024, reg(0xE4), reg(0x108)};
    uint32_t cull_bits = reg(0x78) & 0x7FFFFFFFu, depth_bits = reg(0x88) & 0xFFFFFFF0u;
    g.cull = (cull_bits & 0x7F800000u) == 0x7F800000u ? 0 : kr_bits_f(cull_bits);
    double background_q = (depth_bits & 0x7F800000u) == 0x7F800000u ? 0 : kr_bits_f(depth_bits);
    if (!(background_q >= 0)) background_q = 0;

    /* Decode every segment once, chaining triangles by segment and list. */
    g.count = g.vertex_count = g.batch_count = 0;
    memset(g.first, 0, sizeof g.first);
    memset(g.last, 0, sizeof g.last);
    for (unsigned i = 0; i < scene->segment_count; i++) {
        kr_geometry_stats stats;
        g.segment = i;
        if (!kr_decode_segment(&scene->segments[i], collect, NULL, &stats)) { fail("decode"); return; }
        g.stats.unsupported += stats.modifiers + stats.dual;
    }

    /* The k-th region header for a tile belongs to pass k. Each pass draws, per list,
     * the segment most of its tiles point at. */
    static unsigned char visits[64 * 16];
    struct {
        unsigned tiles, clear_z, presort, votes[LISTS][KR_MAX_SEGMENTS];
    } pass[MAX_PASSES];
    memset(visits, 0, sizeof visits);
    memset(pass, 0, sizeof pass);
    unsigned passes = 0;
    for (size_t i = 0; i < scene->region_count; i++) {
        const kr_region *r = &scene->regions[i];
        if (r->x >= 64 || r->y >= 16) continue;
        unsigned k = visits[r->y * 64u + r->x]++;
        if (k >= MAX_PASSES) continue;
        if (k + 1 > passes) passes = k + 1;
        pass[k].tiles++;
        pass[k].clear_z += r->clear_z;
        pass[k].presort += r->presort;
        for (unsigned list = 0; list < LISTS; list++)
            if (r->segment[list] != KR_NO_SEGMENT && r->segment[list] < KR_MAX_SEGMENTS)
                pass[k].votes[list][r->segment[list]]++;
    }

    kr_triangle plane;
    uint32_t tag = reg(0x8C);
    int have_plane = tag && kr_decode_background(vram, 8u << 20, reg(0x20), tag, &plane) &&
                     add_background(&plane, scene->width, scene->height);

    static const unsigned order[3] = {0, 4, 2};
    for (unsigned k = 0; k < passes; k++) {
        if (k && 2 * pass[k].clear_z > pass[k].tiles) {
            batch *b = new_batch();
            if (!b) { fail("allocation"); return; }
            b->clear_depth = 1;
        }
        int sorted = 2 * pass[k].presort <= pass[k].tiles;
        for (unsigned n = 0; n < 3; n++) {
            unsigned list = order[n], best = KR_NO_SEGMENT, most = 0;
            for (unsigned s = 0; s < scene->segment_count; s++)
                if (pass[k].votes[list][s] > most) { most = pass[k].votes[list][s]; best = s; }
            if (best == KR_NO_SEGMENT) continue;
            int sort_this = list == 2 && sorted;
            if (!add_list(best, list, sort_this, 0)) { fail("allocation"); return; }
            if (sort_this && k + 1 < passes && !add_list(best, list, 1, 1)) { fail("allocation"); return; }
        }
    }

    /* A picture can come in parts. Of four views Demolition draws the upper two with one render and the lower two with
     * another, which only writes inside its clip. What is outside stays as it was in that frame buffer, and the console
     * shows neither before both are there. That another part follows cannot be seen from the first one. So a picture is
     * expected to have as many as the last one had, and until then that one stays in the window. */
    rectangle clip = clip_of(own ? own->across : reg(0x68), own ? own->down : reg(0x6C), g.grid_width, g.grid_height);
    if (g.beside) {                         /* A game may leave out its last column, which then would not be at the edge. */
        if (clip.x1 + 2u >= g.grid_width) clip.x1 = g.grid_width - 1u;
        if (clip.y1 + 2u >= g.grid_height) clip.y1 = g.grid_height - 1u;
    }
    int all = covers(clip, g.grid_width, g.grid_height), is_new;
    uint32_t at = reg(0x60) & 0x007FFFFFu;
    if (all || !g.part || at != g.images[g.drawn].at) {
        g.parts = g.part;
        g.part = 0;
    }
    image *to = image_for(at, &is_new);
    if (!to) { fail("frame_size"); return; }
    to->age = ++g.image_age;
    g.drawn = (unsigned)(to - g.images);
    g.fbo = to->fbo;
    if (++g.part >= g.parts) g.shown = g.drawn;
    g.waited = 0;

    /* Draw. */
    const batch *film = cinema.lines ? movie_surface() : NULL;
    if (!film) cinema_reset();
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.samples > 1 ? g.msaa_fbo : g.fbo);
    if (g.samples > 1) gl.Enable(0x809D /* GL_MULTISAMPLE */);
    gl.Viewport(0, 0, (GLsizei)g.width, (GLsizei)g.height);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.DepthMask(GL_TRUE);
    gl.ClearColor(0, 0, 0, 1);
    gl.ClearDepth(background_q / (1.0 + background_q));
    if (all || is_new || g.samples > 1) {
        gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    } else {
        gl.Clear(GL_DEPTH_BUFFER_BIT);
        gl.Enable(GL_SCISSOR_TEST);
        if (only_inside(clip.x0, clip.y0, clip.x1, clip.y1)) gl.Clear(GL_COLOR_BUFFER_BIT);
        gl.Disable(GL_SCISSOR_TEST);
    }

    gl.UseProgram(g.program);
    gl.BindVertexArray(g.vao);
    gl.BindBuffer(GL_ARRAY_BUFFER, g.vbo);
    gl.BufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(g.vertex_count * sizeof(vertex)), g.vertices, GL_STREAM_DRAW);

    /* HALF_OFFSET bit 0 clear means pixels are sampled at their top-left corner. */
    gl.Uniform4f(g.u_view, 2.0f / (float)g.view_width, 2.0f / (float)g.grid_height,
                 (g.half_offset & 1u) ? 0.0f : 0.5f, (float)g.beside);
    gl.Uniform1f(g.u_alpha_ref, (float)g.alpha_ref);
    rgb(g.u_fog_ram, reg(0xB0));
    rgb(g.u_fog_vert, reg(0xB4));
    uint32_t density = reg(0xB8);
    int exponent = (int)(density & 255u);
    if (exponent >= 128) exponent -= 256;
    gl.Uniform1f(g.u_fog_density, (float)ldexp((double)((density >> 8) & 255u), exponent - 7));
    argb(g.u_clamp_max, reg(0xBC));
    argb(g.u_clamp_min, reg(0xC0));
    uint8_t table[256];
    for (unsigned i = 0; i < 128; i++) {
        uint32_t entry = reg(0x200 + 4 * i);
        table[2 * i] = (uint8_t)(entry >> 8);
        table[2 * i + 1] = (uint8_t)entry;
    }
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.ActiveTexture(GL_TEXTURE1);
    gl.BindTexture(GL_TEXTURE_2D, g.fog_table);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RG8, 128, 1, 0, GL_RG, GL_UNSIGNED_BYTE, table);
    gl.BindSampler(1, 0);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);

    gl.Enable(GL_BLEND);
    gl.Enable(GL_DEPTH_TEST);
    gl.Enable(GL_SCISSOR_TEST);
    (void)have_plane;
    for (unsigned i = 0; i < g.batch_count; i++) draw(&g.batches[i], film, clip.x0, clip.y0, clip.x1, clip.y1);

    gl.Disable(GL_SCISSOR_TEST);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.DepthMask(GL_TRUE);
    gl.BindSampler(0, 0);
    if (g.samples > 1) {
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.msaa_fbo);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g.fbo);
        if (!all && !is_new) gl.Enable(GL_SCISSOR_TEST);        /* which holds for copies too */
        if (all || is_new || only_inside(clip.x0, clip.y0, clip.x1, clip.y1))
            gl.BlitFramebuffer(0, 0, (GLint)g.width, (GLint)g.height, 0, 0, (GLint)g.width, (GLint)g.height,
                               GL_COLOR_BUFFER_BIT, GL_NEAREST);
        gl.Disable(GL_SCISSOR_TEST);
        gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    }
    g.stats.triangles += g.count;
    to->render = ++g.stats.frames;
}

/* ---- frames the game reads back ------------------------------------------------------------------- */

/* Bytes per pixel of the frame buffer's write formats (FB_W_CTRL's pack mode). */
static unsigned frame_bytes(uint32_t mode) {
    return mode == 4 ? 3u : mode >= 5 ? 4u : 2u;
}

/* The lists drawn, as one number. It is part of a save state and of the fingerprint that online
 * players compare, so it has to stay the number it is: mix_hash over the sizes, then over each
 * parameter's words and its list's four bytes. The last three of those are zero, which leaves one
 * multiplication by the fourth power of mix_hash's factor for bytes. */
static uint64_t scene_digest(const kr_scene *s) {
    uint32_t head[3] = {s->width, s->height, s->segment_count};
    uint64_t h = mix_hash(UINT64_C(0xCBF29CE484222325), (const uint8_t *)head, sizeof head);
    for (unsigned i = 0; i < s->segment_count; i++) {
        uint64_t n = s->segments[i].count;
        h = mix_hash(h, (const uint8_t *)&n, sizeof n);
        for (size_t k = 0; k < s->segments[i].count; k++) {
            const kr_parameter *q = &s->segments[i].parameters[k];
            h = mix_hash(h, (const uint8_t *)q->data, 4u * q->count);
            h = (h ^ q->list) * UINT64_C(0x9FFAAC085635BC91);
        }
    }
    return h;
}

/* A digest takes a third of a millisecond, and almost none is ever asked for: only when the game
 * reads that frame back, for a save state, or for a fingerprint. Until then the lists are held. */
static void digest_kept(unsigned i) {
    if (!g.undigested[i].held) return;
    g.kept[i].scene = scene_digest(&g.undigested[i].lists);
    kr_scene_let_go(g.undigested[i].held);
    g.undigested[i].held = NULL;
}

/* The kept frames in a state: whole, with their digests, and only the last render of each if none was a part of a picture. So
 * it was before December 2026, for all, and builds from then can load it and come to the same fingerprint. In a rewind
 * checkpoint: as they are, with the lists still to be digested held once more for it. */
#define KEPT_BYTES (sizeof g.kept + sizeof g.undigested)

static size_t kept_size(void *user) {
    (void)user;
    for (unsigned i = FRAMES; i < 2 * FRAMES; i++)
        if (g.kept[i].age) return sizeof g.kept;
    return sizeof g.kept / 2;
}

static void kept_save(void *user, uint8_t *out) {
    for (unsigned i = 0; i < 2 * FRAMES; i++) digest_kept(i);
    memcpy(out, g.kept, kept_size(user));
}

static void let_go_of(unsigned i) {
    if (g.undigested[i].held) kr_scene_let_go(g.undigested[i].held);
    g.undigested[i].held = NULL;
}

static void let_go_of_kept(void) {
    for (unsigned i = 0; i < 2 * FRAMES; i++) let_go_of(i);
}

static int kept_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    if (size != sizeof g.kept && size != sizeof g.kept / 2) return 0;
    if (!apply) return 1;
    cinema_reset();
    let_go_of_kept();
    memset(g.kept, 0, sizeof g.kept);
    memcpy(g.kept, in, size);
    return 1;
}

static void kept_keep(void *user, uint8_t *out) {
    (void)user;
    memcpy(out, g.kept, sizeof g.kept);
    memcpy(out + sizeof g.kept, g.undigested, sizeof g.undigested);
    for (unsigned i = 0; i < 2 * FRAMES; i++)
        if (g.undigested[i].held) kr_scene_hold_again(g.undigested[i].held);
}

static void kept_back(void *user, const uint8_t *in) {
    (void)user;
    cinema_reset();
    let_go_of_kept();
    memcpy(g.kept, in, sizeof g.kept);
    memcpy(g.undigested, in + sizeof g.kept, sizeof g.undigested);
    for (unsigned i = 0; i < 2 * FRAMES; i++)
        if (g.undigested[i].held) kr_scene_hold_again(g.undigested[i].held);
}

static void kept_drop(void *user, const uint8_t *in) {
    (void)user;
    for (unsigned i = 0; i < 2 * FRAMES; i++) {
        void *held;
        memcpy(&held, in + sizeof g.kept + i * sizeof g.undigested[0] + offsetof(undigested_lists, held), sizeof held);
        if (held) kr_scene_let_go(held);
    }
}

#ifdef KR_STANDALONE
/* At a "press to start" prompt a game can present a single picture for as
 * long as the player waits. A disk save therefore includes the last resolved
 * color image. This reads the game's framebuffer only, never the desktop.
 * No GPU readback occurs for network fingerprints or rewind checkpoints. */
enum { SNAP_HEADER = 5 * sizeof(uint32_t) };
static size_t image_size(void *user) {
    (void)user;
    return SNAP_HEADER + (size_t)g.width * g.height * 4u;
}

static void image_save(void *user, uint8_t *out) {
    (void)user;
    const image *m = &g.images[g.shown];
    uint32_t header[] = {g.width, g.height, m->at, (uint32_t)m->render, (uint32_t)(m->render >> 32)};
    memcpy(out, header, sizeof header);
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, m->fbo);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl.ReadPixels(0, 0, (GLsizei)g.width, (GLsizei)g.height, GL_RGBA, GL_UNSIGNED_BYTE, out + SNAP_HEADER);
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo);
}

static int image_load(void *user, const uint8_t *in, size_t bytes, int apply) {
    (void)user;
    uint32_t header[5];
    if (bytes < sizeof header) return 0;
    memcpy(header, in, sizeof header);
    unsigned w = header[0], h = header[1];
    if (!w || !h || w > 16384 || h > 16384 || !g.width || !g.height || g.width > 16384 || g.height > 16384 ||
        bytes != SNAP_HEADER + (size_t)w * h * 4u) return 0;
    if (!apply) return 1;
    const uint8_t *rgba = in + SNAP_HEADER;
    for (unsigned i = 0; i < IMAGES; i++) g.images[i].age = 0;
    g.drawn = g.shown = g.part = g.parts = g.waited = 0;
    g.ov_has_backup = 0;
    image *m = &g.images[0];
    m->age = ++g.image_age;
    m->at = header[2];
    m->render = header[3] | ((uint64_t)header[4] << 32);
    g.fbo = m->fbo;
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, m->color);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (w == g.width && h == g.height) {
        gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    } else {
        /* The window had another size or shape when it was saved. So it is as high as pictures are now, and in the middle. */
        uint8_t row[4 * 16384];
        int64_t wide = (int64_t)w * g.height / h, left = ((int64_t)g.width - wide) / 2;
        for (unsigned y = 0; y < g.height; y++) {
            const uint8_t *line = rgba + (size_t)(y * h / g.height) * w * 4u;
            for (unsigned x = 0; x < g.width; x++) {
                static const uint8_t black[4] = {0, 0, 0, 255};
                int64_t at = (int64_t)x - left;
                memcpy(row + x * 4u, at < 0 || at >= wide ? black : line + (at * w / wide) * 4, 4);
            }
            gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, (GLint)y, (GLsizei)g.width, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
        }
    }
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.BindTexture(GL_TEXTURE_2D, 0);
    return 1;
}
#endif

static void register_state(void) {
#ifdef KR_STANDALONE
    kr_state_part("renderer-shown", &(kr_state_code){image_size, image_save, image_load, NULL}, KR_STATE_FILE_ONLY);
#endif
    /* In save states: the lists the game has sent for the next render, which it may be
     * part-way through at a safe point, and the two registers kept here. */
    kr_state_part("renderer-lists", &(kr_state_code){kr_scene_state_size, kr_scene_state_save,
                                                     kr_scene_state_load, g.recorder}, KR_STATE_GAME | KR_STATE_NOT_ASIDE);
    kr_state_part_keep("renderer-lists", &(kr_state_keep){kr_scene_keep_size(), kr_scene_keep,
                                                          kr_scene_back, kr_scene_drop});
    kr_state_block("renderer-alpha-reference", &g.alpha_ref, sizeof g.alpha_ref, KR_STATE_GAME | KR_STATE_NOT_ASIDE);
    kr_state_block("renderer-half-offset", &g.half_offset, sizeof g.half_offset, KR_STATE_GAME | KR_STATE_NOT_ASIDE);
    /* What a frame read back is drawn from: what the game sees, so GAME, as are the lists. */
    kr_state_part("renderer-kept-frames", &(kr_state_code){kept_size, kept_save, kept_load, NULL}, KR_STATE_GAME | KR_STATE_NOT_ASIDE);
    kr_state_part_keep("renderer-kept-frames", &(kr_state_keep){KEPT_BYTES, kept_keep, kept_back, kept_drop});
    kr_state_block("renderer-kept-age", &g.kept_age, sizeof g.kept_age, KR_STATE_GAME | KR_STATE_NOT_ASIDE);
    /* and what is drawn for the window alone */
    kr_state_part("renderer-other-pictures", &(kr_state_code){aside_size, aside_save, aside_load, NULL}, KR_STATE_REWIND_ONLY | KR_STATE_NOT_ASIDE);
    kr_state_part_keep("renderer-other-pictures", &(kr_state_keep){ASIDE_BYTES, aside_keep, aside_back, aside_drop});
}

/* The console's renderer writes each frame into video memory, and a game can read it back:
 * Demolition copies the last frame into a texture to show while a level starts. Frames here
 * are drawn on the GPU and never reach video memory. After each render what drew it is kept
 * for the render target's address (the lists' digest and the registers), and the runtime is
 * asked to say when the game reads that memory (kr_host.h). Only then is the frame drawn
 * again, at the tile grid's size, by the reference renderer the CPU preview uses, and written
 * there in the frame buffer's format. A GPU's picture differs from machine to machine and
 * with --scale; this one is the same everywhere, which save states and online play need. */
static void keep_frame(const kr_scene *scene) {
    uint32_t control = reg(0x48), mode = control & 7u;
    if (mode == 7) return;                                  /* reserved */
    uint32_t lo = reg(0x60) & 0x007FFFFFu, stride = (reg(0x4C) & 0x1FFu) * 8u;
    uint32_t row = scene->width * frame_bytes(mode);
    if (stride < row) stride = row;
    uint32_t hi = lo + stride * (scene->height - 1) + row;
    if (hi > (8u << 20)) return;
    unsigned slot = FRAMES;
    for (unsigned i = 0; i < FRAMES && slot == FRAMES; i++)
        if (g.kept[i].age && g.kept[i].lo == lo) slot = i;
    /* The second part of a picture (render() has why) leaves the rest of the first one as it is. */
    int first_stays = slot < FRAMES && !g.no_parts && g.kept[slot].age == g.kept_age && g.kept[slot].width == scene->width &&
                      g.kept[slot].height == scene->height &&
                      !covers(clip_of(reg(0x68), reg(0x6C), scene->width, scene->height), scene->width, scene->height);
    if (slot == FRAMES) {
        slot = 0;
        for (unsigned i = 1; i < FRAMES; i++)
            if (g.kept[i].age < g.kept[slot].age) slot = i;
    }
    kept_frame *k = &g.kept[slot], *first = &g.kept[FRAMES + slot];
    if (!first_stays || !first->age) {
        let_go_of(FRAMES + slot);
        if (first_stays) {
            *first = *k;
            g.undigested[FRAMES + slot] = g.undigested[slot];
            g.undigested[slot].held = NULL;
        } else if (first->age) {
            memset(first, 0, sizeof *first);
        }
    }
    let_go_of(slot);
    g.undigested[slot].lists = *scene;
    g.undigested[slot].held = kr_scene_hold(g.recorder, scene);
    *k = (kept_frame){
        .lo = lo, .hi = hi, .stride = stride, .control = control, .width = scene->width, .height = scene->height,
        .age = ++g.kept_age,
        .region = reg(0x2C), .param_cfg = reg(0x7C), .isp_feed = reg(0x98),
        .background_base = reg(0x20), .background_tag = reg(0x8C), .background_depth = reg(0x88),
        .clip_x = reg(0x68), .clip_y = reg(0x6C), .cull = reg(0x78),
        .fog_ram = reg(0xB0), .fog_vert = reg(0xB4), .fog_density = reg(0xB8), .clamp_max = reg(0xBC),
        .clamp_min = reg(0xC0), .text_control = reg(0xE4), .pal_ram_ctrl = reg(0x108),
        .alpha_ref = g.alpha_ref, .half_offset = g.half_offset,
    };
    memcpy(k->fog_table, kr_holly_ptr(0x005F8200u), sizeof k->fog_table);
    memcpy(k->palette, kr_holly_ptr(0x005F9000u), sizeof k->palette);
    kr_host_watch_vram(lo, hi);
}

static double finite_bits(uint32_t bits) {
    return (bits & 0x7F800000u) == 0x7F800000u ? 0 : kr_bits_f(bits);
}

/* Draw kept frame k again on the CPU, top row first. NULL if the lists it was drawn from are
 * gone (the game has sent others for the same place since) or the drawing fails. */
static uint32_t *draw_again(const kept_frame *k) {
    uint8_t *vram = kr_vram_ptr();
    const kr_scene *scene = kr_scene_select(g.recorder, vram, 8u << 20, k->region, k->param_cfg, k->isp_feed, 0, NULL);
    if (!scene || scene->width != k->width || scene->height != k->height || scene_digest(scene) != k->scene)
        return NULL;
    kr_triangle plane;
    if (k->background_tag && !kr_decode_background(vram, 8u << 20, k->background_base, k->background_tag, &plane))
        return NULL;
    kr_raster_state state = {
        .sampler = {.texture = {vram, 8u << 20, k->palette, 1024, k->text_control, k->pal_ram_ctrl},
                    .half_offset = k->half_offset, .fog_ram = k->fog_ram, .fog_vert = k->fog_vert,
                    .fog_density = k->fog_density, .clamp_min = k->clamp_min, .clamp_max = k->clamp_max},
        .cull = finite_bits(k->cull & 0x7FFFFFFFu),
        .background_q = finite_bits(k->background_depth & 0xFFFFFFF0u),
        .background = 0xFF000000u, .plane = k->background_tag ? &plane : NULL, .alpha_ref = k->alpha_ref,
        .xmin = k->clip_x & 2047u, .xmax = (k->clip_x >> 16) & 2047u,
        .ymin = k->clip_y & 1023u, .ymax = (k->clip_y >> 16) & 1023u,
    };
    memcpy(state.sampler.fog_table, k->fog_table, sizeof state.sampler.fog_table);
    size_t count = (size_t)k->width * k->height;
    uint32_t *argb = malloc(count * sizeof *argb);
    kr_raster_stats stats;
    const char *error = NULL;                       /* kr_rasterize needs somewhere to say why */
    if (argb && kr_rasterize(scene, &state, argb, count, &stats, &error)) return argb;
    free(argb);
    return NULL;
}

void kr_gl_keep_parts(int on) { g.no_parts = !on; }

void kr_gl_frame_read(uint32_t lo, uint32_t hi) {
    (void)hi;
    unsigned slot = FRAMES;
    for (unsigned i = 0; i < FRAMES && slot == FRAMES; i++)
        if (g.kept[i].age && g.kept[i].lo == lo) slot = i;
    if (!g.ready || slot == FRAMES) return;
    digest_kept(slot);
    const kept_frame *k = &g.kept[slot];
    uint32_t *argb = draw_again(k), *first = NULL;
    if (argb && g.kept[FRAMES + slot].age) {        /* the first part of the picture, but for what the second has covered */
        digest_kept(FRAMES + slot);
        first = draw_again(&g.kept[FRAMES + slot]);
    }
    if (first) {
        rectangle r = clip_of(k->clip_x, k->clip_y, k->width, k->height);
        for (unsigned y = r.y0; y <= r.y1 && r.x0 <= r.x1; y++)
            memcpy(first + (size_t)y * k->width + r.x0, argb + (size_t)y * k->width + r.x0, (r.x1 - r.x0 + 1u) * sizeof *argb);
        free(argb);
        argb = first;
    }
    if (!argb) {                                    /* video memory stays as it was, the same everywhere */
        g.stats.frames_not_read_back++;
        return;
    }
    g.stats.frames_read_back++;
    uint32_t mode = k->control & 7u, kval = (k->control >> 8) & 255u, threshold = (k->control >> 16) & 255u;
    unsigned bytes = frame_bytes(mode);
    uint8_t *vram = kr_vram_ptr();
    for (unsigned y = 0; y < k->height; y++) {
        const uint32_t *src = argb + (size_t)y * k->width;
        uint8_t *dst = vram + k->lo + (size_t)y * k->stride;
        kr_vram_written(k->lo + (uint32_t)((size_t)y * k->stride), (size_t)k->width * bytes);
        for (unsigned x = 0; x < k->width; x++, dst += bytes) {
            uint32_t c = src[x], a = c >> 24, r = (c >> 16) & 255u, gr = (c >> 8) & 255u, b = c & 255u, v;
            switch (mode) {
            case 0: v = (kval & 0x80u) << 8 | (r >> 3) << 10 | (gr >> 3) << 5 | b >> 3; break;         /* 0555 KRGB */
            case 1: v = (r >> 3) << 11 | (gr >> 2) << 5 | b >> 3; break;                               /* 565 RGB */
            case 2: v = (a >> 4) << 12 | (r >> 4) << 8 | (gr >> 4) << 4 | b >> 4; break;               /* 4444 ARGB */
            case 3: v = (a >= threshold ? 0x8000u : 0u) | (r >> 3) << 10 | (gr >> 3) << 5 | b >> 3; break; /* 1555 */
            case 4: v = r << 16 | gr << 8 | b; break;                                                  /* 888 RGB */
            case 5: v = kval << 24 | r << 16 | gr << 8 | b; break;                                     /* 0888 KRGB */
            default: v = a << 24 | r << 16 | gr << 8 | b; break;                                       /* 8888 ARGB */
            }
            for (unsigned i = 0; i < bytes; i++) dst[i] = (uint8_t)(v >> (8 * i));
        }
    }
    unsigned slot_back = g.read_backs++ % 2u;       /* kept to know its copies by */
    free(g.read_back[slot_back].argb);
    g.read_back[slot_back].argb = argb;
    g.read_back[slot_back].width = k->width;
    g.read_back[slot_back].height = k->height;
}

int kr_gl_hd_picture(void) {
    if (!g.ready) return 0;
    if (g.present_program) return 1;
    GLuint vs = compile(GL_VERTEX_SHADER, present_vertex);
    GLuint fs = compile(GL_FRAGMENT_SHADER, present_fragment);
    if (!vs || !fs) return 0;
    GLuint program = gl.CreateProgram();
    gl.AttachShader(program, vs);
    gl.AttachShader(program, fs);
    gl.LinkProgram(program);
    GLint ok = 0;
    gl.GetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        gl.GetProgramInfoLog(program, sizeof log, NULL, log);
        fprintf(stderr, "katana-recomp: presentation shader link failed:\n%s\n", log);
        return 0;
    }
    g.present_program = program;
    gl.GenVertexArrays(1, &g.present_vao);
    gl.UseProgram(program);
    g.present_footprint = gl.GetUniformLocation(program, "footprint");
    gl.Uniform1i(gl.GetUniformLocation(program, "picture"), 0);
    gl.UseProgram(g.program);
    return 1;
}

void kr_gl_picture_quality(int linear_light, unsigned sharpness) {
    if (!g.present_program) return;
    gl.UseProgram(g.present_program);
    gl.Uniform1i(gl.GetUniformLocation(g.present_program, "linearLight"), linear_light != 0);
    gl.Uniform1f(gl.GetUniformLocation(g.present_program, "sharpness"),
                 (float)(sharpness > 100 ? 100 : sharpness) / 100.0f);
    gl.UseProgram(g.program);
}

void kr_gl_present(int window_width, int window_height) {
    if (!g.ready || window_width <= 0 || window_height <= 0) return;
    if (g.waited++ > 5) {                           /* No other part has come for a tenth of a second: that was all of it. */
        g.shown = g.drawn;
        if (g.put_off) render(0, PUT_OFF);
    }
    /* The largest rectangle of the frame's shape that fits, centred. */
    int w = window_width, h = window_height;
    if ((long long)w * g.grid_height > (long long)h * g.view_width) w = (int)((long long)h * g.view_width / g.grid_height);
    else h = (int)((long long)w * g.grid_height / g.view_width);
    int x = (window_width - w) / 2, y = (window_height - h) / 2;
    gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Viewport(0, 0, window_width, window_height);
    gl.ClearColor(0, 0, 0, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    if (g.present_program && w && h) {
        gl.Viewport(x, y, w, h);
        gl.Disable(GL_BLEND);
        gl.Disable(GL_DEPTH_TEST);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.BindSampler(0, 0);
        gl.BindTexture(GL_TEXTURE_2D, g.images[g.shown].color);
        gl.UseProgram(g.present_program);
        gl.Uniform2f(g.present_footprint, (float)g.width / w, (float)g.height / h);
        gl.BindVertexArray(g.present_vao);
        gl.DrawArrays(GL_TRIANGLES, 0, 3);
        gl.BindVertexArray(g.vao);
        gl.BindTexture(GL_TEXTURE_2D, 0);
        gl.UseProgram(g.program);
    } else {
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.images[g.shown].fbo);
        gl.BlitFramebuffer(0, 0, (GLint)g.width, (GLint)g.height, x, y, x + w, y + h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
}

uint64_t kr_gl_shown(void) { return g.images[g.shown].render; }

static int read_rgb(uint8_t *out, GLuint fbo, unsigned w, unsigned h) {
    if (!g.ready || !out || !w || !h || w > SIZE_MAX / 4u / h) return 0;
    size_t row = (size_t)w * 4u;
    uint8_t *rgba = malloc(row * h);
    if (!rgba) return 0;
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl.ReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo);
    for (unsigned y = 0; y < h; y++) {
        const uint8_t *src = rgba + (size_t)(h - 1 - y) * row;    /* OpenGL rows run bottom-up */
        for (unsigned x = 0; x < w; x++) {
            *out++ = src[4 * x];
            *out++ = src[4 * x + 1];
            *out++ = src[4 * x + 2];
        }
    }
    free(rgba);
    return 1;
}

int kr_gl_read_rgb(uint8_t *out, int shown) {
    return read_rgb(out, g.images[shown ? g.shown : g.drawn].fbo, g.width, g.height);
}

int kr_gl_read_presented(uint8_t *out, unsigned w, unsigned h) {
    return read_rgb(out, 0, w, h);
}

/* ---- 2D overlay rendering (kr_overlay.h) ---------------------------------------------------------- */

static const char ov_vert_src[] =
    "#version 330 core\n"
    "layout(location = 0) in vec2 a_pos;\n"
    "layout(location = 1) in vec2 a_uv;\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "    v_uv = a_uv;\n"
    "}\n";

static const char ov_frag_src[] =
    "#version 330 core\n"
    "in vec2 v_uv;\n"
    "uniform sampler2D u_tex;\n"
    "uniform vec4 u_tint;\n"
    "out vec4 o_color;\n"
    "void main() {\n"
    "    o_color = texture(u_tex, v_uv) * u_tint;\n"
    "}\n";

static int ov_ensure_pipeline(void) {
    if (!g.ready) return 0;
    if (g.ov_prog) return 1;
    GLuint vs = compile(GL_VERTEX_SHADER, ov_vert_src);
    GLuint fs = compile(GL_FRAGMENT_SHADER, ov_frag_src);
    if (!vs || !fs) return 0;
    g.ov_prog = gl.CreateProgram();
    gl.AttachShader(g.ov_prog, vs);
    gl.AttachShader(g.ov_prog, fs);
    gl.LinkProgram(g.ov_prog);
    GLint ok = 0;
    gl.GetProgramiv(g.ov_prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        g.ov_prog = 0;
        return 0;
    }
    g.ov_u_tint = gl.GetUniformLocation(g.ov_prog, "u_tint");
    g.ov_u_tex = gl.GetUniformLocation(g.ov_prog, "u_tex");
    gl.GenVertexArrays(1, &g.ov_vao);
    gl.GenBuffers(1, &g.ov_vbo);
    gl.BindVertexArray(g.ov_vao);
    gl.BindBuffer(GL_ARRAY_BUFFER, g.ov_vbo);
    gl.EnableVertexAttribArray(0);
    gl.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (const void *)0);
    gl.EnableVertexAttribArray(1);
    gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (const void *)(2 * sizeof(float)));
    gl.BindVertexArray(g.vao);

    uint32_t white = 0xFFFFFFFFu;
    gl.GenTextures(1, &g.ov_white);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, g.ov_white);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return 1;
}

static int ov_ensure_backup(void) {
    if (!g.ready || !g.width || !g.height) return 0;
    if (g.ov_backup_fbo && g.ov_backup_w == g.width && g.ov_backup_h == g.height) return 1;
    if (!g.ov_backup_fbo) gl.GenFramebuffers(1, &g.ov_backup_fbo);
    g.ov_backup_tex = target(g.ov_backup_tex, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, g.width, g.height);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.ov_backup_fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.ov_backup_tex, 0);
    GLenum st = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    if (st != GL_FRAMEBUFFER_COMPLETE) return 0;
    g.ov_backup_w = g.width;
    g.ov_backup_h = g.height;
    return 1;
}

void kr_gl_overlay_snapshot(void) {
    if (!ov_ensure_backup()) return;
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo);
    gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g.ov_backup_fbo);
    gl.BlitFramebuffer(0, 0, (GLint)g.width, (GLint)g.height, 0, 0, (GLint)g.width, (GLint)g.height,
                       GL_COLOR_BUFFER_BIT, GL_NEAREST);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    g.ov_has_backup = 1;
}

void kr_gl_overlay_restore(void) {
    if (!g.ready || !g.ov_has_backup || g.ov_backup_w != g.width || g.ov_backup_h != g.height) return;
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.ov_backup_fbo);
    gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g.fbo);
    gl.BlitFramebuffer(0, 0, (GLint)g.width, (GLint)g.height, 0, 0, (GLint)g.width, (GLint)g.height,
                       GL_COLOR_BUFFER_BIT, GL_NEAREST);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
}

static GLint ov_map_y(float vy, float gh, GLint h) {
    GLint py = h - (GLint)(vy / gh * (float)h + 0.5f);
    if (py < 0) py = 0;
    if (py > h) py = h;
    return py;
}

void kr_gl_overlay_repack_bands(float top_src_y0, float top_src_y1, float top_dst_y0, float top_dst_y1,
                                float bot_src_y0, float bot_src_y1, float bot_dst_y0, float bot_dst_y1) {
    if (!g.ready || !g.width || !g.height) return;
    if (!g.ov_has_backup) kr_gl_overlay_snapshot();
    if (!g.ov_has_backup || g.ov_backup_w != g.width || g.ov_backup_h != g.height) return;
    float gh = g.grid_height ? (float)g.grid_height : 480.0f;
    GLint h = (GLint)g.height, w = (GLint)g.width;
    /* Virtual Y runs top-down [0..gh]; OpenGL FBO Y runs bottom-up [0..h]. */
    GLint ts_hi = ov_map_y(top_src_y0, gh, h), ts_lo = ov_map_y(top_src_y1, gh, h);
    GLint td_hi = ov_map_y(top_dst_y0, gh, h), td_lo = ov_map_y(top_dst_y1, gh, h);
    GLint bs_hi = ov_map_y(bot_src_y0, gh, h), bs_lo = ov_map_y(bot_src_y1, gh, h);
    GLint bd_hi = ov_map_y(bot_dst_y0, gh, h), bd_lo = ov_map_y(bot_dst_y1, gh, h);

    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    gl.Disable(GL_SCISSOR_TEST);
    gl.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl.Clear(GL_COLOR_BUFFER_BIT);

    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.ov_backup_fbo);
    gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g.fbo);
    if (ts_lo < ts_hi && td_lo < td_hi)
        gl.BlitFramebuffer(0, ts_lo, w, ts_hi, 0, td_lo, w, td_hi, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    if (bs_lo < bs_hi && bd_lo < bd_hi)
        gl.BlitFramebuffer(0, bs_lo, w, bs_hi, 0, bd_lo, w, bd_hi, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
}

void kr_gl_overlay_repack_vertical(float split_src_y, float top_dst_h, float bot_dst_y) {
    float gh = g.grid_height ? (float)g.grid_height : 480.0f;
    kr_gl_overlay_repack_bands(0.0f, split_src_y, 0.0f, top_dst_h, split_src_y, gh, bot_dst_y, gh);
}

static unsigned ov_create_tex(unsigned width, unsigned height, const uint32_t *rgba, GLint mag_filter) {
    if (!g.ready || !width || !height || !rgba) return 0;
    GLuint id = 0;
    gl.GenTextures(1, &id);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, id);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)width, (GLsizei)height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag_filter);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return (unsigned)id;
}

unsigned kr_gl_overlay_texture(unsigned width, unsigned height, const uint32_t *rgba) {
    return ov_create_tex(width, height, rgba, GL_NEAREST);
}

unsigned kr_gl_overlay_texture_linear(unsigned width, unsigned height, const uint32_t *rgba) {
    return ov_create_tex(width, height, rgba, GL_LINEAR);
}

void kr_gl_overlay_blit_uv(unsigned tex_id, float x, float y, float w, float h,
                           float u0, float v0, float u1, float v1, uint32_t tint_rgba) {
    if (!ov_ensure_pipeline() || !g.width || !g.height) return;
    float vw = g.view_width ? (float)g.view_width : 640.0f;
    float gh = g.grid_height ? (float)g.grid_height : 480.0f;
    float x0 = ((x + (float)g.beside) / vw) * 2.0f - 1.0f;
    float x1 = ((x + w + (float)g.beside) / vw) * 2.0f - 1.0f;
    float y0 = 1.0f - (y / gh) * 2.0f;
    float y1 = 1.0f - ((y + h) / gh) * 2.0f;
    float verts[24] = {
        x0, y0, u0, v0,
        x1, y0, u1, v0,
        x0, y1, u0, v1,
        x0, y1, u0, v1,
        x1, y0, u1, v0,
        x1, y1, u1, v1,
    };
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    gl.Viewport(0, 0, (GLsizei)g.width, (GLsizei)g.height);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Enable(GL_BLEND);
    gl.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gl.UseProgram(g.ov_prog);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindSampler(0, 0);
    gl.BindTexture(GL_TEXTURE_2D, tex_id ? (GLuint)tex_id : g.ov_white);
    gl.Uniform1i(g.ov_u_tex, 0);
    gl.Uniform4f(g.ov_u_tint,
                 (float)((tint_rgba >> 24) & 255u) / 255.0f,
                 (float)((tint_rgba >> 16) & 255u) / 255.0f,
                 (float)((tint_rgba >> 8) & 255u) / 255.0f,
                 (float)(tint_rgba & 255u) / 255.0f);
    gl.BindVertexArray(g.ov_vao);
    gl.BindBuffer(GL_ARRAY_BUFFER, g.ov_vbo);
    gl.BufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof verts, verts, GL_STREAM_DRAW);
    gl.DrawArrays(GL_TRIANGLES, 0, 6);
    gl.BindVertexArray(g.vao);
    gl.UseProgram(g.program);
}

void kr_gl_overlay_rect(float x, float y, float w, float h, uint32_t rgba) {
    kr_gl_overlay_blit_uv(0, x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, rgba);
}

void kr_gl_overlay_blit(unsigned tex_id, float x, float y, float w, float h, uint32_t tint_rgba) {
    kr_gl_overlay_blit_uv(tex_id, x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, tint_rgba);
}

void kr_gl_window_to_virtual(int win_w, int win_h, float mx, float my, float *vx, float *vy) {
    if (!g.ready || win_w <= 0 || win_h <= 0 || !g.view_width || !g.grid_height) {
        if (vx) *vx = 0.0f;
        if (vy) *vy = 0.0f;
        return;
    }
    int w = win_w, h = win_h;
    if ((long long)w * g.grid_height > (long long)h * g.view_width) w = (int)((long long)h * g.view_width / g.grid_height);
    else h = (int)((long long)w * g.grid_height / g.view_width);
    int x = (win_w - w) / 2, y = (win_h - h) / 2;
    float nx = w > 0 ? (mx - (float)x) / (float)w : 0.0f;
    float ny = h > 0 ? (my - (float)y) / (float)h : 0.0f;
    if (vx) *vx = nx * (float)g.view_width - (float)g.beside;
    if (vy) *vy = ny * (float)g.grid_height;
}
