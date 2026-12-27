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

#ifndef KR_GL_SCENE_ONLY
#include "kr_host.h"
#include "kr/kr.h"
#include "kr/kr_state.h"
#include "kr_scene.h"
#endif
#include "kr/kr_texture.h"
#include "kr_geometry.h"
#include "kr_material.h"
#include "kr_raster.h"
#include "kr_sprite.h"
#include "kr_texpack.h"

#include <SDL3/SDL_opengl.h>

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef KR_GL_SCENE_ONLY
/* storage owned by the runtime core */
uint32_t *kr_holly_ptr(uint32_t phys);
uint8_t *kr_vram_ptr(void);
#endif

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
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    X(void, RenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, SamplerParameterf, (GLuint, GLenum, GLfloat)) \
    X(void, SamplerParameteri, (GLuint, GLenum, GLint)) \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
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
    "uniform vec4 u_view;\n"                       /* 2/view_width, 2/height, position bias, wide pad_x */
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
 * 16 punch-through, 32 colour clamp, 64 reconstruct a magnified point sample,
 * 128 interpolate in premultiplied alpha, 256 resolve cutout coverage with MSAA,
 * 512 reconstruct magnified YUV video rectangles. The order of operations follows kr_shade and
 * kr_fog in the CPU reference.
 *
 * v_rect, when its low u is not above its high u, is the texture rectangle of a sprite
 * drawn above scale 1 (see add_sprite): its samples are kept half a texel inside it. */
static const char fragment_source[] =
    "#version 330 core\n"
    "vec4 film(sampler2D src, vec2 uv, vec4 rect);\n"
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
    /* Four straight-alpha samples. Premultiplying before the blend keeps
     * the colour of transparent neighbours out of moving HUD glyphs. */
    "vec4 smooth_point(vec2 uv, float alpha) {\n"
    "    vec2 sz = vec2(textureSize(u_texture, 0));\n"
    "    vec2 p = uv * sz - 0.5;\n"
    "    vec2 f = fract(p);\n"
    /* Keep small strokes legible. Cutouts need a narrower transition
     * than blended fog, sparks, and gradients. */
    "    if ((u_flags & 16) != 0) f = smoothstep(vec2(0.10), vec2(0.90), f);\n"
    "    vec2 o = (floor(p) + 0.5) / sz;\n"
    "    vec2 d = 1.0 / sz;\n"
    "    vec4 a = textureLod(u_texture, o, 0.0);\n"
    "    vec4 b = textureLod(u_texture, o + vec2(d.x, 0.0), 0.0);\n"
    "    vec4 c = textureLod(u_texture, o + vec2(0.0, d.y), 0.0);\n"
    "    vec4 e = textureLod(u_texture, o + d, 0.0);\n"
    /* For punch-through, test the four source texels before filtering.
     * Testing the blended alpha instead can erase small type entirely. */
    "    if ((u_flags & 16) != 0) {\n"
    "        vec4 coverage = step(vec4(u_alpha_ref), floor(vec4(a.a, b.a, c.a, e.a) * alpha * 255.0 + 0.5));\n"
    "        a.a = coverage.x; b.a = coverage.y; c.a = coverage.z; e.a = coverage.w;\n"
    "    }\n"
    "    if ((u_flags & 128) != 0) {\n"
    "        a.rgb *= a.a; b.rgb *= b.a; c.rgb *= c.a; e.rgb *= e.a;\n"
    "    }\n"
    "    vec4 r = mix(mix(a, b, f.x), mix(c, e, f.x), f.y);\n"
    "    if ((u_flags & 128) != 0 && r.a > 0.0) r.rgb /= r.a;\n"
    "    return r;\n"
    "}\n"
    "void main() {\n"
    "    float q = gl_FragCoord.w;\n"
    "    vec4 base = v_base;\n"
    "    if ((u_flags & 4) == 0) base.a = 1.0;\n"
    "    float cutout = -1.0;\n"
    "    vec4 c = base;\n"
    "    if ((u_flags & 1) != 0) {\n"
    "        vec2 dx = dFdx(v_uv), dy = dFdy(v_uv);\n"
    "        vec4 t;\n"
    "        bool sprite = v_rect.x <= v_rect.z;\n"
    "        vec2 uv = v_uv;\n"
    "        if (sprite) {\n"
    "            vec2 half_texel = 0.5 / vec2(textureSize(u_texture, 0));\n"
    "            vec2 low = v_rect.xy + half_texel;\n"
    "            uv = clamp(v_uv, low, max(v_rect.zw - half_texel, low));\n"
    "        }\n"
    "        vec2 res = vec2(textureSize(u_texture, 0));\n"
    "        bool larger = max(length(dx * res), length(dy * res)) < 1.0;\n"
    "        if ((u_flags & 512) != 0 && larger && v_rect.y < v_rect.w) {\n"
    "            t = film(u_texture, v_uv, sprite ? v_rect : v_rect.zyxw);\n"
    "        } else if ((u_flags & 64) != 0 && larger) {\n"
    "            if (v_rect.x > v_rect.z && v_rect.y < v_rect.w) {\n"
    "                vec2 sz = vec2(textureSize(u_texture, 0));\n"
    "                vec2 low = (floor(v_rect.zy * sz) + 0.5) / sz;\n"
    "                vec2 high = (ceil(v_rect.xw * sz) - 0.5) / sz;\n"
    "                uv = clamp(uv, low, high);\n"
    "            }\n"
    "            t = smooth_point(uv, u_shading == 3 ? base.a : 1.0);\n"
    "            if ((u_flags & 16) != 0) cutout = t.a;\n"
    "        } else if (sprite) {\n"
    "            t = textureGrad(u_texture, uv, dx, dy);\n"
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
    "    if (cutout >= 0.0) {\n"
    "        if (cutout < ((u_flags & 256) != 0 ? 0.001 : 0.5)) discard;\n"
    "    } else if ((u_flags & 16) != 0 && floor(c.a * 255.0 + 0.5) < u_alpha_ref) discard;\n"
    "    if ((u_flags & 32) != 0) c = clamp(c, u_clamp_min, u_clamp_max);\n"
    "    if (u_fog == 0) c.rgb = mix(c.rgb, u_fog_ram, fog_alpha(q));\n"
    "    else if (u_fog == 1) c.rgb = mix(c.rgb, u_fog_vert, v_offset.a);\n"
    "    else if (u_fog == 3) c = vec4(u_fog_ram, fog_alpha(q));\n"
    "    if ((u_flags & 16) != 0) c.a = (u_flags & 256) != 0 && cutout >= 0.0 ? cutout : 1.0;\n"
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

#ifndef KR_GL_SCENE_ONLY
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
#endif

typedef struct {
    uint64_t key, hash, checked;             /* checked: frame number + 1 of the last hash */
    uint64_t decoded;                        /* frame number + 1 of the last decode */
    uint64_t digest;                         /* of the decoded texture, if known */
    GLuint id;
    unsigned width, height;
    float u_scale;
    int used, replaced;                      /* replaced: a pack's image, with mipmaps */
    int dump_later;                          /* decoded again soon after the last time: dump it if it stays */
    int known, frame_copy;                   /* digest known; a copy of a frame read back */
    int pending;                             /* a pack's image is on its way */
    unsigned noted;                          /* use bits told to the use hook since the decode */
} texture;

static struct {
    int ready;
    unsigned scale, width, height;           /* internal frame: view_width x grid_height times scale */
    unsigned grid_width, grid_height;        /* the tile grid in pixels, 640 x 480 for most games */
    unsigned view_width;                     /* grid_width in 4:3, or widened 16:9 width (854 for 480p) */
    float pad_x;                             /* horizontal margin on each side in grid pixels */
    unsigned requested_msaa, samples;        /* multisample anti-aliasing sample count (0 = off) */
    int wide;                                /* 16:9 unstretched wide view */
    int refined;
    GLuint output_prog, capture_fbo, capture_color;
    GLint output_step;
    unsigned capture_w, capture_h;
    uint32_t alpha_ref, half_offset;

    GLuint program, vao, vbo, fbo, color, depth, fog_table, white;
    GLuint msaa_fbo, msaa_color, msaa_depth;
    GLuint samplers[2][2][3][3];             /* [mipmaps][linear][wrap s][wrap t] */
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

#ifndef KR_GL_SCENE_ONLY
    kr_recorder *recorder;
    kept_frame kept[4];                      /* frames the game may read back from video memory */
    uint64_t kept_age;
    struct { uint32_t *argb; unsigned width, height; } read_back[2];   /* the last two it did, top down */
    unsigned read_backs;
#endif
    GLuint upload;
    int probing;
    double probe_x, probe_y;

    /* Lazy 2D overlay pipeline (allocated only when a game registers overlays). */
    GLuint ov_prog, ov_vao, ov_vbo, ov_white;
    GLint ov_u_tint, ov_u_tex, ov_u_video;
    GLuint ov_backup_fbo, ov_backup_tex;
    unsigned ov_backup_w, ov_backup_h;
    int ov_has_backup;
} g;

#ifndef KR_GL_SCENE_ONLY
static uint32_t reg(uint32_t offset) { return *kr_holly_ptr(0x005F8000u + offset); }
#endif

const kr_gl_stats *kr_gl_statistics(void) { return &g.stats; }

void kr_gl_texture_hooks_set(const kr_gl_texture_hooks *hooks) {
    if (hooks) g.hooks = *hooks;
    else memset(&g.hooks, 0, sizeof g.hooks);
}

void kr_gl_size(unsigned *width, unsigned *height) {
    *width = g.width;
    *height = g.height;
}

#ifndef KR_GL_SCENE_ONLY
/* ---- tile-accelerator input ------------------------------------------------------------------- */

void kr_gl_ta_begin(int continuation, uint32_t ol_base, uint32_t glob_tile_clip, uint32_t alloc_ctrl) {
    if (g.recorder) kr_scene_begin(g.recorder, continuation, ol_base, glob_tile_clip, alloc_ctrl);
}

void kr_gl_ta_parameter(const uint32_t *data, unsigned count, unsigned list) {
    if (g.recorder) kr_scene_submit(g.recorder, data, count, list);
}

/* The two reset values the hardware starts with, until the game writes its own. */
void kr_gl_pvr_write(uint32_t address, uint32_t value) {
    if (address == 0x005F811Cu) g.alpha_ref = value & 255u;
    if (address == 0x005F8080u) g.half_offset = value & 7u;
}
#endif

/* ---- set-up ----------------------------------------------------------------------------------------- */

/* Magnify a decoded opaque frame. One bounded cubic reconstruction for
 * native video and strided YUV rectangles. Reject overshoot at lettering,
 * favour the more continuous diagonal at oblique edges and avoid amplifying
 * low-contrast codec noise. No adjacent frames or texture padding enter it. */
static const char video_filter[] =
    "vec4 weights(float t) {\n"
    "    float s = 1.0 - t;\n"
    "    return vec4(-0.5 * t * s * s, 1.0 - t * t * (2.5 - 1.5 * t),\n"
    "                1.0 - s * s * (2.5 - 1.5 * s), -0.5 * t * t * s);\n"
    "}\n"
    "vec3 row4(sampler2D src, ivec4 x, int y, vec4 w, out vec3 l, out vec3 r) {\n"
    "    l = texelFetch(src, ivec2(x.y, y), 0).rgb;\n"
    "    r = texelFetch(src, ivec2(x.z, y), 0).rgb;\n"
    "    return w.x * texelFetch(src, ivec2(x.x, y), 0).rgb + w.y * l + w.z * r\n"
    "         + w.w * texelFetch(src, ivec2(x.w, y), 0).rgb;\n"
    "}\n"
    "vec4 film(sampler2D src, vec2 uv, vec4 rect) {\n"
    "    vec2 size = vec2(textureSize(src, 0));\n"
    "    vec2 p = uv * size - 0.5;\n"
    "    vec2 f = fract(p);\n"
    "    ivec2 lo = ivec2(clamp(floor(rect.xy * size), vec2(0.0), size - 1.0));\n"
    "    ivec2 hi = ivec2(clamp(ceil(rect.zw * size) - 1.0, vec2(lo), size - 1.0));\n"
    "    ivec4 dx = ivec4(-1, 0, 1, 2);\n"
    "    ivec4 x = clamp(int(floor(p.x)) + dx, lo.x, hi.x);\n"
    "    ivec4 y = clamp(int(floor(p.y)) + dx, lo.y, hi.y);\n"
    "    vec4 wx = weights(f.x), wy = weights(f.y);\n"
    "    vec3 a, b, c, d, unused1, unused2;\n"
    "    vec3 rgb = wy.x * row4(src, x, y.x, wx, unused1, unused2);\n"
    "    rgb += wy.y * row4(src, x, y.y, wx, a, b);\n"
    "    rgb += wy.z * row4(src, x, y.z, wx, c, d);\n"
    "    rgb += wy.w * row4(src, x, y.w, wx, unused1, unused2);\n"
    "    vec3 low = min(min(a, b), min(c, d)), high = max(max(a, b), max(c, d));\n"
    "    vec3 coeff = vec3(0.299, 0.587, 0.114);\n"
    "    float contrast = dot(high - low, coeff);\n"
    "    vec3 smoothRGB = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);\n"
    "    rgb = mix(smoothRGB, rgb, smoothstep(0.02, 0.10, contrast));\n"
    "    float along = dot(abs(a - d), coeff), across = dot(abs(b - c), coeff);\n"
    "    float diag = along < across ? min(f.x, f.y) - f.x * f.y : max(0.0, f.x + f.y - 1.0) - f.x * f.y;\n"
    "    float certainty = smoothstep(0.16, 0.85, abs(across - along) / (contrast + 0.035));\n"
    "    rgb += (a + d - b - c) * (0.52 * diag * certainty);\n"
    "    return vec4(clamp(rgb, low, high), 1.0);\n"
    "}\n";

static GLuint compile(GLenum type, const char *source, const char *extra) {
    GLuint shader = gl.CreateShader(type);
    const char *parts[] = {source, extra};
    gl.ShaderSource(shader, extra ? 2 : 1, parts, NULL);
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

/* Size the internal frame for a tile grid of grid_width x grid_height pixels. */
static int resize(unsigned grid_width, unsigned grid_height) {
    g.grid_width = grid_width;
    g.grid_height = grid_height;
    g.view_width = grid_width;
    g.pad_x = 0.0f;
    if (g.wide && grid_width * 9u < grid_height * 16u) {
        unsigned w16 = (grid_height * 16u + 4u) / 9u;
        if ((w16 - grid_width) & 1u) w16++;
        g.view_width = w16;
        g.pad_x = 0.5f * (float)(w16 - grid_width);
    }
    g.width = g.view_width * g.scale;
    g.height = grid_height * g.scale;
    g.color = target(g.color, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, g.width, g.height);
    g.depth = target(g.depth, GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, g.width, g.height);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.color, 0);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g.depth, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "katana-recomp: cannot create the %u x %u frame\n", g.width, g.height);
        return 0;
    }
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
            gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
        }
    }
    gl.Viewport(0, 0, (GLsizei)g.width, (GLsizei)g.height);
    gl.ClearColor(0, 0, 0, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    return 1;
}

void kr_gl_refine(int enabled) { g.refined = enabled != 0; }

void kr_gl_configure(unsigned msaa, int wide) {
    g.requested_msaa = msaa;
    g.wide = wide != 0;
}

int kr_gl_init(void *(*load)(const char *name), unsigned scale) {
    if (!load || scale < 1 || scale > 8) return 0;
#define X(ret, name, args) \
    gl.name = (ret (APIENTRY *) args)load("gl" #name); \
    if (!gl.name) { fprintf(stderr, "katana-recomp: OpenGL 3.3 is required (gl" #name " is missing)\n"); return 0; }
    GL_API(X)
#undef X

    GLuint vs = compile(GL_VERTEX_SHADER, vertex_source, NULL);
    GLuint fs = compile(GL_FRAGMENT_SHADER, fragment_source, video_filter);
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
    gl.GenFramebuffers(1, &g.fbo);
    if (!resize(640, 480)) return 0;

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
    for (unsigned m = 0; m < 2; m++)
        for (unsigned f = 0; f < 2; f++)
            for (unsigned s = 0; s < 3; s++)
                for (unsigned t = 0; t < 3; t++) {
                    GLuint id;
                    gl.GenSamplers(1, &id);
                    gl.SamplerParameteri(id, GL_TEXTURE_MIN_FILTER, shrink[m][f]);
                    gl.SamplerParameteri(id, GL_TEXTURE_MAG_FILTER, f ? GL_LINEAR : GL_NEAREST);
                    gl.SamplerParameteri(id, GL_TEXTURE_WRAP_S, wraps[s]);
                    gl.SamplerParameteri(id, GL_TEXTURE_WRAP_T, wraps[t]);
                    if (m && f && g.anisotropy > 1.0f)
                        gl.SamplerParameterf(id, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, g.anisotropy);
                    g.samplers[m][f][s][t] = id;
                }

#ifndef KR_GL_SCENE_ONLY
    g.recorder = kr_recorder_create();
    if (!g.recorder) {
        fprintf(stderr, "katana-recomp: out of memory for the scene recorder\n");
        return 0;
    }
    g.alpha_ref = 255;
    g.half_offset = 7;
    /* In save states: the lists the game has sent for the next render, which it may be
     * part-way through at a safe point, and the two registers kept here. */
    kr_state_part("renderer-lists", &(kr_state_code){kr_scene_state_size, kr_scene_state_save,
                                                     kr_scene_state_load, g.recorder}, KR_STATE_GAME);
    kr_state_block("renderer-alpha-reference", &g.alpha_ref, sizeof g.alpha_ref, KR_STATE_GAME);
    kr_state_block("renderer-half-offset", &g.half_offset, sizeof g.half_offset, KR_STATE_GAME);
    /* What a frame read back is drawn from: what the game sees, so GAME, as are the lists. */
    kr_state_block("renderer-kept-frames", g.kept, sizeof g.kept, KR_STATE_GAME);
    kr_state_block("renderer-kept-age", &g.kept_age, sizeof g.kept_age, KR_STATE_GAME);
#endif
    g.ready = 1;
    fprintf(stderr, "katana-recomp: OpenGL %s on %s, %u x %u%s%s, %s %gx\n", (const char *)gl.GetString(GL_VERSION),
            (const char *)gl.GetString(GL_RENDERER), g.width, g.height,
            g.wide ? " (16:9)" : "",
            g.samples == 8 ? " MSAA 8x" : g.samples == 4 ? " MSAA 4x" : g.samples == 2 ? " MSAA 2x" : "",
            "anisotropic filtering of pack images", (double)g.anisotropy);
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
#ifdef KR_GL_SCENE_ONLY
    (void)w;
    (void)h;
#else
    for (unsigned i = 0; i < 2u; i++)
        if (g.read_back[i].argb && kr_texpack_frame_copy(g.read_back[i].argb, g.read_back[i].width,
                                                         g.read_back[i].height, g.texels, w, h))
            return 1;
#endif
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
    t->replaced = replaced;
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
    if (!t->used || t->hash != hash || !t->id) {
        if (!decode(tsp, tcw, w, h)) return NULL;
        const uint32_t *image = g.texels;
        unsigned image_w = w, image_h = h;
        int replaced = 0, was_used = t->used;
        t->known = t->frame_copy = t->pending = 0;
        t->noted = 0;
        t->dump_later = 0;
        if (g.hooks.replace || g.hooks.dump || g.hooks.use) {
            uint64_t digest = kr_texpack_digest(w, h, g.texels);
            unsigned rw = 0, rh = 0;
            int later = 0;
            const uint32_t *r = g.hooks.replace ? g.hooks.replace(g.hooks.context, digest, &rw, &rh, &later) : NULL;
            t->digest = digest;
            t->known = 1;
            if (r && rw && rh) {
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
        upload(t, image, image_w, image_h, replaced);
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

#ifndef KR_GL_SCENE_ONLY
static void keep_frame(const kr_scene *scene);
#endif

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

/* Many games send the HUD and soft particles as ordinary polygons rather
 * than PVR sprites. For a square-cornered UV triangle both diagonally
 * opposite corners belong to the same atlas entry. Only reconstruct
 * samples inside that entry. Leave wrapping and skewed geometry alone. */
static void bound_atlas(vertex *v) {
    float left = fminf(v[0].u, fminf(v[1].u, v[2].u));
    float right = fmaxf(v[0].u, fmaxf(v[1].u, v[2].u));
    float top = fminf(v[0].v, fminf(v[1].v, v[2].v));
    float bottom = fmaxf(v[0].v, fmaxf(v[1].v, v[2].v));
    if (!(left < right && top < bottom && left >= 0 && top >= 0 && right <= 1 && bottom <= 1)) return;
    for (unsigned k = 0; k < 3; k++)
        if ((v[k].u != left && v[k].u != right) || (v[k].v != top && v[k].v != bottom)) return;
    /* Reversed U plus increasing V distinguishes a reconstruction bound
     * from a snapped hardware sprite and from the empty rectangle. */
    float rect[4] = {right, top, left, bottom};
    for (unsigned k = 0; k < 3; k++) memcpy(v[k].rect, rect, sizeof rect);
}

/* A sprite above scale 1 covers exactly the pixels it covers at scale 1 (kr_sprite.h):
 * Demolition's menu text has slivers between letters, less than a pixel wide and zero
 * texels wide, that draw nothing at 640 x 480 and drew thin lines at twice that. Its
 * samples are also kept half a texel inside its texture rectangle, which its moved edges
 * could otherwise reach past. The rectangle comes from one triangle: a sprite's two
 * triangles share the diagonal between opposite corners, so each spans the whole of it.
 * Returns 0 to leave the triangle as it is (no area to take planes from). */
static int add_sprite(const kr_triangle *t, vertex *out) {
    kr_sprite_corner in[3], moved[3];
    for (unsigned k = 0; k < 3; k++)
        in[k] = (kr_sprite_corner){t->v[k].x, t->v[k].y, t->v[k].q, out[k].u, out[k].v};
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
        if (g.scale > 1 && (t->pcw >> 29) == 5u) add_sprite(t, out);
        else if (g.refined && (t->pcw & 8u) &&
                 (((t->tsp >> 13) & 3u) != 1u || ((t->tcw >> 27) & 7u) == 3u)) bound_atlas(out);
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
        double x = (i & 1) ? ((double)width + (double)g.pad_x) : -(double)g.pad_x, y = (i & 2) ? height : 0;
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

static void draw(const batch *b, unsigned fb_x0, unsigned fb_y0, unsigned fb_x1, unsigned fb_y1) {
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
    if (x0 > x1 || y0 > y1) return;
    GLint sx0 = (g.wide && x0 == 0) ? 0 : (GLint)((x0 + (unsigned)g.pad_x) * g.scale);
    GLint sx1 = (g.wide && x1 >= g.grid_width - 1) ? (GLint)g.width : (GLint)((x1 + 1 + (unsigned)g.pad_x) * g.scale);
    if (sx1 <= sx0) return;
    gl.Scissor(sx0, (GLint)(g.height - (y1 + 1) * g.scale),
               (GLsizei)(sx1 - sx0), (GLsizei)((y1 - y0 + 1) * g.scale));

    int flags = 0;
    float u_scale = 1.0f;
    GLuint id = g.white, sampler = g.samplers[0][0][2][2];
    if (b->pcw & 8u) {
        texture *t = lookup(b->tsp, b->tcw);
        if (t && t->known && !t->frame_copy && !t->dump_later && g.hooks.use) note_use(t, b);   /* listed once dumped */
        if (t) {
            unsigned format = (b->tcw >> 27) & 7u, filter = (b->tsp >> 13) & 3u;
            int mip = (b->tcw >> 31) && (format == 5 || format == 6 || !(b->tcw & (1u << 26)));
            int linear = filter == 1 || (filter >= 2 && mip);
            unsigned s = (b->tsp & (1u << 16)) ? 2u : (b->tsp & (1u << 18)) ? 1u : 0u;
            unsigned v = (b->tsp & (1u << 15)) ? 2u : (b->tsp & (1u << 17)) ? 1u : 0u;
            id = t->id;
            int punch = b->list == 4;
            if (g.refined && !t->replaced && !t->frame_copy && format == 3 && !punch &&
                (b->tcw & (3u << 25)) == (3u << 25)) flags |= 512;
            /* A replacement can still be magnified. Bound its samples
             * to the same atlas rectangle, including additive effects. */
            if (g.refined && !linear &&
                (!punch || (!((b->tsp >> 19) & 1u) && ((b->tsp >> 6) & 3u) != 2u))) {
                flags |= 64;
                if (punch || (!(b->tsp & (1u << 19)) && (b->tsp >> 29) == 4u)) flags |= 128;
                if (punch && g.samples > 1) flags |= 256;
            }
            sampler = g.samplers[t->replaced][linear][s][v];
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
    gl.Uniform2f(g.u_uv_scale, u_scale, 1.0f);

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
    if (flags & 256) {
        gl.Enable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        gl.Enable(GL_SAMPLE_ALPHA_TO_ONE);
    }
    gl.DrawArrays(GL_TRIANGLES, (GLint)b->first, (GLsizei)b->count);
    if (flags & 256) {
        gl.Disable(GL_SAMPLE_ALPHA_TO_ONE);
        gl.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    }
    g.stats.batches++;
}

static void fail(const char *why) {
    g.stats.failed++;
    g.stats.last_error = why;
}

#ifndef KR_GL_SCENE_ONLY
static void render(int incomplete, int seen);
void kr_gl_render(int incomplete) { render(incomplete, 1); }
void kr_gl_render_quietly(int incomplete) { render(incomplete, 0); }

static void render(int incomplete, int seen) {
    if (!g.ready) return;
    uint8_t *vram = kr_vram_ptr();
    const char *error = NULL;
    const kr_scene *scene = kr_scene_select(g.recorder, vram, 8u << 20, reg(0x2C), reg(0x7C), reg(0x98),
                                            incomplete, &error);
    if (!scene) { fail(error ? error : "no_scene"); return; }
    if (scene->width > 1280 || scene->height > 480) { fail("tile_grid"); return; }
    /* What the game can see of a render is kept before any drawing, so that it does not
     * depend on the GPU, and a frame played again unseen (a rollback) keeps it too. */
    keep_frame(scene);
    if (!seen) return;
    uint32_t cull = reg(0x78) & 0x7fffffffu, depth = reg(0x88) & 0xfffffff0u;
    uint32_t clip_x = reg(0x68), clip_y = reg(0x6C), tag = reg(0x8C);
    kr_triangle plane;
    kr_raster_state state = {
        .sampler = {.texture = {vram, 8u << 20, kr_holly_ptr(0x005F9000u), 1024, reg(0xE4), reg(0x108)},
                    .half_offset = g.half_offset, .fog_ram = reg(0xB0), .fog_vert = reg(0xB4),
                    .fog_density = reg(0xB8), .clamp_max = reg(0xBC), .clamp_min = reg(0xC0)},
        .cull = (cull & 0x7f800000u) == 0x7f800000u ? 0 : kr_bits_f(cull),
        .background_q = (depth & 0x7f800000u) == 0x7f800000u ? 0 : kr_bits_f(depth),
        .background = 0xff000000u, .alpha_ref = g.alpha_ref,
        .xmin = clip_x & 2047u, .xmax = (clip_x >> 16) & 2047u,
        .ymin = clip_y & 1023u, .ymax = (clip_y >> 16) & 1023u
    };
    if (tag && kr_decode_background(vram, 8u << 20, reg(0x20), tag, &plane)) state.plane = &plane;
    for (unsigned i = 0; i < 128; i++) state.sampler.fog_table[i] = reg(0x200 + 4 * i);
    kr_gl_render_scene(scene, &state);
}
#endif

int kr_gl_render_scene(const kr_scene *scene, const kr_raster_state *state) {
    if (!g.ready) return 0;
    if (!scene || !state || !scene->regions || !scene->region_count || scene->segment_count > KR_MAX_SEGMENTS ||
        !scene->width || !scene->height || scene->width > 1280 || scene->height > 480) {
        fail("invalid_scene");
        return 0;
    }
    const kr_sampler *sampler = &state->sampler;
    if (!sampler->texture.vram || sampler->texture.vram_size < (8u << 20) ||
        !sampler->texture.palette || sampler->texture.palette_entries < 1024) {
        fail("texture_source");
        return 0;
    }
    if ((scene->width != g.grid_width || scene->height != g.grid_height) &&
        !resize(scene->width, scene->height)) { fail("frame_size"); return 0; }

    g.source = sampler->texture;
    g.cull = state->cull;
    g.alpha_ref = state->alpha_ref;
    g.half_offset = sampler->half_offset;
    double background_q = state->background_q >= 0 ? state->background_q : 0;

    /* Decode every segment once, chaining triangles by segment and list. */
    g.count = g.vertex_count = g.batch_count = 0;
    memset(g.first, 0, sizeof g.first);
    memset(g.last, 0, sizeof g.last);
    for (unsigned i = 0; i < scene->segment_count; i++) {
        kr_geometry_stats stats;
        g.segment = i;
        if (!kr_decode_segment(&scene->segments[i], collect, NULL, &stats)) { fail("decode"); return 0; }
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

    if (state->plane) add_background(state->plane, scene->width, scene->height);

    static const unsigned order[3] = {0, 4, 2};
    for (unsigned k = 0; k < passes; k++) {
        if (k && 2 * pass[k].clear_z > pass[k].tiles) {
            batch *b = new_batch();
            if (!b) { fail("allocation"); return 0; }
            b->clear_depth = 1;
        }
        int sorted = 2 * pass[k].presort <= pass[k].tiles;
        for (unsigned n = 0; n < 3; n++) {
            unsigned list = order[n], best = KR_NO_SEGMENT, most = 0;
            for (unsigned s = 0; s < scene->segment_count; s++)
                if (pass[k].votes[list][s] > most) { most = pass[k].votes[list][s]; best = s; }
            if (best == KR_NO_SEGMENT) continue;
            int sort_this = list == 2 && sorted;
            if (!add_list(best, list, sort_this, 0)) { fail("allocation"); return 0; }
            if (sort_this && k + 1 < passes && !add_list(best, list, 1, 1)) { fail("allocation"); return 0; }
        }
    }

    /* Draw. */
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.samples > 1 ? g.msaa_fbo : g.fbo);
    if (g.samples > 1) gl.Enable(0x809D /* GL_MULTISAMPLE */);
    gl.Viewport(0, 0, (GLsizei)g.width, (GLsizei)g.height);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.DepthMask(GL_TRUE);
    uint32_t bg = state->background;
    gl.ClearColor((float)((bg >> 16) & 255u) / 255, (float)((bg >> 8) & 255u) / 255,
                  (float)(bg & 255u) / 255, (float)(bg >> 24) / 255);
    gl.ClearDepth(background_q / (1.0 + background_q));
    gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    gl.UseProgram(g.program);
    gl.BindVertexArray(g.vao);
    gl.BindBuffer(GL_ARRAY_BUFFER, g.vbo);
    gl.BufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(g.vertex_count * sizeof(vertex)), g.vertices, GL_STREAM_DRAW);

    /* HALF_OFFSET bit 0 clear means pixels are sampled at their top-left corner. */
    gl.Uniform4f(g.u_view, 2.0f / (float)g.view_width, 2.0f / (float)g.grid_height,
                 (g.half_offset & 1u) ? 0.0f : 0.5f, g.pad_x);
    gl.Uniform1f(g.u_alpha_ref, (float)g.alpha_ref);
    rgb(g.u_fog_ram, sampler->fog_ram);
    rgb(g.u_fog_vert, sampler->fog_vert);
    uint32_t density = sampler->fog_density;
    int exponent = (int)(density & 255u);
    if (exponent >= 128) exponent -= 256;
    gl.Uniform1f(g.u_fog_density, (float)ldexp((double)((density >> 8) & 255u), exponent - 7));
    argb(g.u_clamp_max, sampler->clamp_max);
    argb(g.u_clamp_min, sampler->clamp_min);
    uint8_t table[256];
    for (unsigned i = 0; i < 128; i++) {
        uint32_t entry = sampler->fog_table[i];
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
    unsigned x0 = state->xmin, x1 = state->xmax, y0 = state->ymin, y1 = state->ymax;
    if (x1 > g.grid_width - 1) x1 = g.grid_width - 1;
    if (y1 > g.grid_height - 1) y1 = g.grid_height - 1;
    for (unsigned i = 0; i < g.batch_count; i++) draw(&g.batches[i], x0, y0, x1, y1);

    gl.Disable(GL_SCISSOR_TEST);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.DepthMask(GL_TRUE);
    gl.BindSampler(0, 0);
    if (g.samples > 1) {
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.msaa_fbo);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g.fbo);
        gl.BlitFramebuffer(0, 0, (GLint)g.width, (GLint)g.height, 0, 0, (GLint)g.width, (GLint)g.height,
                           GL_COLOR_BUFFER_BIT, GL_NEAREST);
        gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    }
    g.stats.triangles += g.count;
    g.stats.frames++;
    return 1;
}

#ifndef KR_GL_SCENE_ONLY
/* ---- frames the game reads back ------------------------------------------------------------------- */

/* Bytes per pixel of the frame buffer's write formats (FB_W_CTRL's pack mode). */
static unsigned frame_bytes(uint32_t mode) {
    return mode == 4 ? 3u : mode >= 5 ? 4u : 2u;
}

static uint64_t scene_digest(const kr_scene *s) {
    uint32_t head[3] = {s->width, s->height, s->segment_count};
    uint64_t h = mix_hash(UINT64_C(0xCBF29CE484222325), (const uint8_t *)head, sizeof head);
    for (unsigned i = 0; i < s->segment_count; i++) {
        uint64_t n = s->segments[i].count;
        h = mix_hash(h, (const uint8_t *)&n, sizeof n);
        for (size_t k = 0; k < s->segments[i].count; k++) {
            const kr_parameter *q = &s->segments[i].parameters[k];
            h = mix_hash(h, (const uint8_t *)q->data, 4u * q->count);
            h = mix_hash(h, (const uint8_t *)&q->list, sizeof q->list);
        }
    }
    return h;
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
    unsigned slot = 4;
    for (unsigned i = 0; i < 4 && slot == 4; i++)
        if (g.kept[i].age && g.kept[i].lo == lo) slot = i;
    if (slot == 4) {
        slot = 0;
        for (unsigned i = 1; i < 4; i++)
            if (g.kept[i].age < g.kept[slot].age) slot = i;
    }
    kept_frame *k = &g.kept[slot];
    *k = (kept_frame){
        .lo = lo, .hi = hi, .stride = stride, .control = control, .width = scene->width, .height = scene->height,
        .age = ++g.kept_age, .scene = scene_digest(scene),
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

void kr_gl_frame_read(uint32_t lo, uint32_t hi) {
    (void)hi;
    unsigned slot = 4;
    for (unsigned i = 0; i < 4 && slot == 4; i++)
        if (g.kept[i].age && g.kept[i].lo == lo) slot = i;
    if (!g.ready || slot == 4) return;
    const kept_frame *k = &g.kept[slot];
    uint32_t *argb = draw_again(k);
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
        kr_vram_written(k->lo + (uint32_t)((size_t)y * k->stride), (size_t)k->width * bytes);
    }
    unsigned slot_back = g.read_backs++ % 2u;       /* kept to know its copies by */
    free(g.read_back[slot_back].argb);
    g.read_back[slot_back].argb = argb;
    g.read_back[slot_back].width = k->width;
    g.read_back[slot_back].height = k->height;
}
#endif

/* The optional output pass samples the resolved scene including overlays.
 * Never filter into the texture the game sees. At large reduction factors
 * a single bilinear fetch would skip entire rows and columns of the image.
 * For enlargement and 1:1, recover local contrast, with each result bounded
 * by the surrounding samples to avoid a fringe on high-contrast lettering. */
static const char output_vert[] =
    "#version 330 core\n"
    "out vec2 uv;\n"
    "void main() {\n"
    "    uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

static const char output_frag[] =
    "#version 330 core\n"
    "in vec2 uv;\n"
    "out vec4 result;\n"
    "uniform sampler2D source;\n"
    "uniform vec2 step_uv;\n"
    "vec3 at(vec2 p) { return textureLod(source, p, 0.0).rgb; }\n"
    "void main() {\n"
    "    vec2 px = 1.0 / vec2(textureSize(source, 0));\n"
    "    float scale = max(step_uv.x / px.x, step_uv.y / px.y);\n"
    /* One bilinear fetch integrates two adjacent texels when sampled at
     * their weighted centre. Account for partial pixels at either edge,
     * including odd scale ratios such as 3:1 or 5:2. Bound the work when
     * the user shrinks the window to a thumbnail. */
    "    if (scale > 1.001) {\n"
    "        vec2 low = (uv - 0.5 * step_uv) / px;\n"
    "        vec2 high = (uv + 0.5 * step_uv) / px;\n"
    "        vec2 origin = floor(low + 0.0001);\n"
    "        vec3 sum = vec3(0.0);\n"
    "        if (scale <= 15.0) {\n"
    "            float area = 0.0;\n"
    "            for (float y = origin.y; y < high.y - 0.0001; y += 2.0) {\n"
    "                float h = min(y + 2.0, high.y) - max(y, low.y);\n"
    "                float sy = y + 0.5 + max(0.0, min(y + 2.0, high.y) - (y + 1.0)) / h;\n"
    "                for (float x = origin.x; x < high.x - 0.0001; x += 2.0) {\n"
    "                    float w = min(x + 2.0, high.x) - max(x, low.x);\n"
    "                    float sx = x + 0.5 + max(0.0, min(x + 2.0, high.x) - (x + 1.0)) / w;\n"
    "                    sum += at(vec2(sx, sy) * px) * (w * h);\n"
    "                    area += w * h;\n"
    "                }\n"
    "            }\n"
    "            result = vec4(sum / area, 1.0);\n"
    "        } else {\n"
    "            for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x)\n"
    "                sum += at(uv + ((vec2(x, y) + 0.5) / 8.0 - 0.5) * step_uv);\n"
    "            result = vec4(sum / 64.0, 1.0);\n"
    "        }\n"
    "        return;\n"
    "    }\n"
    "    vec2 x = vec2(px.x, 0.0), y = vec2(0.0, px.y);\n"
    "    vec3 c = at(uv), l = at(uv - x), r = at(uv + x), u = at(uv + y), d = at(uv - y);\n"
    "    vec3 lo = min(c, min(min(l, r), min(u, d)));\n"
    "    vec3 hi = max(c, max(max(l, r), max(u, d)));\n"
    "    float contrast = dot(hi - lo, vec3(0.25, 0.5, 0.25));\n"
    "    float strength = 0.42 * (1.0 - smoothstep(0.12, 0.65, contrast));\n"
    "    result = vec4(clamp(c + strength * (c - 0.25 * (l + r + u + d)), lo, hi), 1.0);\n"
    "}\n";

static int output_program(void) {
    if (g.output_prog) return 1;
    GLuint vs = compile(GL_VERTEX_SHADER, output_vert, NULL);
    GLuint fs = compile(GL_FRAGMENT_SHADER, output_frag, NULL);
    if (!vs || !fs) return 0;
    GLuint program = gl.CreateProgram();
    gl.AttachShader(program, vs);
    gl.AttachShader(program, fs);
    gl.LinkProgram(program);
    GLint ok = 0;
    gl.GetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) return 0;
    g.output_prog = program;
    gl.UseProgram(program);
    gl.Uniform1i(gl.GetUniformLocation(program, "source"), 0);
    g.output_step = gl.GetUniformLocation(program, "step_uv");
    return 1;
}

static int finish_picture(GLuint dest, int x, int y, int w, int h) {
    if (!g.refined || !w || !h) return 0;
    if (!output_program()) {
        fprintf(stderr, "katana-recomp: refined output unavailable, using the original presentation\n");
        g.refined = 0;
        return 0;
    }
    gl.BindFramebuffer(GL_FRAMEBUFFER, dest);
    gl.Viewport(x, y, w, h);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_BLEND);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.UseProgram(g.output_prog);
    gl.Uniform2f(g.output_step, 1.0f / (float)w, 1.0f / (float)h);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, g.color);
    gl.BindSampler(0, 0);
    gl.BindVertexArray(g.vao);
    gl.DrawArrays(GL_TRIANGLES, 0, 3);
    gl.BindVertexArray(0);
    gl.BindTexture(GL_TEXTURE_2D, 0);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    return 1;
}

/* A screenshot at internal resolution uses the same output pass as the
 * window. Allocate this scratch target only for requested readbacks. */
static int finish_readback(void) {
    if (!g.refined) return 0;
    if (!g.capture_fbo) gl.GenFramebuffers(1, &g.capture_fbo);
    if (g.capture_w != g.width || g.capture_h != g.height) {
        g.capture_color = target(g.capture_color, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, g.width, g.height);
        gl.BindFramebuffer(GL_FRAMEBUFFER, g.capture_fbo);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.capture_color, 0);
        int ok = gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
        if (!ok) return 0;
        g.capture_w = g.width;
        g.capture_h = g.height;
    }
    return finish_picture(g.capture_fbo, 0, 0, (int)g.width, (int)g.height);
}

void kr_gl_present(int window_width, int window_height) {
    if (!g.ready || window_width <= 0 || window_height <= 0) return;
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
    if (finish_picture(0, x, y, w, h)) return;
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo);
    gl.BlitFramebuffer(0, 0, (GLint)g.width, (GLint)g.height, x, y, x + w, y + h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
}

int kr_gl_read_rgb(uint8_t *out) {
    if (!g.ready || !out) return 0;
    size_t row = (size_t)g.width * 4u;
    uint8_t *rgba = malloc(row * g.height);
    if (!rgba) return 0;
    int finished = finish_readback();
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, finished ? g.capture_fbo : g.fbo);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl.ReadPixels(0, 0, (GLsizei)g.width, (GLsizei)g.height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (finished) gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    for (unsigned y = 0; y < g.height; y++) {
        const uint8_t *src = rgba + (size_t)(g.height - 1 - y) * row;    /* OpenGL rows run bottom-up */
        for (unsigned x = 0; x < g.width; x++) {
            *out++ = src[4 * x];
            *out++ = src[4 * x + 1];
            *out++ = src[4 * x + 2];
        }
    }
    free(rgba);
    return 1;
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
    "vec4 film(sampler2D src, vec2 uv, vec4 rect);\n"
    "in vec2 v_uv;\n"
    "uniform sampler2D u_tex;\n"
    "uniform vec4 u_tint;\n"
    "uniform bool u_video;\n"
    "out vec4 o_color;\n"
    "void main() {\n"
    "    if (u_video) o_color = film(u_tex, v_uv, vec4(0.0, 0.0, 1.0, 1.0));\n"
    "    else o_color = texture(u_tex, v_uv) * u_tint;\n"
    "}\n";

static int ov_ensure_pipeline(void) {
    if (!g.ready) return 0;
    if (g.ov_prog) return 1;
    GLuint vs = compile(GL_VERTEX_SHADER, ov_vert_src, NULL);
    GLuint fs = compile(GL_FRAGMENT_SHADER, ov_frag_src, video_filter);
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
    g.ov_u_video = gl.GetUniformLocation(g.ov_prog, "u_video");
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

static void blit_uv(unsigned tex_id, float x, float y, float w, float h,
                    float u0, float v0, float u1, float v1, uint32_t tint_rgba, int video) {
    if (!ov_ensure_pipeline() || !g.width || !g.height) return;
    float vw = g.view_width ? (float)g.view_width : 640.0f;
    float gh = g.grid_height ? (float)g.grid_height : 480.0f;
    float x0 = ((x + g.pad_x) / vw) * 2.0f - 1.0f;
    float x1 = ((x + w + g.pad_x) / vw) * 2.0f - 1.0f;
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
    gl.Uniform1i(g.ov_u_video, video);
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

void kr_gl_overlay_blit_uv(unsigned tex_id, float x, float y, float w, float h,
                           float u0, float v0, float u1, float v1, uint32_t tint_rgba) {
    blit_uv(tex_id, x, y, w, h, u0, v0, u1, v1, tint_rgba, 0);
}

void kr_gl_overlay_rect(float x, float y, float w, float h, uint32_t rgba) {
    kr_gl_overlay_blit_uv(0, x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, rgba);
}

void kr_gl_overlay_blit(unsigned tex_id, float x, float y, float w, float h, uint32_t tint_rgba) {
    kr_gl_overlay_blit_uv(tex_id, x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, tint_rgba);
}

int kr_gl_render_argb(const uint32_t *argb, unsigned width, unsigned height) {
    if (!g.ready || !argb || !width || !height || width > 16384 || height > 16384 ||
        !ov_ensure_pipeline()) return 0;
    if (!g.upload) gl.GenTextures(1, &g.upload);
    if (!g.upload) return 0;
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, g.upload);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)width, (GLsizei)height, 0,
                  GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    gl.Disable(GL_SCISSOR_TEST);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.ClearColor(0, 0, 0, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    float w = (float)g.grid_width, h = (float)g.grid_height;
    float scale = fminf(w / (float)width, h / (float)height);
    float dw = (float)width * scale, dh = (float)height * scale;
    blit_uv(g.upload, (w - dw) / 2, (h - dh) / 2, dw, dh, 0, 0, 1, 1, 0xffffffffu,
            g.refined && scale * g.scale > 1.0f);
    return 1;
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
    if (vx) *vx = nx * (float)g.view_width - g.pad_x;
    if (vy) *vy = ny * (float)g.grid_height;
}
