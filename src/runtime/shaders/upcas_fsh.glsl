#version 460
// SPDX-License-Identifier: MIT
// Reference notice in third_party/licenses/FidelityFX-CAS.txt.
// AMD CAS scaling, green-channel contrast and four overlapping crosses.
// Independently implemented for the runtime's crop and reversible HDR map.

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

vec4 tap(ivec2 p)
{
    vec4 c = texelFetch(src, clamp(p, box.xy, box.zw), 0);
#ifdef O2N_TM
    c.rgb = tonemap(c.rgb);
#endif
    return c;
}

// Accumulate the unnormalized kernels so their shared taps contribute
// before the final division. Penalize high contrast when interpolating.
void kernel(inout vec4 acc, float weight, vec3 center, vec3 a, vec3 b, vec3 c, vec3 d)
{
    float lo = min(center.g, min(min(a.g, b.g), min(c.g, d.g)));
    float hi = max(center.g, max(max(a.g, b.g), max(c.g, d.g)));
    float amp = clamp(min(lo, 1.0 - hi) / max(hi, 0.00001), 0.0, 1.0);
    float w = -sqrt(amp) / 6.5; // CAS sharpness 0.5
    float s = weight / (0.03125 + hi - lo);
    acc += s * vec4(center + w * ((a + b) + (c + d)), 1.0 + 4.0 * w);
}

void main()
{
    vec2 o = vec2(gl_FragCoord.x + frag.x, gl_FragCoord.y * frag.y + frag.z);
    vec2 p = o * map.xy + map.zw - 0.5;
    ivec2 q = ivec2(floor(p));
    vec2 f = fract(p), g = 1.0 - f;
    vec4 a = tap(q), b = tap(q + ivec2(1, 0));
    vec4 c = tap(q + ivec2(0, 1)), d = tap(q + ivec2(1, 1));
    float alpha = mix(mix(a.a, b.a, f.x), mix(c.a, d.a, f.x), f.y);
    vec4 acc = vec4(0.0);
#ifdef O2N_TM
    vec3 hi = max(max(a.rgb, b.rgb), max(c.rgb, d.rgb));
#endif
    // At aligned texel centres skip crosses with no contribution.
    if (g.x * g.y > 0.0) {
        kernel(acc, g.x * g.y, a.rgb, b.rgb, c.rgb, tap(q + ivec2(-1, 0)).rgb, tap(q + ivec2(0, -1)).rgb);
    }
    if (f.x * g.y > 0.0) {
        kernel(acc, f.x * g.y, b.rgb, a.rgb, d.rgb, tap(q + ivec2(2, 0)).rgb, tap(q + ivec2(1, -1)).rgb);
    }
    if (g.x * f.y > 0.0) {
        kernel(acc, g.x * f.y, c.rgb, a.rgb, d.rgb, tap(q + ivec2(-1, 1)).rgb, tap(q + ivec2(0, 2)).rgb);
    }
    if (f.x * f.y > 0.0) {
        kernel(acc, f.x * f.y, d.rgb, b.rgb, c.rgb, tap(q + ivec2(2, 1)).rgb, tap(q + ivec2(1, 2)).rgb);
    }
    vec3 rgb = acc.rgb / acc.a;
#ifdef O2N_TM
    // Never amplify a highlight beyond the brightest contributing centre.
    rgb = untonemap(min(rgb, hi));
#else
    rgb = clamp(rgb, 0.0, 1.0);
#endif
    out_colour = vec4(rgb, alpha);
}
