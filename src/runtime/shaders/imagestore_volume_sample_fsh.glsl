#version 460
#extension GL_ARB_bindless_texture : require
layout(binding = 0) uniform sampler3D directSource;
layout(std140, binding = 0) uniform Source
{
    uvec2 handle;
};
layout(location = 0) out vec4 color;

void main()
{
    int i = int(gl_FragCoord.x);
    int z = (i & 3) == 0 ? 0 : (i & 3) == 1 ? 1 : (i & 3) == 2 ? 15 : 31;
    vec3 uvw = (vec3(11.0, 16.0, float(z)) + 0.5) / 32.0;
    if (i < 4)
        color = textureLod(directSource, uvw, 0.0);
    else
        color = textureLod(sampler3D(handle), uvw, 0.0);
}
