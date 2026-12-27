/* Optional movie reconstruction for kr_gl.c. The decoded surface and the game
 * stay on their original clock. Input and output both have row 0 at the top.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_CINEMA_GL_H
#define KR_CINEMA_GL_H

#include "kr_cinema.h"

/* Recover centred 4:2:0 colour from the original UYVY bytes. Guide chroma by
 * luma within four cells, regularise the fit and keep it in the local range.
 * Only soften weak 8x8 boundaries. A small temporal contribution is confined to
 * stable colour and luma neighbourhoods. Keep raw luma in A for motion checks. */
static const char cinema_prepare[] =
    "#version 330 core\n"
    "uniform sampler2D pairs;\n"
    "uniform sampler2D previous;\n"
    "uniform int history;\n"
    "out vec4 result;\n"
    "vec4 raw(ivec2 p) {\n"
    "    return round(texelFetch(pairs, clamp(p, ivec2(0), textureSize(pairs, 0)-1), 0)*255.);\n"
    "}\n"
    "float luma(ivec2 p) {\n"
    "    p = clamp(p, ivec2(0), textureSize(previous, 0)-1);\n"
    "    vec4 ab = raw(ivec2(p.x/2,p.y));\n"
    "    return (p.x&1)==0 ? ab.g : ab.a;\n"
    "}\n"
    "vec3 cell(ivec2 p) {\n"
    "    p = clamp(p, ivec2(0), textureSize(previous, 0)/2-1);\n"
    "    vec4 a = raw(ivec2(p.x,p.y*2)), b = raw(ivec2(p.x,p.y*2+1));\n"
    "    return vec3((a.g+a.a+b.g+b.a)*.25, a.rb-128.);\n"
    "}\n"
    "float seam(float y, ivec2 p, ivec2 d) {\n"
    "    float other = luma(p+d);\n"
    "    float step = other-y;\n"
    "    float sides = abs(luma(p-d)-y)+abs(luma(p+2*d)-other);\n"
    "    return .30*step*(1.-smoothstep(3.,13.,abs(step)+sides));\n"
    "}\n"
    "float changed(ivec2 p) {\n"
    "    p = clamp(p, ivec2(0), textureSize(previous, 0)-1);\n"
    "    return abs(luma(p)-texelFetch(previous,p,0).a);\n"
    "}\n"
    "void main() {\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    float y = luma(p);\n"
    "    vec2 pos = (vec2(p)-.5)*.5, t = fract(pos);\n"
    "    ivec2 q = ivec2(floor(pos));\n"
    "    vec3 a = cell(q), b = cell(q+ivec2(1,0));\n"
    "    vec3 c = cell(q+ivec2(0,1)), d = cell(q+ivec2(1,1));\n"
    "    vec3 mean = mix(mix(a,b,t.x),mix(c,d,t.x),t.y);\n"
    "    a -= mean; b -= mean; c -= mean; d -= mean;\n"
    "    vec3 cov = mix(mix(a*a.x,b*b.x,t.x),mix(c*c.x,d*d.x,t.x),t.y);\n"
    "    vec2 uv = mean.yz+cov.yz*clamp((y-mean.x)/(cov.x+144.),-.05,.05);\n"
    "    uv = clamp(uv,mean.yz+min(min(a.yz,b.yz),min(c.yz,d.yz)),\n"
    "                  mean.yz+max(max(a.yz,b.yz),max(c.yz,d.yz)));\n"
    "    ivec2 dx = ivec2(1,0), dy = ivec2(0,1);\n"
    "    float z = y;\n"
    "    if ((p.x&7)==0) z += seam(y,p,-dx);\n"
    "    if ((p.x&7)==7) z += seam(y,p,dx);\n"
    "    if ((p.y&7)==0) z += seam(y,p,-dy);\n"
    "    if ((p.y&7)==7) z += seam(y,p,dy);\n"
    "    vec3 v = vec3(z,uv);\n"
    "    if (history!=0) {\n"
    "        vec3 old = texelFetch(previous,p,0).rgb;\n"
    "        float delta = max(changed(p),max(max(changed(p-dx),changed(p+dx)),\n"
    "                                         max(changed(p-dy),changed(p+dy))));\n"
    "        delta = max(delta,length(uv-old.yz)*1.5);\n"
    "        v = mix(v,old,.32*(1.-smoothstep(2.,7.,delta)));\n"
    "    }\n"
    "    result = vec4(v,y);\n"
    "}\n";

/* Bounded cubic reconstruction. A coherent diagonal in the local structure
 * tensor favours the two samples along that diagonal. Use the same matrix and
 * code range as kr_texture.c, converting to RGB only after reconstruction. */
static const char cinema_enlarge[] =
    "#version 330 core\n"
    "in vec2 uv;\n"
    "uniform sampler2D plane;\n"
    "out vec4 colour;\n"
    "vec3 at(ivec2 p) {\n"
    "    return texelFetch(plane,clamp(p,ivec2(0),textureSize(plane,0)-1),0).rgb;\n"
    "}\n"
    "vec4 weights(float t) {\n"
    "    float r = 1.-t, k = .64*t*r;\n"
    "    return vec4(-k*r, r*r*(1.+2.*t)+k*t, t*t*(1.+2.*r)+k*r, -k*t);\n"
    "}\n"
    "vec2 slope(float a, float b, float c, float d) {\n"
    "    return vec2(b-a+d-c,c-a+d-b);\n"
    "}\n"
    "vec2 tensor(vec2 s) {\n"
    "    return vec2(2.*s.x*s.y,dot(s,s));\n"
    "}\n"
    "void main() {\n"
    "    vec2 pos = uv*vec2(textureSize(plane,0))-.5, f = fract(pos);\n"
    "    ivec2 p = ivec2(floor(pos));\n"
    "    vec3 a = at(p+ivec2(-1,-1)), b = at(p+ivec2(0,-1));\n"
    "    vec3 c = at(p+ivec2(1,-1)), d = at(p+ivec2(2,-1));\n"
    "    vec3 e = at(p+ivec2(-1,0)), g = at(p), h = at(p+ivec2(1,0)), i = at(p+ivec2(2,0));\n"
    "    vec3 j = at(p+ivec2(-1,1)), k = at(p+ivec2(0,1));\n"
    "    vec3 l = at(p+ivec2(1,1)), m = at(p+ivec2(2,1));\n"
    "    vec3 n = at(p+ivec2(-1,2)), o = at(p+ivec2(0,2));\n"
    "    vec3 q = at(p+ivec2(1,2)), r = at(p+ivec2(2,2));\n"
    "    vec4 s = weights(f.x), t = weights(f.y);\n"
    "    vec3 v = (s.x*a+s.y*b+s.z*c+s.w*d)*t.x+(s.x*e+s.y*g+s.z*h+s.w*i)*t.y\n"
    "            +(s.x*j+s.y*k+s.z*l+s.w*m)*t.z+(s.x*n+s.y*o+s.z*q+s.w*r)*t.w;\n"
    "    vec2 edge = 2.*tensor(slope(g.x,h.x,k.x,l.x))\n"
    "              + tensor(slope(b.x,c.x,g.x,h.x)) + tensor(slope(k.x,l.x,o.x,q.x))\n"
    "              + tensor(slope(e.x,g.x,j.x,k.x)) + tensor(slope(h.x,i.x,l.x,m.x));\n"
    "    float dir = edge.x/(edge.y+1600.);\n"
    "    vec2 u = 1.-f;\n"
    "    float tri = dir>0. ? min(f.x*f.y,u.x*u.y) : -min(u.x*f.y,f.x*u.y);\n"
    "    v += (h+k-g-l)*tri*(.73*smoothstep(.48,.98,abs(dir)));\n"
    /* The blur and its variance slide continuously across texel boundaries.
     * Restrict local contrast to real edges, then enforce the 2x2 envelope. */
    "    vec4 sx = .25*vec4(u.x,1.+u.x,1.+f.x,f.x);\n"
    "    vec4 sy = .25*vec4(u.y,1.+u.y,1.+f.y,f.y);\n"
    "    vec3 soft = (sx.x*a+sx.y*b+sx.z*c+sx.w*d)*sy.x+(sx.x*e+sx.y*g+sx.z*h+sx.w*i)*sy.y\n"
    "              + (sx.x*j+sx.y*k+sx.z*l+sx.w*m)*sy.z+(sx.x*n+sx.y*o+sx.z*q+sx.w*r)*sy.w;\n"
    "    vec4 y0 = vec4(a.x,b.x,c.x,d.x), y1 = vec4(e.x,g.x,h.x,i.x);\n"
    "    vec4 y2 = vec4(j.x,k.x,l.x,m.x), y3 = vec4(n.x,o.x,q.x,r.x);\n"
    "    float power = dot(sx,sy.x*y0*y0+sy.y*y1*y1+sy.z*y2*y2+sy.w*y3*y3);\n"
    "    float strength = .40*smoothstep(196.,1764.,power-soft.x*soft.x);\n"
    "    v += clamp(v-soft,vec3(-36.),vec3(36.))*strength*vec3(1.,.65,.65);\n"
    "    v = clamp(v,min(min(g,h),min(k,l)),max(max(g,h),max(k,l)));\n"
    "    vec3 rgb = v.x + vec3(44.*v.z,-11.*v.y-22.*v.z,55.*v.y)/32.;\n"
    "    colour = vec4(floor(clamp(rgb,0.,255.)+.0001)/255.,1.);\n"
    "}\n";

/* One optional surface per renderer. GL objects live with the context, as
 * for the other passes. Swap the two input buffers only on distinct frames. */
static struct {
    GLuint prepare, enlarge, vao, fbo, pairs, plane[2], rgb;
    GLint history;
    unsigned lines, width, height, valid, index;
    uint8_t *incoming, *last;
} cinema;

static void cinema_reset(void) { cinema.valid = 0; }

static GLuint cinema_program(GLuint vertex_shader, const char *fragment) {
    GLuint fs = compile(GL_FRAGMENT_SHADER, fragment);
    if (!fs) return 0;
    GLuint program = gl.CreateProgram();
    gl.AttachShader(program, vertex_shader);
    gl.AttachShader(program, fs);
    gl.LinkProgram(program);
    GLint ok = 0;
    gl.GetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {0};
        gl.GetProgramInfoLog(program, sizeof log, NULL, log);
        fprintf(stderr, "katana-recomp: movie shader link failed:\n%s\n", log);
        return 0;
    }
    return program;
}

static int cinema_init(unsigned lines) {
    if (lines != 1080 && lines != 2160) return 0;
    if (cinema.lines) return cinema.lines == lines;
    GLuint vs = compile(GL_VERTEX_SHADER, present_vertex);
    if (!vs) return 0;
    cinema.prepare = cinema_program(vs, cinema_prepare);
    cinema.enlarge = cinema_program(vs, cinema_enlarge);
    if (!cinema.prepare || !cinema.enlarge) return 0;
    gl.GenVertexArrays(1, &cinema.vao);
    gl.GenFramebuffers(1, &cinema.fbo);
    gl.UseProgram(cinema.prepare);
    gl.Uniform1i(gl.GetUniformLocation(cinema.prepare, "pairs"), 0);
    gl.Uniform1i(gl.GetUniformLocation(cinema.prepare, "previous"), 1);
    cinema.history = gl.GetUniformLocation(cinema.prepare, "history");
    gl.UseProgram(cinema.enlarge);
    gl.Uniform1i(gl.GetUniformLocation(cinema.enlarge, "plane"), 0);
    gl.UseProgram(0);
    if (gl.GetError() || !cinema.vao || !cinema.fbo || cinema.history < 0) return 0;
    cinema.lines = lines;
    return 1;
}

static void cinema_release(void) {
    cinema_reset();
    free(cinema.incoming);
    free(cinema.last);
    cinema.incoming = cinema.last = NULL;
    cinema.width = cinema.height = 0;
    GLuint ids[] = {cinema.pairs, cinema.plane[0], cinema.plane[1], cinema.rgb};
    gl.DeleteTextures(4, ids);
    cinema.pairs = cinema.plane[0] = cinema.plane[1] = cinema.rgb = 0;
}

static void cinema_disable(void) {
    cinema_release();
    cinema.lines = 0;
    fprintf(stderr, "katana-recomp: movie filter unavailable, reverting to standard textures\n");
}

/* Allocate in advance of the copy. No GPU upload on a repeated frame. */
static int cinema_reserve(unsigned w, unsigned h) {
    if (!cinema.lines || !w || !h || w > 1024 || h > 1024 || w % 4 || h % 2) return 0;
    if (w == cinema.width && h == cinema.height) return 1;
    cinema_reset();
    free(cinema.incoming);
    free(cinema.last);
    cinema.incoming = malloc(2u*w*h);
    cinema.last = malloc(2u*w*h);
    if (!cinema.incoming || !cinema.last) {
        cinema_disable();
        return 0;
    }
    cinema.width = w;
    cinema.height = h;
    cinema.pairs = target(cinema.pairs, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w/2, h);
    for (unsigned i = 0; i < 2; i++)
        cinema.plane[i] = target(cinema.plane[i], GL_RGBA16F, GL_RGBA, GL_FLOAT, w, h);
    if (!cinema.rgb)
        cinema.rgb = target(0, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, cinema.lines*4/3, cinema.lines);
    if (gl.GetError() || !cinema.rgb || !cinema.pairs || !cinema.plane[0] || !cinema.plane[1]) {
        cinema_disable();
        return 0;
    }
    return 1;
}

static int cinema_pass(GLuint dst, unsigned w, unsigned h) {
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 0;
    gl.Viewport(0, 0, (GLsizei)w, (GLsizei)h);
    gl.DrawArrays(GL_TRIANGLES, 0, 3);
    return gl.GetError() == GL_NO_ERROR;
}

/* Called just before the normal draw path establishes its full GL state.
 * Returns 0 on failure, 1 for an exact repeat, 2 for newly reconstructed pixels. */
static int cinema_frame(void) {
    unsigned w = cinema.width, h = cinema.height, next = cinema.index ^ 1u;
    if (!cinema.lines || !w || !h) return 0;
    if (cinema.valid && !memcmp(cinema.incoming, cinema.last, 2u*w*h)) return 1;
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.BindFramebuffer(GL_FRAMEBUFFER, cinema.fbo);
    gl.BindVertexArray(cinema.vao);
    gl.UseProgram(cinema.prepare);
    gl.Uniform1i(cinema.history, (GLint)cinema.valid);
    gl.ActiveTexture(GL_TEXTURE1);
    gl.BindSampler(1, 0);
    gl.BindTexture(GL_TEXTURE_2D, cinema.plane[cinema.index]);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindSampler(0, 0);
    gl.BindTexture(GL_TEXTURE_2D, cinema.pairs);
    gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)(w/2), (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, cinema.incoming);
    int ok = cinema_pass(cinema.plane[next], w, h);
    if (ok) {
        gl.UseProgram(cinema.enlarge);
        gl.BindTexture(GL_TEXTURE_2D, cinema.plane[next]);
        ok = cinema_pass(cinema.rgb, cinema.lines*4/3, cinema.lines);
    }
    gl.ActiveTexture(GL_TEXTURE1);
    gl.BindTexture(GL_TEXTURE_2D, 0);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, 0);
    if (!ok) {
        cinema_disable();
        return 0;
    }
    uint8_t *tmp = cinema.last;
    cinema.last = cinema.incoming;
    cinema.incoming = tmp;
    cinema.index = next;
    cinema.valid = 1;
    return 2;
}

#endif
