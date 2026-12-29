#version 460

layout(binding = 0, r32f) uniform writeonly image2DArray result_image;

void main()
{
    for (int layer = 0; layer < 4; ++layer) {
        imageStore(result_image, ivec3(ivec2(gl_FragCoord.xy), layer),
                   vec4(float(layer + 1), 0.0, 0.0, 1.0));
    }
}
