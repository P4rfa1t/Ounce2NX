// Replacement for the game's textured quad 97b3b56827e33df2 (shader_swap in
// patches/40-upscaling.ini) with FSR 1. At a fixed 960x540 the game
// stretches its scene over the 1280x720 window with that shader and never
// runs its own FSR 1. Where the quad is that stretch, the pixel comes from
// EASU, the edge-adaptive upscale of AMD FidelityFX FSR 1 (MIT, notice in
// src/runtime/shaders/LICENSE-FSR1.txt), and is sharpened as the game's RCAS
// pass c94b184594ceb593 does it. Both in one step: the four neighbours RCAS
// compares with are bilinear ones. Every other quad is drawn as before.
#version 450 core
#pragma optionNV(fastmath off)

layout (binding = 0) uniform sampler2D fp_t_tcb_8;
layout (location = 0) in vec4 in_attr0;
layout (location = 1) in vec4 in_attr1;
layout (location = 0) out vec4 out_attr0;

// The game's sharpness, 0.1 stops: 2 ^ -0.1.
#define STRENGTH 0.933032992

// The texture reads as linear light, and FSR 1 wants an even scale. This is
// a square root in two operations, a few percent off; back() undoes it
// exactly.
vec3 even(vec3 c) { return intBitsToFloat((floatBitsToInt(c) >> 1) + 0x1FBD1DF5); }
vec3 back(vec3 c) { return intBitsToFloat((floatBitsToInt(max(c, vec3(1e-6))) - 0x1FBD1DF5) << 1); }

vec3 at(float x, float y) { return even(textureLod(fp_t_tcb_8, vec2(x, y), 0.0).xyz); }
vec3 texel(int x, int y) { return even(texelFetch(fp_t_tcb_8, ivec2(x, y), 0).xyz); }
float luma2(vec3 c) { return c.z * 0.5 + (c.x * 0.5 + c.y); }

// Edge direction and length at texel c, from the ones above, left, right and
// below it, added with the pixel's bilinear weight for c.
void edge(inout vec2 dir, inout float len, float w, float a, float b, float c, float d, float e)
{
    vec2 g = vec2(d - b, e - a);
    vec2 l = max(abs(vec2(d, e) - c), abs(c - vec2(b, a)));
    l = min(abs(g) / max(l, vec2(1.0 / 65536.0)), vec2(1.0));
    dir += g * w;
    len += dot(l, l) * w;
}

// One texel of the kernel; v is its offset, turned along the edge and
// stretched.
void tap(inout vec3 sum, inout float all, vec2 v, float lob, float clp, vec3 c)
{
    float d2 = min(dot(v, v), clp);
    float wa = lob * d2 - 1.0;
    float w = ((0.25 * d2 - 1.25) * d2 + 1.0) * (wa * wa);
    sum += c * w;
    all += w;
}

vec3 easu(vec2 at)
{
    vec2 fp = floor(at - 0.5);
    vec2 p = at - 0.5 - fp;
    ivec2 i = ivec2(fp);
    int x0 = max(i.x - 1, 0), x1 = max(i.x, 0), x2 = i.x + 1, x3 = i.x + 2;
    int y0 = max(i.y - 1, 0), y1 = max(i.y, 0), y2 = i.y + 1, y3 = i.y + 2;
    //    b c
    //  e f g h
    //  i j k l
    //    n o
    vec3 b = texel(x1, y0), c = texel(x2, y0);
    vec3 e = texel(x0, y1), f = texel(x1, y1), g = texel(x2, y1), h = texel(x3, y1);
    vec3 m = texel(x0, y2), j = texel(x1, y2), k = texel(x2, y2), l = texel(x3, y2);
    vec3 n = texel(x1, y3), o = texel(x2, y3);
    float fl = luma2(f), gl = luma2(g), jl = luma2(j), kl = luma2(k);
    vec2 dir = vec2(0.0);
    float len = 0.0;
    vec2 q = 1.0 - p;
    edge(dir, len, q.x * q.y, luma2(b), luma2(e), fl, gl, jl);
    edge(dir, len, p.x * q.y, luma2(c), fl, gl, luma2(h), kl);
    edge(dir, len, q.x * p.y, fl, luma2(m), jl, kl, luma2(n));
    edge(dir, len, p.x * p.y, gl, jl, kl, luma2(l), luma2(o));

    float r = dot(dir, dir);
    if (r < 1.0 / 32768.0) {
        dir.x = 1.0;
        r = 1.0;
    }
    dir *= inversesqrt(r);
    len *= 0.5;
    len *= len;
    float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    // A step of one texel right and one down, turned and stretched.
    vec2 ax = dir * len2.x, ay = vec2(-dir.y, dir.x) * len2.y;
    vec2 sx = vec2(ax.x, ay.x), sy = vec2(ax.y, ay.y);
    vec2 v1 = -vec2(dot(p, ax), dot(p, ay)), v0 = v1 - sy, v2 = v1 + sy, v3 = v2 + sy;
    vec3 sum = vec3(0.0);
    float all = 0.0;
    tap(sum, all, v0, lob, clp, b);
    tap(sum, all, v0 + sx, lob, clp, c);
    tap(sum, all, v1 - sx, lob, clp, e);
    tap(sum, all, v1, lob, clp, f);
    tap(sum, all, v1 + sx, lob, clp, g);
    tap(sum, all, v1 + 2.0 * sx, lob, clp, h);
    tap(sum, all, v2 - sx, lob, clp, m);
    tap(sum, all, v2, lob, clp, j);
    tap(sum, all, v2 + sx, lob, clp, k);
    tap(sum, all, v2 + 2.0 * sx, lob, clp, l);
    tap(sum, all, v3, lob, clp, n);
    tap(sum, all, v3 + sx, lob, clp, o);
    // No ringing: within the four nearest texels.
    return min(max(max(f, g), max(j, k)), max(min(min(f, g), min(j, k)), sum / all));
}

void main()
{
    vec2 uv = in_attr1.xy;
    vec4 c = texture(fp_t_tcb_8, uv);
    // One pixel's step, and the share of a texture of the window's size that
    // the whole window shows. The stretch shows the same share across and
    // down, from a quarter to 0.95, starting at the left edge.
    vec2 d = abs(vec2(dFdx(uv.x), dFdy(uv.y)));
    vec2 share = d * vec2(1280.0, 720.0);
    if (share.x > 0.25 && share.x < 0.95 && abs(share.x - share.y) < 0.01 &&
        abs(uv.x - gl_FragCoord.x * d.x) < 0.01) {
        vec3 e = easu(uv * vec2(1280.0, 720.0));
        vec3 n = at(uv.x, uv.y - d.y), w = at(uv.x - d.x, uv.y);
        vec3 o = at(uv.x + d.x, uv.y), s = at(uv.x, uv.y + d.y);
        vec3 lo = min(min(n, w), min(o, s));
        vec3 hi = max(max(n, w), max(o, s));
        // The strongest sharpening that keeps the pixel between 0 and 1, at
        // most three quarters of what the filter can do.
        vec3 dark = min(e, lo) / hi;
        vec3 light = (1.0 - max(e, hi)) / (1.0 - lo);
        vec3 room = min(dark, light);
        float x = min(min(room.x, room.y), min(room.z, 0.75)) * STRENGTH;
        c.xyz = back((e - x * 0.25 * (n + w + o + s)) / (1.0 - x));
    }
    out_attr0 = c * in_attr0;
}
