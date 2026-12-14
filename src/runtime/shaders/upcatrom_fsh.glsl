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
    vec4 mid = tap(centre);
    vec4 l = tap(vec2(base.x - 1.0, centre.y));
    vec4 r = tap(vec2(base.x + 2.0, centre.y));
    vec4 t = tap(vec2(centre.x, base.y - 1.0));
    vec4 b = tap(vec2(centre.x, base.y + 2.0));
    vec4 c = mid * (w12.x * w12.y);
    c += (l * w0.x + r * w3.x) * w12.y;
    c += (t * w0.y + b * w3.y) * w12.x;
    c /= 1.0 - (w0.x + w3.x) * (w0.y + w3.y);
#ifdef O2N_CATROM_SHARP
    vec4 lo = min(mid, min(min(l, r), min(t, b)));
    vec4 hi = max(mid, max(max(l, r), max(t, b)));
    // Fade out quantization noise and steep edges. Reject isolated
    // extrema (large detail relative to the local range) as well.
    vec3 span = hi.rgb - lo.rgb;
    float contrast = max(span.r, max(span.g, span.b));
    vec3 d = c.rgb - mid.rgb;
    float detail = max(abs(d.r), max(abs(d.g), abs(d.b)));
    float k = 0.20 * smoothstep(0.01, 0.06, contrast)
                   * (1.0 - smoothstep(0.18, 0.65, contrast))
                   * (1.0 - smoothstep(0.06 * contrast, 0.13 * contrast + 0.0001, detail));
    c.rgb += k * d;
    c = vec4(clamp(c.rgb, lo.rgb, hi.rgb), mid.a);
#elif defined(O2N_TM)
    // Negative lobes can push the peak towards the inverse map's pole.
    // Bound ringing in mapped space, including coverage, before expanding.
    c = clamp(c, min(mid, min(min(l, r), min(t, b))),
                 max(mid, max(max(l, r), max(t, b))));
#endif
#ifdef O2N_TM
    c.rgb = untonemap(c.rgb);
#endif
    out_colour = c;
}
