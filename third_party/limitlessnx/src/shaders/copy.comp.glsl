#version 460
// Copy/resample with integer InputOffset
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
    uint _pad2;
} cb;
layout(binding = 0) uniform sampler2D srcTex;
layout(binding = 0) uniform writeonly image2D dstImg;
void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    ivec2 src = gid + ivec2(cb.InputOffset);
    imageStore(dstImg, gid, texelFetch(srcTex, src, 0));
}
