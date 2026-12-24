#version 460
// Frame generation's UI mask (src/runtime/nvn_fg.c, frame_generation_ui):
// for each texel of limitlessNX's mask (half the frame's size, rounded up)
// whether the game drew over its picture there after the pass that finished
// the scene. The frame as it is presented (limitlessNX's input, which holds
// the window texture's bytes), read through an sRGB view (linear light, as
// the game wrote it), against the copy of the picture taken after that pass
// (linear light, a float format): a texel of the 2x2 it covers that differs
// by more than the 8-bit sRGB rounding is UI. The copy has the window
// texture's size; the frame's texel p is the copy's texel p + crop.xy.
// The eight fetches are all sent before any is compared, so they are in
// flight together. Counts the UI texels too, into four counters (the CPU
// adds them up), so that no thread waits for another: no shared memory and
// no barrier.

layout (local_size_x = 16, local_size_y = 8) in;
layout (binding = 0) uniform sampler2D shown; // the frame, sRGB view
layout (binding = 1) uniform sampler2D clean; // the picture before the UI
layout (binding = 0, r8) uniform writeonly image2D mask;
layout (std140, binding = 0) uniform Params {
    ivec4 crop; // xy: the frame's origin in the copy; zw: its size
    ivec4 size; // xy: the mask's size
    vec4 tol;   // a texel differs when max |a - b| > x + y * sqrt(max of a, b)
};
layout (std430, binding = 0) buffer Count { uint uiTexels[4]; };

float max3(vec3 v)
{
    return max(v.r, max(v.g, v.b));
}

// Whether frame texel a differs from clean texel b by more than the rounding.
bool differs(vec3 a, vec3 b, float yy)
{
    // The frame holds 0..1: the clean picture's brighter texels were
    // clamped when it was written.
    b = clamp(b, 0.0, 1.0);
    // d > x + y * sqrt(v), without the square root: both sides of
    // (d - x)^2 > y^2 * v are 0 or more.
    float e = max3(abs(a - b)) - tol.x;
    return e > 0.0 && e * e > yy * max(max3(a), max3(b));
}

void main()
{
    ivec2 m = ivec2(gl_GlobalInvocationID.xy);
    if (m.x >= size.x || m.y >= size.y) {
        return;
    }
    // The last row and column of an odd frame size count twice.
    ivec2 last = crop.zw - 1;
    ivec2 p0 = min(2 * m, last);
    ivec2 p1 = min(2 * m + ivec2(1, 0), last);
    ivec2 p2 = min(2 * m + ivec2(0, 1), last);
    ivec2 p3 = min(2 * m + ivec2(1, 1), last);
    vec3 a0 = texelFetch(shown, p0, 0).rgb;
    vec3 a1 = texelFetch(shown, p1, 0).rgb;
    vec3 a2 = texelFetch(shown, p2, 0).rgb;
    vec3 a3 = texelFetch(shown, p3, 0).rgb;
    vec3 b0 = texelFetch(clean, crop.xy + p0, 0).rgb;
    vec3 b1 = texelFetch(clean, crop.xy + p1, 0).rgb;
    vec3 b2 = texelFetch(clean, crop.xy + p2, 0).rgb;
    vec3 b3 = texelFetch(clean, crop.xy + p3, 0).rgb;
    float yy = tol.y * tol.y;
    bool ui = differs(a0, b0, yy) || differs(a1, b1, yy) || differs(a2, b2, yy) ||
              differs(a3, b3, yy);
    imageStore(mask, m, vec4(ui ? 1.0 : 0.0));
    if (ui) {
        atomicAdd(uiTexels[gl_LocalInvocationIndex & 3u], 1u);
    }
}
