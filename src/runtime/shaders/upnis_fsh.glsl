#version 460
// SPDX-License-Identifier: MIT
// NIS option. Six taps estimate coherent edge detail: four cell corners
// and a symmetric pair along the tangent. Limit the sharpening by local
// contrast and clamp it to the cell's range. Checkerboards have little
// coherent gradient and keep the bilinear result.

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

vec4 colour(vec4 c)
{
#ifdef O2N_TM
    c.rgb = tonemap(c.rgb);
#endif
    return c;
}

vec4 fetch(ivec2 p)
{
    return colour(texelFetch(src, clamp(p, box.xy, box.zw), 0));
}

vec3 tap(vec2 p)
{
    return colour(textureLod(src, clamp(p, lim.xy, lim.zw) * misc.xy, 0.0)).rgb;
}

void main()
{
    vec2 o = vec2(gl_FragCoord.x + frag.x, gl_FragCoord.y * frag.y + frag.z);
    vec2 p = o * map.xy + map.zw - 0.5;
    ivec2 q = ivec2(floor(p));
    vec2 f = fract(p);
    vec4 a = fetch(q);
    vec4 b = fetch(q + ivec2(1, 0));
    vec4 c = fetch(q + ivec2(0, 1));
    vec4 d = fetch(q + ivec2(1, 1));
    vec4 base = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
    const vec3 luma = vec3(0.299, 0.587, 0.114);
    vec4 l = vec4(dot(a.rgb, luma), dot(b.rgb, luma), dot(c.rgb, luma), dot(d.rgb, luma));
    vec2 g = vec2(l.y + l.w - l.x - l.z, l.z + l.w - l.x - l.y);
    float cross_delta = abs(l.x - l.y - l.z + l.w);
    float energy = dot(g, g);
    vec2 normal = g * inversesqrt(max(energy, 1e-6));
    float edge = energy / (energy + cross_delta * cross_delta + 0.0025);
    vec3 lo = min(min(a.rgb, b.rgb), min(c.rgb, d.rgb));
    vec3 hi = max(max(a.rgb, b.rgb), max(c.rgb, d.rgb));

    vec2 tangent = vec2(-normal.y, normal.x);
    vec3 along = 0.5 * (tap(p + 0.5 + tangent * 0.75) + tap(p + 0.5 - tangent * 0.75));
    vec3 cell = 0.25 * (a.rgb + b.rgb + c.rgb + d.rgb);
    vec3 detail = clamp(along - cell, -(hi - lo) * 0.25, (hi - lo) * 0.25);
    vec3 rgb = clamp(base.rgb + edge * (0.30 * (along - base.rgb) + 0.18 * detail), lo, hi);
#ifdef O2N_TM
    rgb = untonemap(rgb);
#endif
    out_colour = vec4(rgb, base.a);
}
