#version 460
// GPU vertex bench shader (src/runtime/nvn_vtxbench.c): uses the position
// alone and does none, one or two blocks of 128 multiply-adds, as the
// uniform buffer asks for. Their result goes into the position times 0, so
// the compiler keeps them.

layout (location = 0) in vec4 in_pos;

layout (std140, binding = 0) uniform Work
{
    vec4 mul;
    vec4 add;
    vec4 zero;
    int blocks;
} u;

#define STEP v = v * u.mul + u.add; v = v.yzwx * u.mul + u.add;
#define STEP4 STEP STEP STEP STEP
#define BLOCK STEP4 STEP4 STEP4 STEP4

void main()
{
    vec4 v = vec4(in_pos.xyz, 1.0);
    if (u.blocks > 0) {
        BLOCK
    }
    if (u.blocks > 1) {
        BLOCK
    }
    gl_Position = vec4(in_pos.xyz + v.xyz * u.zero.xyz + v.www * u.zero.www, 1.0);
}
