#version 460
#extension GL_ARB_bindless_texture : require

layout(std140, binding = 0) uniform Source
{
    uvec2 handle;
};
layout(location = 0) out vec2 result_rg;

void main()
{
    int output_x = int(gl_FragCoord.x);
    int point = output_x % 3;
    int layer = output_x / 3;
    ivec2 pixel = point == 0 ? ivec2(0, 0) : point == 1 ? ivec2(16, 16) : ivec2(192, 108);
    result_rg = texelFetch(sampler2DArray(handle), ivec3(pixel, layer), 0).rg;
}
