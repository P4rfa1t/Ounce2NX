#version 450 core

// Four interleaved layers. R is visibility, G normally carries depth.
// With uniform visibility, use a common depth for all filter taps.
layout(binding = 0, rgba8) uniform writeonly image2DArray visibility;

void main()
{
    ivec3 pixel = ivec3(ivec2(gl_FragCoord.xy), gl_PrimitiveID);
    imageStore(visibility, pixel, vec4(1.0, 1.0, 0.0, 0.0));
}
