#version 460

layout(binding = 0, rgba8) uniform writeonly image2DArray result_image;

void main()
{
    int layer = gl_PrimitiveID;
    imageStore(result_image, ivec3(ivec2(gl_FragCoord.xy), layer),
               vec4(0.25 + 0.20 * float(layer), -10.0 - float(layer), 0.0, 0.0));
}
