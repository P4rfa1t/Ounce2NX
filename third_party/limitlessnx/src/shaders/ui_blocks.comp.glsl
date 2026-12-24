#version 460
// UI masks (LimitlessFgConfig.ui_mask; fg.h, "UI masks"), at each push of
// a frame whose pair has a mask: for each block of 16x16 texels of the
// frame's mask, 1 where any texel is above 0, into the frame's blocks; and
// that or the frame before's block into the pair's blocks, which
// generate_ui samples to find the pixels near UI. One thread a block, 8x8
// blocks a work group: the block's texels in 64 gathers of 2x2, eight at a
// time (exact texel values; past the mask's last row or column the
// clamp-to-edge sampler repeats that block's own last ones), with no shared
// memory and no barrier. The mask (or the zero texture, for a frame
// without one) and the blocks before (or the zero texture) are sampled from
// their size in the CB (FrameSize: mask width | height << 16), so the 1x1
// zero texture reads 0 everywhere.
layout(local_size_x = 8, local_size_y = 8) in;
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
layout(binding = 0) uniform sampler2D ui;
layout(binding = 1) uniform sampler2D blocksBefore;
layout(binding = 0, r8) uniform writeonly image2D blocks;
layout(binding = 1, r8) uniform writeonly image2D pairBlocks;
void main() {
    ivec2 b = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = ivec2(uvec2(cb.FrameSize & 0xFFFFu, cb.FrameSize >> 16));
    ivec2 bsize = (size + 15) / 16;
    if (b.x >= bsize.x || b.y >= bsize.y) {
        return;
    }
    vec2 inv = 1.0 / vec2(size);
    // A gather at the corner shared by texels (x, y) to (x + 1, y + 1)
    // returns those four.
    vec2 o = vec2(b * 16 + 1);
    float m = 0.0;
    for (int j = 0; j < 16; j += 2) {
        // A row of eight gathers, all sent before the first max. precise
        // keeps each where it is written: else the compiler moves each down
        // to the max that uses it, and only one is in flight at a time.
        vec2 r = o + vec2(0.0, float(j));
        precise vec4 g0 = textureGather(ui, r * inv, 0);
        precise vec4 g1 = textureGather(ui, (r + vec2(2.0, 0.0)) * inv, 0);
        precise vec4 g2 = textureGather(ui, (r + vec2(4.0, 0.0)) * inv, 0);
        precise vec4 g3 = textureGather(ui, (r + vec2(6.0, 0.0)) * inv, 0);
        precise vec4 g4 = textureGather(ui, (r + vec2(8.0, 0.0)) * inv, 0);
        precise vec4 g5 = textureGather(ui, (r + vec2(10.0, 0.0)) * inv, 0);
        precise vec4 g6 = textureGather(ui, (r + vec2(12.0, 0.0)) * inv, 0);
        precise vec4 g7 = textureGather(ui, (r + vec2(14.0, 0.0)) * inv, 0);
        vec4 g = max(max(max(g0, g1), max(g2, g3)), max(max(g4, g5), max(g6, g7)));
        m = max(m, max(max(g.x, g.y), max(g.z, g.w)));
    }
    float mine = m > 0.0 ? 1.0 : 0.0;
    float before = textureLod(blocksBefore, (vec2(b) + 0.5) / vec2(bsize), 0.0).x;
    imageStore(blocks, b, vec4(mine));
    imageStore(pairBlocks, b, vec4(max(mine, before)));
}
