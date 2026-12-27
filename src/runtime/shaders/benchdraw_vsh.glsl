#version 460
// GPU draw bench vertex shader (src/runtime/nvn_drawbench.c): the size of a
// small game mesh's: 5 inputs, 4 uniform buffers, 8 outputs, about 200
// multiply-adds. The position is the input plus the second buffer's first
// vector, which the bench keeps at 0.

layout (location = 0) in vec4 a0;
layout (location = 1) in vec4 a1;
layout (location = 2) in vec4 a2;
layout (location = 3) in vec4 a3;
layout (location = 4) in vec4 a4;

layout (location = 0) out vec4 o0;
layout (location = 1) out vec4 o1;
layout (location = 2) out vec4 o2;
layout (location = 3) out vec4 o3;
layout (location = 4) out vec4 o4;
layout (location = 5) out vec4 o5;
layout (location = 6) out vec4 o6;
layout (location = 7) out vec4 o7;

layout (std140, binding = 0) uniform B0 { vec4 d[16]; } u0;
layout (std140, binding = 1) uniform B1 { vec4 d[16]; } u1;
layout (std140, binding = 2) uniform B2 { vec4 d[16]; } u2;
layout (std140, binding = 3) uniform B3 { vec4 d[16]; } u3;

// 4 multiply-adds: a vector from itself and its neighbour.
#define M(a, b, u, i) a = a * u.d[i] + b.yzwx;
#define ROUND(u, i) \
    M(v0, v1, u, i) M(v1, v2, u, i) M(v2, v3, u, i) M(v3, v4, u, i) \
    M(v4, v5, u, i + 1) M(v5, v6, u, i + 1) M(v6, v7, u, i + 1) M(v7, v0, u, i + 1)

void main()
{
    gl_Position = vec4(a0.xyz + u1.d[0].xyz, 1.0);
    vec4 v0 = a1, v1 = a2, v2 = a3, v3 = a4;
    vec4 v4 = a1.wzyx, v5 = a2.wzyx, v6 = a3.wzyx, v7 = a4.wzyx;
    ROUND(u0, 1)
    ROUND(u1, 1)
    ROUND(u2, 1)
    ROUND(u3, 1)
    ROUND(u0, 3)
    ROUND(u1, 3)
    o0 = v0;
    o1 = v1;
    o2 = v2;
    o3 = v3;
    o4 = v4;
    o5 = v5;
    o6 = v6;
    o7 = v7;
}
