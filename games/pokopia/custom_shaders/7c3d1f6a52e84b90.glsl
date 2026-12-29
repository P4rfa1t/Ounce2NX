// Replacement for the game's sun shadow pass f2e937146230959a with the
// Shadow map row at Off (shader_swap in the version's 35-shadow-map.ini). The
// original rebuilds each pixel's place in the world from the depth, moves it
// along the normal, finds its cascade, compares it with 16 texels of the
// shadow map and mixes the result with the cloud shadow. With the row at Off
// nothing is drawn into the map: all 16 comparisons give 1, and the
// original's sun shadow is exactly 0 for every pixel, inside a cascade or
// outside. What is left is the cloud shadow, faded by the distance to the
// camera, with the same constants and the same order of operations.
#version 450 core
#extension GL_ARB_gpu_shader_int64 : enable
#extension GL_ARB_shader_ballot : enable
#extension GL_ARB_shader_group_vote : enable
#extension GL_EXT_shader_image_load_formatted : enable
#extension GL_EXT_texture_shadow_lod : enable
#extension GL_ARB_fragment_shader_interlock : enable
#extension GL_NV_viewport_array2 : enable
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

// 3: the camera's place. 4 to 7: world to cloud shadow map. 8.x: the cloud
// shadow's strength. 9: its fade (scale, offset, share). 36 to 39: screen to
// world. 44.x: the strength of the whole pass.
layout (binding = 1, std140) uniform _fp_c3
{
    precise vec4 data[4096];
} fp_c3;

layout (binding = 0) uniform sampler2D fp_t_tcb_C;       // depth
layout (binding = 1) uniform sampler2D fp_t_tcb_E;       // normals, not read
layout (binding = 2) uniform sampler2D fp_t_tcb_A;       // cloud shadow map
layout (binding = 3) uniform sampler2DShadow fp_t_tcb_8; // shadow map, not read
layout (location = 0) in vec4 in_attr0;

layout (location = 0) out vec4 out_attr0;

void main()
{
    precise float depth = texelFetch(fp_t_tcb_C, ivec2(gl_FragCoord.xy), 0).x;
    precise float x = in_attr0.x;
    precise float y = in_attr0.y;
    precise float rw = 1.0 / (fma(depth, fp_c3.data[38].w, fma(x, fp_c3.data[36].w, y * fp_c3.data[37].w)) + fp_c3.data[39].w);
    precise float wx = (fma(depth, fp_c3.data[38].x, fma(x, fp_c3.data[36].x, y * fp_c3.data[37].x)) + fp_c3.data[39].x) * rw;
    precise float wy = (fma(depth, fp_c3.data[38].y, fma(x, fp_c3.data[36].y, y * fp_c3.data[37].y)) + fp_c3.data[39].y) * rw;
    precise float wz = (fma(depth, fp_c3.data[38].z, fma(x, fp_c3.data[36].z, y * fp_c3.data[37].z)) + fp_c3.data[39].z) * rw;

    precise float cloud = texture(fp_t_tcb_A, vec2(
        fma(wz, fp_c3.data[6].x, fma(wx, fp_c3.data[4].x, wy * fp_c3.data[5].x)) + fp_c3.data[7].x,
        fma(wz, fp_c3.data[6].y, fma(wx, fp_c3.data[4].y, wy * fp_c3.data[5].y)) + fp_c3.data[7].y)).x;

    precise float dx = -wx + fp_c3.data[3].x;
    precise float dy = -wy + fp_c3.data[3].y;
    precise float dz = -wz + fp_c3.data[3].z;
    precise float dist = sqrt(fma(dz, dz, fma(dx, dx, dy * dy)));
    precise float fade = clamp(fma(dist, fp_c3.data[9].x, fp_c3.data[9].y), 0.0, 1.0) * fp_c3.data[9].z;
    precise float lit = min(fma(fp_c3.data[8].x, fma(fade, -cloud + 1.0, cloud) + -1.0, 1.0), 1.0);
    out_attr0 = vec4(fma(lit + -1.0, fp_c3.data[44].x, 1.0));
}
