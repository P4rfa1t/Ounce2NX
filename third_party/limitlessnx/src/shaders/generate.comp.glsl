#version 460
// Final frame generation: four warped samples, 4-way softmax blend.
// flowA / flowB are the level-0 outputs of flow_update (gamma.4 / delta.4),
// used as the network wrote them; the flow-grid to UV
// scale and the warp phase (2t towards the previous frame, 2(1-t) towards the
// current one) fold into two per-thread constants, so each warp position is
// one fma per component. The frame size comes from the CB (FrameSize =
// width | height << 16, the same value textureSize(prevFrame) returns), so
// every texture instruction left is a filtered fetch.
layout(local_size_x = 16, local_size_y = 16) in;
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
    uint FrameSize;
} cb;
layout(binding = 0) uniform sampler2D prevFrame;
layout(binding = 1) uniform sampler2D curFrame;
layout(binding = 2) uniform sampler2D flowA;
layout(binding = 3) uniform sampler2D flowB;
layout(binding = 4) uniform sampler2D logits;
layout(binding = 0) uniform writeonly image2D outFrame;
void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    vec2 invS = 1.0 / vec2(uvec2(cb.FrameSize & 0xFFFFu, cb.FrameSize >> 16));
    vec2 uv = (vec2(gid) + 0.5) * invS;
    float ts = cb.Timestamp;
    float t1 = 1.0 - ts;
    float sc = 2.0 * cb.ResolutionInvScale;
    vec2 kPrev = (sc * ts) * invS;
    vec2 kCur = (sc * t1) * invS;
    vec4 fA = textureLod(flowA, uv, 0.0);
    vec4 fB = textureLod(flowB, uv, 0.0);
    vec2 q0 = fma(fA.xy, kPrev, uv);
    vec2 q1 = fma(fA.zw, kCur, uv);
    vec2 q2 = fma(fB.xy, kPrev, uv);
    vec2 q3 = fma(fB.zw, kCur, uv);
    float l0 = textureLod(logits, q0, 0.0).x;
    float l1 = textureLod(logits, q1, 0.0).y;
    float l2 = textureLod(logits, q2, 0.0).z;
    float l3 = textureLod(logits, q3, 0.0).w;
    vec4 p0 = textureLod(prevFrame, q0, 0.0);
    vec4 c1 = textureLod(curFrame, q1, 0.0);
    vec4 p2 = textureLod(prevFrame, q2, 0.0);
    vec4 c3 = textureLod(curFrame, q3, 0.0);
    // Softmax weights (kept normalised so every weight stays in [0, 1]) times
    // the warp phase; the blend divides by their sum once.
    float e0 = exp(l0); float e1 = exp(l1); float e2 = exp(l2); float e3 = exp(l3);
    float r = 1.0 / (e0 + e1 + e2 + e3);
    float a0 = t1 * (e0 * r); float a1 = ts * (e1 * r); float a2 = t1 * (e2 * r); float a3 = ts * (e3 * r);
    vec4 num = p0 * a0 + c1 * a1 + p2 * a2 + c3 * a3;
    imageStore(outFrame, gid, num * (1.0 / ((a0 + a1) + (a2 + a3))));
}
