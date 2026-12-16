#version 450

layout(location = 0) in vec2 v_uv;
layout(binding = 0) uniform sampler2D u_src;

void main()
{
    gl_FragDepth = textureLod(u_src, v_uv, 0.0).r;
}
