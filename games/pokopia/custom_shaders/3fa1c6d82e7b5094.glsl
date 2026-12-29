// Replacement for the game's ground field update 70ab27e185dea4ab
// (shader_swap in patches/79-ground-field.ini): the same values, fewer reads.
// The field is a square of 512x512 cells around the player, for the grass and
// plants that bend. Each cell takes the largest of the objects that reach it
// (five floats each in texture buffer 8: x, -, z, outer radius, inner
// radius), pushes its height towards that object's, and keeps the direction
// away from it (storage buffer 0: direction x, z as bytes, whether it is
// pressed, the object; 255: none). The field moves with the player: a cell's
// old values come from the cell c3[1].w, c3[2].x further on.
// The original reads three floats of every object in every cell. Here each
// of the 32 threads of a warp reads one float, which is enough for eight
// objects, and the others take it from there.
#version 450 core
#extension GL_ARB_gpu_shader_int64 : enable
#extension GL_ARB_shader_ballot : enable
#extension GL_ARB_compute_shader : enable
#pragma optionNV(fastmath off)

layout (binding = 0, std140) uniform _support_buffer
{
    uint alpha_test;
    uint is_bgra[8];
    precise vec4 viewport_inverse;
    precise vec4 viewport_size;
    int frag_scale_count;
    precise float render_scale[73];
    ivec4 tfe_offset;
    int tfe_vertex_count;
} support_buffer;

layout (binding = 1, std140) uniform _cp_c3
{
    precise vec4 data[4096];
} cp_c3;

layout (binding = 2, std140) uniform _cp_c0
{
    precise vec4 data[4096];
} cp_c0;

layout (binding = 0, std430) buffer _cp_s0
{
    uint data[];
} cp_s0;

layout (binding = 1, std430) buffer _cp_s1
{
    uint data[];
} cp_s1;

layout (binding = 0) uniform samplerBuffer cp_t_tcb_8; // objects
layout (binding = 1) uniform samplerBuffer cp_t_tcb_C; // heights before
layout (binding = 2) uniform samplerBuffer cp_t_tcb_A; // directions before
layout (local_size_x = 32, local_size_y = 32, local_size_z = 1) in;

// Values below the smallest normal float count as 0 in a comparison.
float flushed(float x)
{
    return abs(x) < 1.17549435E-38 ? 0.0 : x;
}

uint to_byte(float v)
{
    precise float s = clamp(fma(v, 0.5, 0.5), 0.0, 1.0) * 255.0;
    return uint(max(trunc(s), 0.0));
}

// Object first + j for this cell, if it reaches the cell and is larger than
// the one so far; of equals the first stays. The original's comparisons count
// values below the smallest normal float as 0: a radius with such a square
// reaches nothing. Nor does an object past the last one (all 0).
#define TAKE(j) { \
    precise float jx = readInvocationARB(part, j * 4u); \
    precise float jz = readInvocationARB(part, j * 4u + 2u); \
    precise float jr = readInvocationARB(part, j * 4u + 3u); \
    precise float rr = jr * jr, jdx = x + (-jx), jdz = z + (-jz); \
    precise float dd = fma(jdx, jdx, jdz * jdz); \
    if (dd < rr && rr >= 1.17549435E-38 && jr > radius) { \
        object = first + j; \
        ox = jx; \
        oz = jz; \
        radius = jr; \
    } \
}

void main()
{
    int count = floatBitsToInt(cp_c3.data[0].x);
    int size = floatBitsToInt(cp_c3.data[0].y) << 5;
    int last = size - 1;
    precise float scale = 1.0 / float(size) * cp_c3.data[0].z;
    ivec2 cell = ivec2(gl_WorkGroupID.xy) * 32 + ivec2(gl_LocalInvocationID.xy);
    precise float x = fma(float(cell.x), scale, cp_c3.data[1].x);
    precise float z = fma(float(cell.y), scale, cp_c3.data[1].y);
    int at = cell.y * size + cell.x;
    int from = min(max(0, cell.y + floatBitsToInt(cp_c3.data[2].x)), last) * size +
               min(max(0, cell.x + floatBitsToInt(cp_c3.data[1].w)), last);

    int object = 255;
    float ox = 0.0, oz = 0.0, radius = 0.0;
    int lane = int(gl_SubGroupInvocationARB);
    for (int first = 0; first < count; first += 8) {
        int k = first + (lane >> 2), n = count - first;
        float part = 0.0;
        if (k < count && (lane & 3) != 1) {
            part = texelFetch(cp_t_tcb_8, k * 5 + (lane & 3)).x;
        }
        TAKE(0)
        TAKE(1)
        if (n > 2) {
            TAKE(2)
            TAKE(3)
            if (n > 4) {
                TAKE(4)
                TAKE(5)
                TAKE(6)
                TAKE(7)
            }
        }
    }

    precise float dx = x + (-ox), dz = z + (-oz);
    precise float height = 0.0;
    if (object != 255) {
        precise float inner = texelFetch(cp_t_tcb_8, object * 5 + 4).x;
        precise float dist = sqrt(fma(dz, dz, fma(dx, dx, inner * inner)));
        precise float push = 0.0;
        if (!(flushed(dist) >= flushed(radius))) {
            precise float full = radius * cp_c3.data[1].z;
            push = 1.0;
            if (!(flushed(dist) <= flushed(full))) {
                precise float past = dist + (-full), slope = 1.0 / ((-full) + radius);
                push = fma(-past, slope, 1.0);
            }
        }
        height = radius * push;
    }
    precise float old = texelFetch(cp_t_tcb_C, from).x;
    precise float step = (-old) + height;
    bool higher = flushed(height) > flushed(old);
    if (flushed(old) > 0.0 || object != 255) {
        precise vec2 dir;
        precise float dd = fma(dx, dx, dz * dz);
        bool turned = false;
        if (flushed(dd) > 0.001192 && higher) {
            turned = floatBitsToInt(texelFetch(cp_t_tcb_A, from * 4 + 2).x) == 0;
        }
        if (turned) {
            precise float one = inversesqrt(dd);
            dir = vec2(dx * one, dz * one);
        } else {
            precise float bx = float(floatBitsToInt(texelFetch(cp_t_tcb_A, from * 4).x));
            precise float bz = float(floatBitsToInt(texelFetch(cp_t_tcb_A, from * 4 + 1).x));
            dir = vec2(fma(bx, 0.00787401572, -1.0), fma(bz, 0.00787401572, -1.0));
        }
        cp_s0.data[at * 4] = to_byte(dir.x);
        cp_s0.data[at * 4 + 1] = to_byte(dir.y);
        step = step * (higher ? cp_c3.data[2].y : cp_c3.data[2].z);
    }
    cp_s0.data[at * 4 + 2] = flushed(height) > 0.0 ? 1u : 0u;
    cp_s0.data[at * 4 + 3] = uint(object);
    cp_s1.data[at] = floatBitsToUint(old + step);
}
