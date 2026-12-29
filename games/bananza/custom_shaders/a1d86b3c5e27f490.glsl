// Replacement for the ground's triangle culling shader (geometry shader
// 5d537f7630ec3671, shader_swap in profile.ini). The depth pass runs it on
// every triangle of the ground: one that can be seen goes on, and its three
// vertex numbers go into the index buffer the full draw then uses.
// The pass's bindings: in_attr0 is the vertex's position on the screen
// (-1 to 1) in xy and its number in z; row 18 of the camera's buffer starts
// with the picture's size; storage buffer 0 counts the indices and storage
// buffer 1 takes them, 16 bits each.
// A triangle is left out where
// - it faces away from the camera,
// - its box on the screen holds no pixel's centre of the picture (these two
//   as the game's shader does it),
// - its box holds one or two centres each way and all of them lie outside
//   the triangle: the full draw would set it up for nothing.
// The GPU rounds a corner to 1/256 of a pixel. So the box is 1/128 wider all
// around, and a centre has to lie outside a side by more than that rounding
// can move the side (slack). The part of it that does not depend on the size
// is for the rounding of the numbers themselves.
#version 450 core
#extension GL_ARB_gpu_shader_int64 : enable
#extension GL_ARB_shader_ballot : enable
#extension GL_ARB_shader_viewport_layer_array : enable
#extension GL_NV_viewport_array2 : enable
#pragma o2n_gs_passthrough
#pragma optionNV(fastmath off)

layout (binding = 2, std140) uniform _gp_c3
{
    precise vec4 data[4096];
} gp_c3;

layout (binding = 0, std430) buffer _gp_s0
{
    uint data[];
} gp_s0;

layout (binding = 1, std430) buffer _gp_s1
{
    uint data[];
} gp_s1;

layout (invocations = 1, triangles) in;
layout (triangle_strip, max_vertices = 3) out;
layout (viewport_relative) out highp int gl_Layer;

layout (location = 0) in vec4 in_attr0[];

// 0 or more where one of the pixel centres in the box may lie in the
// triangle. a, b and c are its corners in pixels, from the box's first centre
// on; more is 1 where the box holds a second centre that way, else 0.
float on_a_centre(vec2 a, vec2 b, vec2 c, vec2 more, float slack)
{
    vec3 dx = vec3(b.x - a.x, c.x - b.x, a.x - c.x);
    vec3 dy = vec3(b.y - a.y, c.y - b.y, a.y - c.y);
    // Twice the area between each side and the centre, positive inside.
    vec3 e = fma(dy, vec3(a.x, b.x, c.x), slack - dx * vec3(a.y, b.y, c.y));
    vec3 right = fma(dy, vec3(-more.x), e);
    vec3 e2 = fma(dx, vec3(more.y), e), r2 = fma(dx, vec3(more.y), right);
    float in1 = min(min(e.x, e.y), e.z);
    float in2 = min(min(right.x, right.y), right.z);
    float in3 = min(min(e2.x, e2.y), e2.z);
    float in4 = min(min(r2.x, r2.y), r2.z);
    return max(max(in1, in2), max(in3, in4));
}

// The three vertex numbers to the index buffer, from index at on. The word
// that holds only one of them is shared with the triangle beside it.
void write_indices(uint at, uvec3 v)
{
    bool odd = (at & 1u) != 0u;
    uint word = at >> 1;
    gp_s1.data[odd ? word + 1u : word] = odd ? v.y | v.z << 16 : v.x | v.y << 16;
    uint shared_word = odd ? word : word + 1u;
    atomicAnd(gp_s1.data[shared_word], odd ? 0x0000FFFFu : 0xFFFF0000u);
    atomicOr(gp_s1.data[shared_word], odd ? v.x << 16 : v.z);
}

void main()
{
    // Everything that needs a corner's values comes before the first branch:
    // uam works out again where the corners lie in each block that reads one.
    precise vec3 a = gl_in[0].gl_Position.xyw;
    precise vec3 b = gl_in[1].gl_Position.xyw;
    precise vec3 c = gl_in[2].gl_Position.xyw;
    vec2 size = gp_c3.data[18].xy, half_size = 0.5 * size;
    vec2 pa = fma(in_attr0[0].xy, half_size, half_size);
    vec2 pb = fma(in_attr0[1].xy, half_size, half_size);
    vec2 pc = fma(in_attr0[2].xy, half_size, half_size);
    uvec3 number = min(uvec3(in_attr0[0].z, in_attr0[1].z, in_attr0[2].z), uvec3(0xFFFFu));
    float nearest = min(min(a.z, b.z), c.z);
    // Positive for a triangle that faces the camera, whatever the signs of
    // its w.
    precise float face = fma(a.z, fma(b.x, c.y, -(b.y * c.x)),
                             fma(a.x, fma(b.y, c.z, -(b.z * c.y)),
                                 a.y * fma(b.z, c.x, -(b.x * c.z))));
    // The first centre in the box, and how many there are each way.
    vec2 lo = min(pc, min(pa, pb)), hi = max(pc, max(pa, pb));
    vec2 first = max(roundEven(lo - 0.0078125), vec2(0.0));
    vec2 count = min(roundEven(hi + 0.0078125), size) - first;
    bool keep = min(face, min(count.x, count.y)) > 0.0;
    if (keep) {
        // Three centres or more one way: it goes on. So does one with a
        // corner behind the camera, whose place on the screen means nothing,
        // if the box, made from these places too, has not dropped it before:
        // the game's own shader asks it the same way.
        float sure = max(max(count.x, count.y) - 2.5, -nearest);
        // The GPU rounds each corner to 1/256 of a pixel, which moves the area
        // between a side and a centre in the box by up to 3/256 of the box's
        // width and height together.
        vec2 box = hi - lo, origin = first + 0.5;
        float slack = fma(box.x + box.y, 0.015625, half_size.x * half_size.y * 1.2e-7);
        keep = max(sure, on_a_centre(pa - origin, pb - origin, pc - origin, count - 1.0,
                                     slack)) >= 0.0;
    }
    gl_Layer = 0;
    gl_ViewportMask[0] = keep ? 1 : 0;
    if (keep) {
        // One thread reserves the room for all the warp's triangles.
        uint kept = unpackUint2x32(ballotARB(true)).x;
        uint one = uint(findMSB(kept));
        uint at = 0u;
        if (gl_SubGroupInvocationARB == one) {
            at = atomicAdd(gp_s0.data[0], uint(bitCount(kept)) * 3u);
        }
        at = readInvocationARB(at, one);
        uint before = uint(bitCount(unpackUint2x32(gl_SubGroupLtMaskARB).x & kept));
        write_indices(at + before * 3u, number);
    }
}
