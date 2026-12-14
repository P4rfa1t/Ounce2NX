#version 460
// SPDX-License-Identifier: MIT
// FXAA 3.11 Console after Timothy Lottes's directional edge filter.
// Four bilinear corner probes and one centre tap find the luma range and
// edge direction. Only a detected edge needs the four directional taps.

layout (location = 0) out vec4 out_colour;
layout (binding = 0) uniform sampler2D src;
layout (std140, binding = 0) uniform Up {
    vec4 frag; // output position: x = fc.x + frag.x, y = fc.y * frag.y + frag.z
    vec4 map;  // source texel coordinate = output position * map.xy + map.zw
    vec4 lim;  // texel centres of the crop's edges
    vec4 misc; // xy: 1 / texture size
    ivec4 box; // first and last texel of the crop
};

#ifdef O2N_TM
// The tone-mapped variant (o2n/upscale.h; app/Makefile defines O2N_TM):
// the source is linear light, read through c / (1 + max(r, g, b)), and
// the result goes back through c / (1 - max(r, g, b)).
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

// The source at texel coordinate s, kept inside the crop.
vec4 raw(vec2 s)
{
    return textureLod(src, clamp(s, lim.xy, lim.zw) * misc.xy, 0.0);
}

// The colour FXAA works on: the source, tone-mapped in that variant.
vec4 colour(vec2 s)
{
    vec4 c = raw(s);
#ifdef O2N_TM
    c.rgb = tonemap(c.rgb);
#endif
    return c;
}

float luma(vec3 c)
{
    float l = dot(c, vec3(0.299, 0.587, 0.114));
#ifdef O2N_TM
    l = sqrt(l);
#endif
    return l;
}

void main()
{
    vec2 s = vec2(gl_FragCoord.x + frag.x, gl_FragCoord.y * frag.y + frag.z) * map.xy + map.zw;
    vec4 centre = raw(s);
    vec3 centre_rgb = centre.rgb;
#ifdef O2N_TM
    centre_rgb = tonemap(centre_rgb);
#endif
    float m = luma(centre_rgb);
    float nw = luma(colour(s + vec2(-0.5, -0.5)).rgb);
    float ne = luma(colour(s + vec2( 0.5, -0.5)).rgb);
    float sw = luma(colour(s + vec2(-0.5,  0.5)).rgb);
    float se = luma(colour(s + vec2( 0.5,  0.5)).rgb);
    float lo = min(min(nw, ne), min(sw, se));
    float hi = max(max(nw, ne), max(sw, se));
    float across = sw - ne, along = se - nw;
    vec2 edge = vec2(across + along, across - along);
    float len2 = dot(edge, edge);
    if (max(hi, m) - min(lo, m) < max(0.05, hi * 0.125) || len2 < 1e-8) {
        out_colour = centre;
        return;
    }
    vec2 dir = edge * inversesqrt(len2);
    vec2 near = 0.5 * dir;
    vec2 far = clamp(dir / max(8.0 * min(abs(dir.x), abs(dir.y)), 1e-4), -2.0, 2.0);
    vec4 inner = 0.5 * (colour(s - near) + colour(s + near));
    vec4 outer = 0.5 * inner + 0.25 * (colour(s - far) + colour(s + far));
    float candidate = luma(outer.rgb);
    vec4 result = candidate < lo || candidate > hi ? inner : outer;
#ifdef O2N_TM
    result.rgb = untonemap(result.rgb);
#endif
    out_colour = result;
}
