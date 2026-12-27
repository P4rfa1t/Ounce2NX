#version 460
// Frame bench fragment shader (src/runtime/nvn_dk.c, "ps=const"): constant
// colours into the targets of a game's pass, no inputs.

layout (location = 0) out vec4 out_colour0;
layout (location = 1) out vec4 out_colour1;
layout (location = 2) out vec4 out_colour2;

void main()
{
    out_colour0 = vec4(0.25, 0.5, 0.75, 1.0);
    out_colour1 = vec4(0.5, 0.5, 1.0, 1.0);
    out_colour2 = vec4(0.5, 0.25, 0.0, 1.0);
}
