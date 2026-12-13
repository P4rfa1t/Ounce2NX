#version 460
// GPU bench (src/runtime/nvn_bench.c, fetch_bench): a light loop reading an
// index list and the lights' data from texel buffers. benchfetchrow_csh.glsl
// is the same loop over 2D rows.

layout (local_size_x = 64) in;
layout (binding = 0) uniform usamplerBuffer list;   // 32-bit integers
layout (binding = 1) uniform samplerBuffer lights; // two texels a light
layout (std140, binding = 0) uniform Params { int spread; };
layout (std430, binding = 0) buffer Out { vec4 o[]; };

vec4 at(samplerBuffer s, int i)
{
    return texelFetch(s, i);
}

void main()
{
    int base = int(gl_WorkGroupID.x) * 64 + int(gl_LocalInvocationID.x) * spread;
    vec4 acc = vec4(0.0);
    for (int j = 0; j < 64; j++) {
        int l = int(texelFetch(list, (base + j) & 0xFFFF).x);
        acc += at(lights, 2 * l) * at(lights, 2 * l + 1).x;
    }
    o[gl_GlobalInvocationID.x] = acc;
}
