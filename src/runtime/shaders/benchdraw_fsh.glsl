#version 460
// GPU draw bench fragment shader (src/runtime/nvn_drawbench.c): the size of a
// game's material shader: 8 inputs, 7 uniform buffers, a storage buffer, 15
// textures in 5 groups that each wait for the one before, about 1200
// multiply-adds, and 24 vectors kept to the end (more than 96 registers).

layout (location = 0) in vec4 i0;
layout (location = 1) in vec4 i1;
layout (location = 2) in vec4 i2;
layout (location = 3) in vec4 i3;
layout (location = 4) in vec4 i4;
layout (location = 5) in vec4 i5;
layout (location = 6) in vec4 i6;
layout (location = 7) in vec4 i7;

layout (location = 0) out vec4 o0;

layout (std140, binding = 0) uniform B0 { vec4 d[16]; } u0;
layout (std140, binding = 1) uniform B1 { vec4 d[16]; } u1;
layout (std140, binding = 2) uniform B2 { vec4 d[16]; } u2;
layout (std140, binding = 3) uniform B3 { vec4 d[16]; } u3;
layout (std140, binding = 4) uniform B4 { vec4 d[16]; } u4;
layout (std140, binding = 5) uniform B5 { vec4 d[16]; } u5;
layout (std140, binding = 6) uniform B6 { vec4 d[16]; } u6;
layout (std430, binding = 0) readonly buffer S0 { vec4 d[]; } s0;

layout (binding = 0) uniform sampler2D t0;
layout (binding = 1) uniform sampler2D t1;
layout (binding = 2) uniform sampler2D t2;
layout (binding = 3) uniform sampler2D t3;
layout (binding = 4) uniform sampler2D t4;
layout (binding = 5) uniform sampler2D t5;
layout (binding = 6) uniform sampler2D t6;
layout (binding = 7) uniform sampler2D t7;
layout (binding = 8) uniform sampler2D t8;
layout (binding = 9) uniform sampler2D t9;
layout (binding = 10) uniform sampler2D t10;
layout (binding = 11) uniform sampler2D t11;
layout (binding = 12) uniform sampler2D t12;
layout (binding = 13) uniform sampler2D t13;
layout (binding = 14) uniform sampler2D t14;

// 4 multiply-adds: a vector from itself and its neighbour.
#define M(a, b, u, i) a = a * u.d[i] + b.yzwx;
#define ROUND(u, i) \
    M(v0, v1, u, i) M(v1, v2, u, i) M(v2, v3, u, i) M(v3, v4, u, i) \
    M(v4, v5, u, i) M(v5, v6, u, i) M(v6, v7, u, i) M(v7, v8, u, i) \
    M(v8, v9, u, i + 1) M(v9, v10, u, i + 1) M(v10, v11, u, i + 1) M(v11, v12, u, i + 1) \
    M(v12, v13, u, i + 1) M(v13, v14, u, i + 1) M(v14, v15, u, i + 1) M(v15, v16, u, i + 1) \
    M(v16, v17, u, i + 2) M(v17, v18, u, i + 2) M(v18, v19, u, i + 2) M(v19, v20, u, i + 2) \
    M(v20, v21, u, i + 2) M(v21, v22, u, i + 2) M(v22, v23, u, i + 2) M(v23, v0, u, i + 2)
// 3 textures at places the values so far give.
#define TEX3(a, b, c) \
    v0 += texture(a, v1.xy + v2.zw); \
    v8 += texture(b, v9.xy + v10.zw); \
    v16 += texture(c, v17.xy + v18.zw);

void main()
{
    vec4 v0 = i0, v1 = i1, v2 = i2, v3 = i3, v4 = i4, v5 = i5, v6 = i6, v7 = i7;
    vec4 v8 = i0.wzyx, v9 = i1.wzyx, v10 = i2.wzyx, v11 = i3.wzyx;
    vec4 v12 = i4.wzyx, v13 = i5.wzyx, v14 = i6.wzyx, v15 = i7.wzyx;
    vec4 v16 = i0.zwxy, v17 = i1.zwxy, v18 = i2.zwxy, v19 = i3.zwxy;
    vec4 v20 = i4.zwxy, v21 = i5.zwxy, v22 = i6.zwxy, v23 = s0.d[1];
    ROUND(u0, 1)
    ROUND(u1, 1)
    TEX3(t0, t1, t2)
    ROUND(u2, 1)
    ROUND(u3, 1)
    TEX3(t3, t4, t5)
    ROUND(u4, 1)
    ROUND(u5, 1)
    TEX3(t6, t7, t8)
    ROUND(u6, 1)
    ROUND(u0, 4)
    TEX3(t9, t10, t11)
    ROUND(u1, 4)
    ROUND(u2, 4)
    TEX3(t12, t13, t14)
    ROUND(u3, 4)
    ROUND(u4, 4)
    o0 = v0 + v1 + v2 + v3 + v4 + v5 + v6 + v7 + v8 + v9 + v10 + v11 + v12 + v13 + v14 + v15 +
         v16 + v17 + v18 + v19 + v20 + v21 + v22 + v23;
}
