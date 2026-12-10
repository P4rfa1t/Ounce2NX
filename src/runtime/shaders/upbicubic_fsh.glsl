#version 460
// SPDX-License-Identifier: MIT
// Nonnegative cubic B-spline reconstruction. Pair adjacent coefficients
// into one bilinear fetch per quadrant. Positive weights avoid ringing
// and attenuate isolated dither dots even at source texel centers.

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

vec4 coefficients(float f)
{
    float g = 1.0 - f;
    return vec4(g * g * g, 4.0 + f * f * (3.0 * f - 6.0),
                4.0 + g * g * (3.0 * g - 6.0), f * f * f) / 6.0;
}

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
    vec2 f = fract(p);
    vec4 x = coefficients(f.x), y = coefficients(f.y);
    vec2 wx = x.xz + x.yw, wy = y.xz + y.yw;
    vec2 px = floor(p.x) + vec2(-0.5, 1.5) + x.yw / wx;
    vec2 py = floor(p.y) + vec2(-0.5, 1.5) + y.yw / wy;
    vec4 a = tap(vec2(px.x, py.x)), b = tap(vec2(px.y, py.x));
    vec4 c = tap(vec2(px.x, py.y)), d = tap(vec2(px.y, py.y));
    vec4 rgb = (a * wx.x + b * wx.y) * wy.x + (c * wx.x + d * wx.y) * wy.y;
#ifdef O2N_TM
    rgb.rgb = untonemap(rgb.rgb);
#endif
    out_colour = rgb;
}
