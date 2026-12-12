#version 460
// SPDX-License-Identifier: MIT
// Catmull-Rom with the two positive central weights combined by bilinear
// sampling. Drop the four small corner products and renormalize the five
// remaining samples to preserve constants.

layout (location = 0) out vec4 out_colour;
layout (binding = 0) uniform sampler2D src;
layout (std140, binding = 0) uniform Up {
    vec4 frag;
    vec4 map;
    vec4 lim;
    vec4 misc;
    ivec4 box;
};

#ifdef O2N_TM
vec3 tonemap(vec3 c)
{
    c = max(c, vec3(0.0));
    return c / (1.0 + max(max(c.r, c.g), c.b));
}

vec3 untonemap(vec3 c)
{
    c = clamp(c, vec3(0.0), vec3(1.0 - 1.0 / 4096.0));
    return c / (1.0 - max(max(c.r, c.g), c.b));
}
#endif

vec4 tap(vec2 p)
{
    vec4 c = textureLod(src, clamp(p, lim.xy, lim.zw) * misc.xy, 0.0);
#ifdef O2N_TM
    c.rgb = tonemap(c.rgb);
#endif
    return c;
}

void main()
{
    vec2 o = vec2(gl_FragCoord.x + frag.x, gl_FragCoord.y * frag.y + frag.z);
    vec2 p = o * map.xy + map.zw - 0.5;
    vec2 f = fract(p), g = 1.0 - f;
    vec2 w0 = -0.5 * f * g * g;
    vec2 w3 = -0.5 * g * f * f;
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w12 = 1.0 - w0 - w3;
    vec2 base = floor(p) + 0.5;
    vec2 centre = base + w2 / w12;
    vec4 c = tap(centre) * (w12.x * w12.y);
    c += (tap(vec2(base.x - 1.0, centre.y)) * w0.x +
          tap(vec2(base.x + 2.0, centre.y)) * w3.x) * w12.y;
    c += (tap(vec2(centre.x, base.y - 1.0)) * w0.y +
          tap(vec2(centre.x, base.y + 2.0)) * w3.y) * w12.x;
    c /= 1.0 - (w0.x + w3.x) * (w0.y + w3.y);
#ifdef O2N_TM
    c.rgb = untonemap(c.rgb);
#endif
    out_colour = c;
}
