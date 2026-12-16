#version 460
// Present upscalers (src/runtime/nvn_upscale.c, o2n/upscale.h): one
// triangle over the whole viewport; the scissor limits it to the target
// rectangle and the fragment shaders work from gl_FragCoord, so the
// window's orientation does not matter here.

// Depth copies use viewport swizzle to select the memory row direction.
layout(location = 0) out vec2 v_uv;

void main()
{
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
