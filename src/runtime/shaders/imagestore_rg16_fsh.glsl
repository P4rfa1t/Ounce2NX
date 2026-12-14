#version 460

layout(binding = 0, rgba8) uniform writeonly image2DArray result_image;

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    for (int layer = 0; layer < 4; ++layer) {
        imageStore(result_image, ivec3(pixel, layer),
                   vec4(0.75 - 0.15 * float(layer), -10.0 - float(layer), 0.0, 0.0));
    }
}
