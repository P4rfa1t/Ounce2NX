#version 460
// SPDX-License-Identifier: MIT
// Reference notice in third_party/licenses/SMAA.txt.
// SMAA 1x edge detection. Record the west and north luma discontinuities
// and suppress weak responses next to stronger edges in the local cross.

layout (location = 0) out vec4 out_colour;
layout (binding = 0) uniform sampler2D src;
layout (std140, binding = 0) uniform Up {
    vec4 frag;
    vec4 map;
    vec4 lim;
    vec4 misc;
    ivec4 box;
};

float luma_at(ivec2 p)
{
    vec3 c = texelFetch(src, clamp(p, box.xy, box.zw), 0).rgb;
#ifdef O2N_TM
    c = max(c, vec3(0.0));
    c /= 1.0 + max(max(c.r, c.g), c.b);
    return sqrt(dot(c, vec3(0.299, 0.587, 0.114)));
#else
    return dot(c, vec3(0.299, 0.587, 0.114));
#endif
}

void main()
{
    vec2 o = vec2(gl_FragCoord.x + frag.x, gl_FragCoord.y * frag.y + frag.z);
    ivec2 p = ivec2(floor(o * map.xy + map.zw));
    float center = luma_at(p);
    vec2 prev = vec2(luma_at(p - ivec2(1, 0)), luma_at(p - ivec2(0, 1)));
    vec2 delta = abs(center - prev);
    if (max(delta.x, delta.y) < 0.03125) {
        out_colour = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec2 threshold = max(vec2(0.03125), 0.10 * max(vec2(center), prev));
    vec2 edges = step(threshold, delta);
    if (max(edges.x, edges.y) != 0.0) {
        float east = abs(center - luma_at(p + ivec2(1, 0)));
        float south = abs(center - luma_at(p + ivec2(0, 1)));
        edges *= step(vec2(0.5 * max(max(delta.x, delta.y), max(east, south))), delta);
    }
    out_colour = vec4(edges, 0.0, 1.0);
}
