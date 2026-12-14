#version 460
// SPDX-License-Identifier: MIT
// Reference notice in third_party/licenses/SMAA.txt.
// SMAA 1x pattern weights. Walk each marked segment in both directions
// to find crossing edges. Crossing positions identify which side gets a
// triangular coverage correction at each end of the segment.

layout (location = 0) out vec4 out_colour;
layout (binding = 0) uniform sampler2D src;
layout (std140, binding = 0) uniform Up {
    vec4 frag;
    vec4 map;
    vec4 lim;
    vec4 misc;
    ivec4 box;
};

vec2 edges_at(ivec2 p)
{
    if (any(lessThan(p, box.xy)) || any(greaterThan(p, box.zw))) {
        return vec2(0.0);
    }
    return texelFetch(src, p, 0).rg;
}

vec2 crossing(ivec2 p, ivec2 normal, int axis)
{
    int perpendicular = 1 - axis;
    float pos = edges_at(p)[perpendicular];
    float neg = edges_at(p - normal)[perpendicular];
    return max(vec2(pos - neg, neg - pos), vec2(0.0));
}

vec2 area_weights(ivec2 p, ivec2 normal, ivec2 tangent, int axis)
{
#ifdef O2N_SMAA_FAST
    const int limit = 2;
#else
    const int limit = 4;
#endif
    int lo = 0, hi = 0;
    for (int i = 1; i <= limit; i++) {
        if (edges_at(p - i * tangent)[axis] == 0.0) {
            break;
        }
        lo = i;
    }
    for (int i = 1; i <= limit; i++) {
        if (edges_at(p + i * tangent)[axis] == 0.0) {
            break;
        }
        hi = i;
    }
    vec2 start = lo < limit ? crossing(p - lo * tangent, normal, axis) : vec2(0.0);
    vec2 end = hi < limit ? crossing(p + (hi + 1) * tangent, normal, axis) : vec2(0.0);
    float t = (float(lo) + 0.5) / float(lo + hi + 1);
    return 0.42 * mix(start, end, t);
}

void main()
{
    vec2 o = vec2(gl_FragCoord.x + frag.x, gl_FragCoord.y * frag.y + frag.z);
    ivec2 p = ivec2(floor(o * map.xy + map.zw));
    vec2 e = texelFetch(src, p, 0).rg; // 1:1 inside the active rectangle
    if (max(e.x, e.y) == 0.0) {
        out_colour = vec4(0.0);
        return;
    }
    vec2 x = vec2(0.0), y = vec2(0.0);
    if (e.x > 0.0) {
        x = area_weights(p, ivec2(1, 0), ivec2(0, 1), 0);
    }
    if (e.y > 0.0) {
        y = area_weights(p, ivec2(0, 1), ivec2(1, 0), 1);
    }
    out_colour = vec4(x, y);
}
