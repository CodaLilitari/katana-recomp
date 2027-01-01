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
    "uniform bool linearLight;\n"
    "uniform float sharpness;\n"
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
    /* Optional reduction in linear light. Treat the completed 8-bit image as
     * sRGB. Integrate actual texel coverage, including the two partial borders
     * on a non-integral fit. Bound the cost for a very small/minimised window. */
    "vec3 decodeSRGB(vec3 rgb) {\n"
    "    return mix(pow((rgb+.055)/1.055, vec3(2.4)), rgb/12.92, lessThanEqual(rgb, vec3(.04045)));\n"
    "}\n"
    "vec3 reduceLinear(vec2 size) {\n"
    "    vec2 lo = uv*size - .5*footprint, hi = lo + footprint;\n"
    "    vec3 sum = vec3(0);\n"
    "    if (max(footprint.x, footprint.y) <= 8.) {\n"
    "        ivec2 first = ivec2(floor(lo)), end = ivec2(ceil(hi));\n"
    "        for (int j = first.y; j < end.y; ++j) for (int i = first.x; i < end.x; ++i) {\n"
    "            vec2 p = vec2(i,j);\n"
    "            vec2 w = min(hi, p+1.) - max(lo, p);\n"
    "            sum += w.x*w.y * decodeSRGB(at(ivec2(i,j)));\n"
    "        }\n"
    "        sum /= footprint.x * footprint.y;\n"
    "    } else {\n"
    "        for (int j = 0; j < 8; ++j) for (int i = 0; i < 8; ++i)\n"
    "            sum += decodeSRGB(at(ivec2(floor(lo + (vec2(i,j)+.5)*footprint/8.)))) / 64.;\n"
    "    }\n"
    "    return mix(1.055 * pow(max(sum, vec3(0)), vec3(1./2.4)) - .055,\n"
    "               12.92 * sum, lessThanEqual(sum, vec3(.0031308)));\n"
    "}\n"
    /* One display-pixel radius when reducing, one source pixel when enlarging.
     * Roll off at hard edges. Clamp each channel to the local range so a
     * subtitle, a thin wire or a flat sky cannot acquire a bright/dark halo. */
    "vec3 sharpen(vec3 c, vec2 stepUV) {\n"
    "    vec2 x = vec2(stepUV.x, 0.), y = vec2(0., stepUV.y);\n"
    "    vec3 a = texture(picture, uv-x).rgb, b = texture(picture, uv+x).rgb;\n"
    "    vec3 d = texture(picture, uv-y).rgb, e = texture(picture, uv+y).rgb;\n"
    "    vec3 lo = min(c, min(min(a,b), min(d,e)));\n"
    "    vec3 hi = max(c, max(max(a,b), max(d,e)));\n"
    "    float gain = sharpness * (1. - smoothstep(.25, .85, contrast(hi-lo)));\n"
    "    return clamp(c + gain * (c - .25*(a+b+d+e)), lo, hi);\n"
    "}\n"
    "void main() {\n"
    "    vec2 size = vec2(textureSize(picture, 0));\n"
    "    float f = max(footprint.x, footprint.y);\n"
    "    vec3 c;\n"
    "    if (linearLight && f > 1.001) {\n"
    "        c = reduceLinear(size);\n"
    "    } else if (f > 3.) {\n"
    /* A bounded grid for unusually small windows. */
    "        c = vec3(0);\n"
    "        for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++)\n"
    "            c += texture(picture, uv + ((vec2(i,j) - 1.5) * .25 * footprint / size)).rgb / 16.;\n"
    "    } else {\n"
    "        c = all(lessThan(abs(footprint-1.), vec2(.00001))) ? texture(picture, uv).rgb : scaleImage(uv*size-.5);\n"
    "        if (f <= 1.001) c = corner(c, 1./size);\n"
    "    }\n"
    "    if (sharpness > 0.) c = sharpen(c, max(footprint, vec2(1.))/size);\n"
    "    colour = vec4(c, 1.);\n"
    "}\n";
#endif
