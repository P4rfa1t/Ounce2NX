#version 460
// Final frame generation, tiled variant (LimitlessFgGenerate_Tiled): same
// result as generate.comp.glsl (within 1-2 LSB of 8-bit output), with the
// flow maps read once per tile instead of filtered per pixel.
// Four warped samples, 4-way softmax blend.
// flowA / flowB are the level-0 outputs of flow_update (gamma.4 / delta.4),
// used as the network wrote them; the flow-grid to UV
// scale and the warp phase (2t towards the previous frame, 2(1-t) towards the
// current one) fold into two per-thread constants, so each warp position is
// one fma per component.
//
// The flow maps are small (a quarter of the flow grid, e.g. 80x45 at 720p) and
// are sampled at the pixel itself, so one 16x16 tile only touches a few flow
// texels (3x3 at 720p, at most 6x6 for flow scale 1). The tile loads them
// once into shared memory and filters them in ALU (bilinear, clamp to edge,
// as the clamp sampler would), instead of two filtered RGBA16F fetches per
// pixel. The image sizes are read once per tile as well. Only the frame and
// logit samples at the warped positions stay per-pixel texture fetches.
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
    uint _pad2;
} cb;
layout(binding = 0) uniform sampler2D prevFrame;
layout(binding = 1) uniform sampler2D curFrame;
layout(binding = 2) uniform sampler2D flowA;
layout(binding = 3) uniform sampler2D flowB;
layout(binding = 4) uniform sampler2D logits;
layout(binding = 0) uniform writeonly image2D outFrame;

// Flow texel footprint of one tile, stride 8 (at most 8x8 texels).
const int kTile = 8;
shared vec4 sFlowA[kTile * kTile];
shared vec4 sFlowB[kTile * kTile];
shared ivec4 sDims; // frame w, h; flow w, h

void main() {
    const uint li = gl_LocalInvocationIndex;
    if (li == 0u)
        sDims = ivec4(textureSize(prevFrame, 0), textureSize(flowA, 0));
    barrier();
    const ivec4 dims = sDims;
    const vec2 invS = 1.0 / vec2(dims.xy);
    const vec2 fsz = vec2(dims.zw);
    const vec2 g = invS * fsz;           // flow texels per pixel

    // First flow texel of the tile and the footprint size, from the same
    // expression every pixel uses below (monotonic in the pixel position).
    const vec2 t0 = vec2(gl_WorkGroupID.xy * 16u) + 0.5;
    const vec2 base = floor(t0 * g - 0.5);
    const vec2 nm2 = min(floor((t0 + 15.0) * g - 0.5) - base, float(kTile - 2));
    // Lanes 0..63 load flowA, 64..127 flowB: texel (li & 7, (li >> 3) & 7).
    if (li < 128u) {
        const uvec2 o = uvec2(li & 7u, (li >> 3u) & 7u);
        if (all(lessThanEqual(vec2(o), nm2 + 1.0))) {
            const ivec2 c = clamp(ivec2(base) + ivec2(o), ivec2(0), dims.zw - 1);
            const uint s = o.y * uint(kTile) + o.x;
            if (li < 64u)
                sFlowA[s] = texelFetch(flowA, c, 0);
            else
                sFlowB[s] = texelFetch(flowB, c, 0);
        }
    }
    barrier();

    const ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    const vec2 uv = (vec2(gid) + 0.5) * invS;
    const vec2 u = uv * fsz - 0.5;
    const vec2 fl = floor(u);
    const vec2 w = u - fl;
    // clamp to the loaded footprint, whatever fma contraction does to u
    const vec2 l = clamp(fl - base, vec2(0.0), nm2);
    const int k = int(fma(l.y, float(kTile), l.x));
    const float w11 = w.x * w.y;
    const float w10 = w.x - w11;
    const float w01 = w.y - w11;
    const float w00 = (1.0 - w.x) - w01;
    const vec4 fA = sFlowA[k] * w00 + sFlowA[k + 1] * w10 +
                    sFlowA[k + kTile] * w01 + sFlowA[k + kTile + 1] * w11;
    const vec4 fB = sFlowB[k] * w00 + sFlowB[k + 1] * w10 +
                    sFlowB[k + kTile] * w01 + sFlowB[k + kTile + 1] * w11;

    const float ts = cb.Timestamp;
    const float t1 = 1.0 - ts;
    const float sc = 2.0 * cb.ResolutionInvScale;
    const vec2 kPrev = (sc * ts) * invS;
    const vec2 kCur = (sc * t1) * invS;
    const vec2 q0 = fma(fA.xy, kPrev, uv);
    const vec2 q1 = fma(fA.zw, kCur, uv);
    const vec2 q2 = fma(fB.xy, kPrev, uv);
    const vec2 q3 = fma(fB.zw, kCur, uv);
    const float l0 = textureLod(logits, q0, 0.0).x;
    const float l1 = textureLod(logits, q1, 0.0).y;
    const float l2 = textureLod(logits, q2, 0.0).z;
    const float l3 = textureLod(logits, q3, 0.0).w;
    const vec4 p0 = textureLod(prevFrame, q0, 0.0);
    const vec4 c1 = textureLod(curFrame, q1, 0.0);
    const vec4 p2 = textureLod(prevFrame, q2, 0.0);
    const vec4 c3 = textureLod(curFrame, q3, 0.0);
    // Softmax weights (kept normalised so every weight stays in [0, 1]) times
    // the warp phase; the blend divides by their sum once.
    const float e0 = exp(l0); const float e1 = exp(l1);
    const float e2 = exp(l2); const float e3 = exp(l3);
    const float r = 1.0 / (e0 + e1 + e2 + e3);
    const float a0 = t1 * (e0 * r); const float a1 = ts * (e1 * r);
    const float a2 = t1 * (e2 * r); const float a3 = ts * (e3 * r);
    const vec4 num = p0 * a0 + c1 * a1 + p2 * a2 + c3 * a3;
    imageStore(outFrame, gid, num * (1.0 / ((a0 + a1) + (a2 + a3))));
}
