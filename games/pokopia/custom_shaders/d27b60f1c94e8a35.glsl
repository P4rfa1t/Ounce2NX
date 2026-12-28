// Replacement for the game's exposure pass 8a1a0b1bee884175 (shader_swap in
// patches/81-exposure.ini): the same picture, one texture read instead of
// five.
// The scene (texture A) is read at the pixel and at four points around it,
// data[4].xy times the blur distance data[4].z away and no further than
// data[12].xy. The sum of six parts, the pixel counting twice, is multiplied
// by the brightness: data[4].w, and the exposure in texel 1 of texture C when
// data[1].z is below 0.
// With a blur distance of 0, as in play, the original reads the same point
// five times. Here one read serves, and the sum is rounded as the original
// rounds it: (4c + c) + c.
#version 450 core
#pragma optionNV(fastmath off)

layout (binding = 0, std140) uniform _support_buffer
{
    uint alpha_test;
    uint is_bgra[8];
    precise vec4 viewport_inverse;
    precise vec4 viewport_size;
    int frag_scale_count;
    precise float render_scale[73];
    ivec4 tfe_offset;
    int tfe_vertex_count;
} support_buffer;

layout (binding = 1, std140) uniform _fp_c5
{
    precise vec4 data[4096];
} fp_c5;

layout (binding = 0) uniform sampler2D fp_t_tcb_A;
layout (binding = 1) uniform sampler2D fp_t_tcb_C;
layout (location = 0) in vec4 in_attr0;
layout (location = 0) out vec4 out_attr0;

void main()
{
    precise vec2 at = in_attr0.xy;
    precise vec3 sum;
    if (fp_c5.data[4].z == 0.0)
    {
        precise vec3 c = textureLod(fp_t_tcb_A, min(at, fp_c5.data[12].xy), 0.0).xyz;
        sum = c * 5.0;
        sum = sum + c;
    }
    else
    {
        precise vec2 more = min(fma(fp_c5.data[4].zz, fp_c5.data[4].xy, at), fp_c5.data[12].xy);
        precise float left = min(fma(fp_c5.data[4].z, -fp_c5.data[4].x, at.x), fp_c5.data[12].x);
        precise vec2 mid = min(at, fp_c5.data[12].xy);
        precise vec3 a = textureLod(fp_t_tcb_A, more, 0.0).xyz;
        precise vec3 b = textureLod(fp_t_tcb_A, vec2(left, more.y), 0.0).xyz;
        precise vec3 c = textureLod(fp_t_tcb_A, mid, 0.0).xyz;
        precise vec3 d = textureLod(fp_t_tcb_A, vec2(more.x, mid.y), 0.0).xyz;
        precise vec3 e = textureLod(fp_t_tcb_A, vec2(left, mid.y), 0.0).xyz;
        sum = a + b;
        sum = fma(c, vec3(2.0), sum);
        sum = sum + d;
        sum = sum + e;
    }
    precise float exposure = 1.0;
    if (0.0 > fp_c5.data[1].z)
    {
        exposure = texelFetch(fp_t_tcb_C, ivec2(1, 0), 0).x;
    }
    precise float scale = exposure * fp_c5.data[4].w * 0.166666672;
    out_attr0 = vec4(sum * scale, 1.0);
}
