// Replacement for the game's FSR 1 RCAS sharpening pass c94b184594ceb593
// (shader_swap in patches/40-upscaling.ini) with the same output. The game's
// threads each sharpen 4 pixels that lie 8 apart and read 5 texels for each.
// Here a thread takes a 2x2 block, whose pixels share their neighbours: 12
// reads instead of 20. Compute, 64 threads, 16x16 pixels a group, same
// bindings. data[0].x = sharpness, data[4].x == 1 squares the output.
#version 450 core
#extension GL_EXT_shader_image_load_formatted : enable
#extension GL_ARB_compute_shader : enable
#pragma optionNV(fastmath off)

layout (binding = 1, std140) uniform _cp_c3
{
    precise vec4 data[4096];
} cp_c3;

layout (binding = 0) uniform sampler2D cp_t_tcb_8;
layout (binding = 0, rgba8) uniform image2D cp_i_tcb_48_rgba8;
layout (local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

// The sharpened pixel e from its upper, left, right and lower neighbours.
vec3 sharpen(vec3 b, vec3 d, vec3 e, vec3 f, vec3 h)
{
    precise vec3 lo = min(h, min(b, min(d, f)));
    precise vec3 hi = max(h, max(b, max(d, f)));
    precise vec3 dark = -(min(e, lo) * (1.0 / hi) * 0.25);
    precise vec3 light = (-max(e, hi) + 1.0) * (1.0 / fma(lo, vec3(4.0), vec3(-4.0)));
    precise vec3 lobes = max(dark, light);
    precise float lobe = max(min(0.0, max(lobes.x, max(lobes.y, lobes.z))), -0.1875) * cp_c3.data[0].x;
    precise float w = fma(lobe, 4.0, 1.0);
    int guess = 0x7EF19FFF - floatBitsToInt(w);
    precise float r = intBitsToFloat(guess) * fma(-w, intBitsToFloat(guess), 2.0);
    precise vec3 c = r * fma(vec3(lobe), f + (h + (b + d)), e);
    if (floatBitsToInt(cp_c3.data[4].x) == 1)
        c = c * c;
    return c;
}

vec3 at(ivec2 p) { return texelFetch(cp_t_tcb_8, p, 0).xyz; }

void main()
{
    int l = int(gl_LocalInvocationID.x);
    ivec2 p = ivec2(gl_WorkGroupID.xy) * 16 + ivec2(l & 7, l >> 3) * 2;
    vec3 n0 = at(p + ivec2(0, -1)), n1 = at(p + ivec2(1, -1));
    vec3 w0 = at(p + ivec2(-1, 0)), c00 = at(p), c10 = at(p + ivec2(1, 0)), e0 = at(p + ivec2(2, 0));
    vec3 w1 = at(p + ivec2(-1, 1)), c01 = at(p + ivec2(0, 1)), c11 = at(p + ivec2(1, 1)), e1 = at(p + ivec2(2, 1));
    vec3 s0 = at(p + ivec2(0, 2)), s1 = at(p + ivec2(1, 2));
    imageStore(cp_i_tcb_48_rgba8, p, vec4(sharpen(n0, w0, c00, c10, c01), 1.0));
    imageStore(cp_i_tcb_48_rgba8, p + ivec2(1, 0), vec4(sharpen(n1, c00, c10, e0, c11), 1.0));
    imageStore(cp_i_tcb_48_rgba8, p + ivec2(0, 1), vec4(sharpen(c00, w1, c01, c11, s0), 1.0));
    imageStore(cp_i_tcb_48_rgba8, p + ivec2(1, 1), vec4(sharpen(c10, c01, c11, e1, s1), 1.0));
}
