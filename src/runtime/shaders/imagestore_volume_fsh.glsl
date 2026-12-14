#version 460
layout(location = 0) out vec4 color;

void main()
{
    color = vec4(vec3(floor(gl_FragCoord.xy), float(gl_Layer)) / 31.0, 1.0);
}
