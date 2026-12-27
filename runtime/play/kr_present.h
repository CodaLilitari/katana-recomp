/* Optional presentation pass. It samples the completed colour buffer only.
 * No knowledge of game geometry or textures, no feedback into the next frame.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_PRESENT_H
#define KR_PRESENT_H

static const char present_vertex[] =
    "#version 330 core\n"
    "out vec2 uv;\n"
    "void main() {\n"
    "    uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

static const char present_fragment[] =
    "#version 330 core\n"
    "in vec2 uv;\n"
    "out vec4 colour;\n"
    "uniform sampler2D picture;\n"
    "uniform vec2 footprint;\n"         /* source pixels per window pixel */
    "vec3 at(ivec2 p) {\n"
    "    return texelFetch(picture, clamp(p, ivec2(0), textureSize(picture, 0)-1), 0).rgb;\n"
    "}\n"
    /* Integrate the footprint when reducing, reconstruct with a cubic
     * through the two middle samples when magnifying. */
    "vec4 weights(float t, float size) {\n"
    "    if (size > 1.001) {\n"
    "        vec4 d = vec4(-1, 0, 1, 2) - t;\n"
    "        return clamp(0.5 * (1.0 + size) - abs(d), 0.0, 1.0) / size;\n"
    "    }\n"
    "    float s = t*t, q = s*t;\n"
    "    return vec4(-.5*t+s-.5*q, 1.-2.5*s+1.5*q, .5*t+2.*s-1.5*q, .5*q-.5*s);\n"
    "}\n"
    "vec3 scaleImage(vec2 p) {\n"
    "    ivec2 b = ivec2(floor(p));\n"
    "    vec2 t = fract(p);\n"
    "    vec4 x = weights(t.x, footprint.x), y = weights(t.y, footprint.y);\n"
    "    vec3 c = vec3(0), lo = vec3(1), hi = vec3(0);\n"
    "    for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) {\n"
    "        vec3 s = at(b + ivec2(i-1, j-1));\n"
    "        c += x[i] * y[j] * s;\n"
    "        if (i >= 1 && i <= 2 && j >= 1 && j <= 2) { lo = min(lo, s); hi = max(hi, s); }\n"
    "    }\n"
    /* Restrain ringing next to high-contrast glyphs. Area averages already
     * lie inside their footprint, which can include more than four texels. */
    "    return max(footprint.x, footprint.y) > 1.001 ? c : clamp(c, lo, hi);\n"
    "}\n"
    "float contrast(vec3 a) { return max(abs(a.r), max(abs(a.g), abs(a.b))); }\n"
    /* Look for a corner of a stair step. Two neighbours must agree on
     * the other side of the edge, and the other two on this side.
     * Leave straight lines, thin strokes and smooth shading alone. */
    "vec3 corner(vec3 c, vec2 texel) {\n"
    "    vec3 a = texture(picture, uv + vec2(texel.x, 0)).rgb;\n"
    "    vec3 b = texture(picture, uv - vec2(texel.x, 0)).rgb;\n"
    "    vec3 d = texture(picture, uv + vec2(0, texel.y)).rgb;\n"
    "    vec3 e = texture(picture, uv - vec2(0, texel.y)).rgb;\n"
    "    if (contrast(a-c) < contrast(b-c)) { vec3 tmp = a; a = b; b = tmp; }\n"
    "    if (contrast(d-c) < contrast(e-c)) { vec3 tmp = d; d = e; e = tmp; }\n"
    "    float across = min(contrast(a-c), contrast(d-c));\n"
    "    float along = max(contrast(a-d), max(contrast(b-c), contrast(e-c)));\n"
    "    float confidence = smoothstep(.055, .24, across - 1.6 * along);\n"
    "    return mix(c, .5 * (a+d), .22 * confidence);\n"
    "}\n"
    "void main() {\n"
    "    vec2 size = vec2(textureSize(picture, 0));\n"
    "    float f = max(footprint.x, footprint.y);\n"
    "    vec3 c;\n"
    "    if (f > 3.) {\n"
    /* A bounded grid for unusually small windows. */
    "        c = vec3(0);\n"
    "        for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++)\n"
    "            c += texture(picture, uv + ((vec2(i,j) - 1.5) * .25 * footprint / size)).rgb / 16.;\n"
    "    } else {\n"
    "        c = all(lessThan(abs(footprint-1.), vec2(.00001))) ? texture(picture, uv).rgb : scaleImage(uv*size-.5);\n"
    "        if (f <= 1.001) c = corner(c, 1./size);\n"
    "    }\n"
    "    colour = vec4(c, 1.);\n"
    "}\n";
#endif
