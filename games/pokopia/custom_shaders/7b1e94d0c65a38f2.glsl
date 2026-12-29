// Replacement for the game's textured quad 97b3b56827e33df2 (shader_swap in
// patches/40-upscaling.ini) with Bilinear + sharpening. At a fixed 960x540
// the game stretches its scene over the 1280x720 window with that shader and
// never runs its own sharpening. Where the quad is that stretch, the pixel
// is sharpened as the game's RCAS pass c94b184594ceb593 does it, on the
// stretched picture; every other quad is drawn as before.
#version 450 core
#pragma optionNV(fastmath off)

layout (binding = 0) uniform sampler2D fp_t_tcb_8;
layout (location = 0) in vec4 in_attr0;
layout (location = 1) in vec4 in_attr1;
layout (location = 0) out vec4 out_attr0;

// The game's sharpness, 0.1 stops: 2 ^ -0.1.
#define STRENGTH 0.933032992

// The texture reads as linear light, and RCAS wants an even scale. This is a
// square root in two operations, a few percent off; back() undoes it exactly.
vec3 even(vec3 c) { return intBitsToFloat((floatBitsToInt(c) >> 1) + 0x1FBD1DF5); }
vec3 back(vec3 c) { return intBitsToFloat((floatBitsToInt(max(c, vec3(1e-6))) - 0x1FBD1DF5) << 1); }

vec3 at(float x, float y) { return even(textureLod(fp_t_tcb_8, vec2(x, y), 0.0).xyz); }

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
        vec3 e = even(c.xyz);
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
