#version 460
// Luma conversion + shared-memory 7-level mip pyramid (4-tap luma downsample)
layout(local_size_x = 32, local_size_y = 32) in;
layout(std140, binding = 0) uniform CB {
    uvec2 InputOffset;
    uint FirstIter;
    uint FirstIterS;
    uint AdvancedColorKind;
    uint HdrSupport;
    float ResolutionInvScale;
    float Timestamp;
    float UiThreshold;
    uint _pad0;
    uint _pad1;
    uint _pad2;
} cb;
layout(binding = 0) uniform sampler2D history;
layout(binding = 0, r8) uniform writeonly image2D outMip[7];
shared float gs[32][32];
float toLuma(vec4 c) {
    vec3 rgb = c.rgb;
    if (cb.AdvancedColorKind == 1u) rgb = pow(abs(rgb), vec3(0.4545454680919647216796875));
    else if (cb.HdrSupport != 0u) rgb = pow(abs(rgb * vec3(0.13333334028720855712890625)), vec3(0.4545454680919647216796875));
    return dot(rgb, vec3(0.2989999949932098388671875, 0.58700001239776611328125, 0.114000000059604644775390625));
}
void main() {
    vec2 S = vec2(textureSize(history, 0));
    uvec2 p = gl_GlobalInvocationID.xy * 2u;
    vec2 q00 = vec2(p);
    vec2 u00 = ((q00 + vec2(0.5)) * cb.ResolutionInvScale) / S;
    float l00 = toLuma(textureLod(history, u00, 0.0));
    vec2 q10 = vec2(p + uvec2(1u, 0u));
    vec2 u10 = ((q10 + vec2(0.5)) * cb.ResolutionInvScale) / S;
    float l10 = toLuma(textureLod(history, u10, 0.0));
    vec2 q11 = vec2(p + uvec2(1u, 1u));
    vec2 u11 = ((q11 + vec2(0.5)) * cb.ResolutionInvScale) / S;
    float l11 = toLuma(textureLod(history, u11, 0.0));
    vec2 q01 = vec2(p + uvec2(0u, 1u));
    vec2 u01 = ((q01 + vec2(0.5)) * cb.ResolutionInvScale) / S;
    float l01 = toLuma(textureLod(history, u01, 0.0));
    imageStore(outMip[0], ivec2(p), vec4(l00));
    imageStore(outMip[0], ivec2(p + uvec2(1u, 0u)), vec4(l10));
    imageStore(outMip[0], ivec2(p + uvec2(1u, 1u)), vec4(l11));
    imageStore(outMip[0], ivec2(p + uvec2(0u, 1u)), vec4(l01));
    float v = 0.25 * (l00 + l10 + l11 + l01);
    imageStore(outMip[1], ivec2(gl_GlobalInvocationID.xy), vec4(v));
    uint lx = gl_LocalInvocationID.x;
    uint ly = gl_LocalInvocationID.y;
    gs[ly][lx] = v;
    barrier();
    float val = v;
    if (((lx & 1u) == 0u) && ((ly & 1u) == 0u)) {
        val = 0.25 * (gs[ly][lx] + gs[ly][lx + 1u] + gs[ly + 1u][lx] + gs[ly + 1u][lx + 1u]);
        imageStore(outMip[2], ivec2(gl_GlobalInvocationID.x / 2u, gl_GlobalInvocationID.y / 2u), vec4(val));
        gs[ly][lx] = val;
    }
    barrier();
    if (((lx & 3u) == 0u) && ((ly & 3u) == 0u)) {
        val = 0.25 * (gs[ly][lx] + gs[ly][lx + 2u] + gs[ly + 2u][lx] + gs[ly + 2u][lx + 2u]);
        imageStore(outMip[3], ivec2(gl_GlobalInvocationID.x / 4u, gl_GlobalInvocationID.y / 4u), vec4(val));
        gs[ly][lx] = val;
    }
    barrier();
    if (((lx & 7u) == 0u) && ((ly & 7u) == 0u)) {
        val = 0.25 * (gs[ly][lx] + gs[ly][lx + 4u] + gs[ly + 4u][lx] + gs[ly + 4u][lx + 4u]);
        imageStore(outMip[4], ivec2(gl_GlobalInvocationID.x / 8u, gl_GlobalInvocationID.y / 8u), vec4(val));
        gs[ly][lx] = val;
    }
    barrier();
    if (((lx & 15u) == 0u) && ((ly & 15u) == 0u)) {
        val = 0.25 * (gs[ly][lx] + gs[ly][lx + 8u] + gs[ly + 8u][lx] + gs[ly + 8u][lx + 8u]);
        imageStore(outMip[5], ivec2(gl_GlobalInvocationID.x / 16u, gl_GlobalInvocationID.y / 16u), vec4(val));
        gs[ly][lx] = val;
    }
    barrier();
    if (((lx & 31u) == 0u) && ((ly & 31u) == 0u)) {
        val = 0.25 * (gs[ly][lx] + gs[ly][lx + 16u] + gs[ly + 16u][lx] + gs[ly + 16u][lx + 16u]);
        imageStore(outMip[6], ivec2(gl_GlobalInvocationID.x / 32u, gl_GlobalInvocationID.y / 32u), vec4(val));
    }
    barrier();
}
