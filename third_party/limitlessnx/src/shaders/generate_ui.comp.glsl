#version 460
// Final frame generation with UI masks (LimitlessFgConfig.ui_mask; fg.h,
// "UI masks"): the default generate (generate.comp.glsl), and a mask per
// real frame (R8, 0 scene to 1 UI, half the frame size; a frame without one
// is bound to the zero texture). Bound only while the pair has a mask.
// - uiNear (ui_blocks.comp.glsl): 1 for each block of 16x16 mask texels
//   with UI in either frame, sampled filtered, so it is above 0 up to about
//   a block from UI. Where it is 0 the pixel is the plain generate's: one
//   texture fetch more than generate. The rest is done only near UI.
// - A warped sample on a UI pixel of its frame is UI moved by the scene's
//   flow: its weight is taken away, as far as the mask (filtered) says.
// - Where at most a quarter of the weight is left, the pixel goes over to
//   the nearer frame's own pixel (previous for t < 0.5, else current).
// - A UI pixel of either frame is that own pixel: the UI stays as drawn,
//   changed once in the middle of the pair.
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
layout(binding = 5) uniform sampler2D prevUi;
layout(binding = 6) uniform sampler2D curUi;
layout(binding = 7) uniform sampler2D uiNear;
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
    float near = textureLod(uiNear, uv, 0.0).x;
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
    float e0 = exp(l0); float e1 = exp(l1); float e2 = exp(l2); float e3 = exp(l3);
    float r = 1.0 / (e0 + e1 + e2 + e3);
    float a0 = t1 * (e0 * r); float a1 = ts * (e1 * r); float a2 = t1 * (e2 * r); float a3 = ts * (e3 * r);
    vec4 outc;
    if (near == 0.0) {
        vec4 p0 = textureLod(prevFrame, q0, 0.0);
        vec4 c1 = textureLod(curFrame, q1, 0.0);
        vec4 p2 = textureLod(prevFrame, q2, 0.0);
        vec4 c3 = textureLod(curFrame, q3, 0.0);
        vec4 num = p0 * a0 + c1 * a1 + p2 * a2 + c3 * a3;
        outc = num * (1.0 / ((a0 + a1) + (a2 + a3)));
    } else {
        // Each weight less the part of its sample that is UI.
        float b0 = a0 * (1.0 - textureLod(prevUi, q0, 0.0).x);
        float b1 = a1 * (1.0 - textureLod(curUi, q1, 0.0).x);
        float b2 = a2 * (1.0 - textureLod(prevUi, q2, 0.0).x);
        float b3 = a3 * (1.0 - textureLod(curUi, q3, 0.0).x);
        float wsum = (a0 + a1) + (a2 + a3);
        float kept = (b0 + b1) + (b2 + b3);
        vec4 num = textureLod(prevFrame, q0, 0.0) * b0;
        num += textureLod(curFrame, q1, 0.0) * b1;
        num += textureLod(prevFrame, q2, 0.0) * b2;
        num += textureLod(curFrame, q3, 0.0) * b3;
        vec4 warped = num * (1.0 / max(kept, 1e-6));
        float up = textureLod(prevUi, uv, 0.0).x;
        float uc = textureLod(curUi, uv, 0.0).x;
        // The nearer frame's own pixel (t is the same for the whole pass).
        vec4 own;
        if (ts < 0.5) {
            own = textureLod(prevFrame, uv, 0.0);
        } else {
            own = textureLod(curFrame, uv, 0.0);
        }
        float keep = clamp(4.0 * kept / wsum, 0.0, 1.0) * (1.0 - max(up, uc));
        outc = mix(own, warped, keep);
    }
    imageStore(outFrame, gid, outc);
}
