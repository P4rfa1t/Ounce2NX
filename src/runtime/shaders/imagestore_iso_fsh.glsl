#version 460
// Window isolation control. Cyan distinguishes coverage from the magenta clear.
layout (location = 0) out vec4 color;

void main()
{
    color = vec4(0.0, 1.0, 1.0, 1.0);
}
