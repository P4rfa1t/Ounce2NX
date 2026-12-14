#version 460
// "Bilinear + sharpening" (o2n/upscale.h): five bilinear taps of the
// source at this output pixel and its four neighbours, then RCAS, the
// sharpening of AMD FidelityFX FSR 1 (MIT, notice in
// LICENSE-FSR1.txt), on them. One pass. Its tone-mapped variant carries
// the source's alpha.

layout (location = 0) out vec4 out_colour;
layout (binding = 0) uniform sampler2D src;
layout (std140, binding = 0) uniform Up {
    vec4 frag; // output position: x = fc.x + frag.x, y = fc.y * frag.y + frag.z
    vec4 map;  // source texel coordinate = output position * map.xy + map.zw
    vec4 lim;  // texel centres of the crop's edges
    vec4 misc; // xy: 1 / texture size, z: RCAS strength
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

#ifdef O2N_TM
vec4 tap4(vec2 o)
{
    vec2 s = clamp(o * map.xy + map.zw, lim.xy, lim.zw);
    vec4 c = textureLod(src, s * misc.xy, 0.0);
    return vec4(tonemap(c.rgb), c.a);
}

#else
vec4 tap4(vec2 o)
{
    vec2 s = clamp(o * map.xy + map.zw, lim.xy, lim.zw);
    return textureLod(src, s * misc.xy, 0.0);
}
#endif

vec3 tap(vec2 o)
{
    return tap4(o).rgb;
}

float luma2(vec3 c)
{
    return c.b * 0.5 + (c.r * 0.5 + c.g);
}

// RCAS on the cross b (above), d (left), e (centre), f (right), h (below).
vec3 rcas(vec3 b, vec3 d, vec3 e, vec3 f, vec3 h, float strength)
{
    float bL = luma2(b), dL = luma2(d), eL = luma2(e), fL = luma2(f), hL = luma2(h);
    // Noise: the centre against its ring, relative to the range.
    float nz = 0.25 * (bL + dL + fL + hL) - eL;
    float range = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);
    nz = clamp(abs(nz) / max(range, 1.0 / 1024.0), 0.0, 1.0);
    nz = -0.5 * nz + 1.0;
    // The largest negative lobe that neither clips below 0 nor above 1.
    vec3 mn4 = min(min(b, d), min(f, h));
    vec3 mx4 = max(max(b, d), max(f, h));
    vec3 hit_min = mn4 / max(4.0 * mx4, vec3(1.0 / 1024.0));
    vec3 hit_max = (1.0 - mx4) / min(4.0 * mn4 - 4.0, vec3(-1.0 / 1024.0));
    vec3 lobe3 = max(-hit_min, hit_max);
    float lobe = max(-0.1875, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * strength;
    lobe *= nz;
    return (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
}

void main()
{
    vec2 o = vec2(gl_FragCoord.x + frag.x, gl_FragCoord.y * frag.y + frag.z);
    vec4 e4 = tap4(o);
    vec3 e = e4.rgb;
    vec3 b = tap(o + vec2(0.0, -1.0));
    vec3 d = tap(o + vec2(-1.0, 0.0));
    vec3 f = tap(o + vec2(1.0, 0.0));
    vec3 h = tap(o + vec2(0.0, 1.0));
#ifdef O2N_TM
    out_colour = vec4(untonemap(rcas(b, d, e, f, h, misc.z)), e4.a);
#else
    out_colour = vec4(rcas(b, d, e, f, h, misc.z), misc.w > 0.0 ? e4.a : 1.0);
#endif
}
