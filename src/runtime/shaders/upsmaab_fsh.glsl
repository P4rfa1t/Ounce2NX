#version 460
// SPDX-License-Identifier: MIT
// Reference notice in third_party/licenses/SMAA.txt.
// SMAA 1x neighborhood blending. Follow the stronger axis and apply the
// coverage weights to the direct neighbors. A zero weight returns the
// original texel, including in the linear HDR path.

layout (location = 0) out vec4 out_colour;
layout (binding = 0) uniform sampler2D src;
layout (std140, binding = 0) uniform Up {
    vec4 frag;
    vec4 map;
    vec4 lim;
    vec4 misc;
    ivec4 box;
};
layout (binding = 1) uniform sampler2D weights;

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

vec4 weights_at(ivec2 p, ivec2 size)
{
    return texelFetch(weights, clamp(p, ivec2(0), size - 1), 0);
}

vec4 raw_at(ivec2 p)
{
    return texelFetch(src, clamp(p, box.xy, box.zw), 0);
}

void main()
{
    vec2 o = vec2(gl_FragCoord.x + frag.x, gl_FragCoord.y * frag.y + frag.z);
    ivec2 q = ivec2(floor(o));
    ivec2 p = q + box.xy;
    ivec2 size = box.zw - box.xy + 1;
    const ivec2 dx = ivec2(1, 0), dy = ivec2(0, 1);
    vec4 own = weights_at(q, size);
    vec2 x = vec2(own.r, q.x + 1 < size.x ? weights_at(q + dx, size).g : 0.0);
    vec2 y = vec2(own.b, q.y + 1 < size.y ? weights_at(q + dy, size).a : 0.0);
    bool horizontal = max(x.x, x.y) >= max(y.x, y.y);
    vec2 w = horizontal ? x : y;
    float sum = w.x + w.y;
    vec4 c = raw_at(p);
    if (sum == 0.0) {
        out_colour = c;
        return;
    }
    ivec2 step_dir = horizontal ? dx : dy;
    vec4 a = raw_at(p - step_dir), b = raw_at(p + step_dir);
    w *= 0.5 / max(sum, 0.5);
#ifdef O2N_TM
    c.rgb = tonemap(c.rgb);
    a.rgb = tonemap(a.rgb);
    b.rgb = tonemap(b.rgb);
#endif
    c = c * (1.0 - w.x - w.y) + a * w.x + b * w.y;
#ifdef O2N_TM
    c.rgb = untonemap(c.rgb);
#endif
    out_colour = c;
}
