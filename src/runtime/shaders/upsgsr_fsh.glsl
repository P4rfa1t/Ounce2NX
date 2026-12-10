#version 460
// SPDX-License-Identifier: MIT
// SGSR 1 option. A four-sample edge-directed reconstruction in the style
// of mobile spatial super-resolution. The polynomial window keeps only
// the positive lobe of a Lanczos-like kernel and stretches it along
// coherent edges. Ambiguous corners and checkerboards favor bilinear.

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

float weight(vec2 offset, vec2 normal)
{
    float across = dot(offset, normal);
    float r2 = 0.5 * dot(offset, offset) + 1.8 * across * across;
    float window = max(1.0 - 0.5 * r2, 0.0);
    return max(1.0 - r2, 0.0) * window * window;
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

    vec4 w = vec4(weight(f, normal), weight(f - vec2(1, 0), normal),
                  weight(f - vec2(0, 1), normal), weight(f - vec2(1), normal));
    float sum = dot(w, vec4(1.0));
    vec3 filtered = (a.rgb * w.x + b.rgb * w.y + c.rgb * w.z + d.rgb * w.w) / max(sum, 1e-5);
    vec3 rgb = clamp(mix(base.rgb, filtered, edge), lo, hi);
#ifdef O2N_TM
    rgb = untonemap(rgb);
#endif
    out_colour = vec4(rgb, base.a);
}
