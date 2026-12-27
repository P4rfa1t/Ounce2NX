// Replacement for the game's NDSR networks (agl_ndsr.pck, 24 compute shaders;
// shader_swap in patches/40-upscaling.ini): the bilinear stretch of
// 7963c69fa4f48840.glsl, then sharpened: each pixel moves away from the mean
// of its four neighbours (half the difference), kept between the five
// pixels' lowest and highest value so edges get no halo. Same bindings and
// push constants as the networks (see 7963c69fa4f48840.glsl).
//
// The game reads the scene by texel, so its handle names sampler 0. The
// runtime makes that a linear one and says so in the support buffer: the
// texture units then do the stretch (filtered). A thread makes a block two
// pixels wide and goes down it, reading four stretched pixels a row: the two
// below, and the row's left and right neighbours. Each step's pixels are the
// next one's row and then the row above it.
//
// Under a runtime without that sampler (walk) a thread walks one column of a
// band of rows and does the stretch itself: it keeps the last two source rows
// under it, mixed across for the pixel and its left and right neighbours, and
// reads a new row only when the stretch moves onto one.

#version 450 core
#extension GL_EXT_shader_image_load_formatted : enable
#extension GL_ARB_compute_shader : enable

layout (binding = 0, std140) uniform _support
{
    vec4 translator[128];
    uvec4 runtime; // x: 1 when sampler 0 filters
} support;

layout (binding = 1, std140) uniform _cp_c24
{
    precise vec4 data[4096];
} cp_c24;

layout (binding = 0) uniform sampler2D cp_t_tcb_8;
layout (binding = 0, rgba8) uniform image2D cp_i_tcb_4A_rgba8;
layout (local_size_x = 128, local_size_y = 1, local_size_z = 1) in;

// A block of filtered(): its columns and rows (a multiple of three).
const int k_w = 2, k_h = 30;

// a / b for 0 <= a < 2^22 and b > 0: the GPU has no integer divide.
int quot(int a, int b)
{
    int q = int((float(a) + 0.5) / float(b));
    if (q * b > a) {
        q--;
    }
    if ((q + 1) * b <= a) {
        q++;
    }
    return q;
}

// Pixel c, the sum of its neighbours, and the lowest and highest of the five.
vec3 sharp(vec3 c, vec3 sum, vec3 lo, vec3 hi)
{
    return max(min(1.5 * c - 0.125 * sum, hi), lo);
}

vec3 tap(float u, float v)
{
    return textureLod(cp_t_tcb_8, vec2(u, v), 0.0).rgb;
}

// One row of a block: a the row above it, c the row, d the row below (read
// here), o its first pixel.
void row(vec3 a0, vec3 a1, vec3 c0, vec3 c1, out vec3 d0, out vec3 d1, vec4 u, float v,
         float below, ivec2 o)
{
    vec3 l = tap(u.x, v), r = tap(u.w, v);
    d0 = tap(u.y, below);
    d1 = tap(u.z, below);
    vec3 n = min(c0, c1), x = max(c0, c1);
    vec3 p0 = sharp(c0, (l + c1) + (a0 + d0), min(min(n, l), min(a0, d0)),
                    max(max(x, l), max(a0, d0)));
    vec3 p1 = sharp(c1, (c0 + r) + (a1 + d1), min(min(n, r), min(a1, d1)),
                    max(max(x, r), max(a1, d1)));
    imageStore(cp_i_tcb_4A_rgba8, o, vec4(p0, 1.0));
    imageStore(cp_i_tcb_4A_rgba8, o + ivec2(1, 0), vec4(p1, 1.0));
}

// The networks write at least 48x48 pixels, so the picture holds a block: the
// last ones move back inside it and make some pixels a second time.
void filtered(int me, int threads, ivec4 src, ivec4 dst, ivec2 size, vec2 scale)
{
    // Texture coordinates stay between the centres of the source's first and
    // last texels, so its edge texels go on outside it.
    vec2 texel = 1.0 / vec2(textureSize(cp_t_tcb_8, 0));
    vec2 first = (vec2(src.xy) + 0.5) * texel, last = (vec2(src.xy + src.zw) + 0.5) * texel;
    vec2 step1 = scale * texel;
    int across = (size.x + k_w - 1) / k_w;
    int blocks = across * quot(size.y + k_h - 1, k_h);
    for (int b = me; b < blocks; b += threads) {
        int j = quot(b, across);
        ivec2 at = min(ivec2(b - j * across, j) * ivec2(k_w, k_h), size - ivec2(k_w, k_h));
        ivec2 o = dst.xy + at;
        vec2 p = (vec2(at) + 0.5) * step1 + vec2(src.xy) * texel;
        // The block's columns with their left and right neighbours.
        vec4 u = min(max(p.x + vec4(-1.0, 0.0, 1.0, 2.0) * step1.x, first.x), last.x);
        float v = max(p.y - step1.y, first.y);
        vec3 a0 = tap(u.y, v), a1 = tap(u.z, v);
        v = max(p.y, first.y);
        vec3 c0 = tap(u.y, v), c1 = tap(u.z, v);
        vec3 d0, d1;
        int end = o.y + k_h;
        float y = 0.0;
        do {
            float v1 = min(p.y + (y + 1.0) * step1.y, last.y);
            row(a0, a1, c0, c1, d0, d1, u, v, v1, o);
            float v2 = min(p.y + (y + 2.0) * step1.y, last.y);
            row(c0, c1, d0, d1, a0, a1, u, v1, v2, o + ivec2(0, 1));
            y += 3.0;
            v = min(p.y + y * step1.y, last.y);
            row(d0, d1, a0, a1, c0, c1, u, v2, v, o + ivec2(0, 2));
            o.y += 3;
        } while (o.y < end);
    }
}

vec3 texel(ivec2 p, ivec4 src)
{
    return texelFetch(cp_t_tcb_8, src.xy + clamp(p, ivec2(0), src.zw), 0).rgb;
}

// Source row y under the stretch of one column: texels a and a + 1, mixed.
vec3 mixed(int a, int y, float f, ivec4 src)
{
    return mix(texel(ivec2(a, y), src), texel(ivec2(a + 1, y), src), f);
}

void walk(int me, int threads, ivec4 src, ivec4 dst, ivec2 size, vec2 scale)
{
    // Bands of rows so every thread of the dispatch has columns to walk.
    int bands = max(quot(threads, size.x), 1);
    int rows = quot(size.y + bands - 1, bands);
    int runs = size.x * quot(size.y + rows - 1, rows);
    for (int s = me; s < runs; s += threads) {
        int band = quot(s, size.x);
        int x = s - band * size.x;
        int y0 = band * rows, y1 = min(y0 + rows, size.y);
        vec3 px = (vec3(x - 1, x, x + 1) + 0.5) * scale.x - 0.5;
        vec3 fx = floor(px);
        ivec3 ax = ivec3(fx);
        fx = px - fx;
        // Source rows held - held + 1, mixed across: left, centre, right.
        int held = -0x40000000;
        vec3 l0 = vec3(0.0), c0 = vec3(0.0), r0 = vec3(0.0);
        vec3 l1 = vec3(0.0), c1 = vec3(0.0), r1 = vec3(0.0);
        vec3 l = vec3(0.0), c = vec3(0.0), r = vec3(0.0), u = vec3(0.0);
        for (int y = y0 - 1; y <= y1; y++) {
            float py = (float(y) + 0.5) * scale.y - 0.5;
            float fy = floor(py);
            int a = int(fy);
            fy = py - fy;
            if (a != held) {
                if (a == held + 1) {
                    l0 = l1;
                    c0 = c1;
                    r0 = r1;
                } else {
                    l0 = mixed(ax.x, a, fx.x, src);
                    c0 = mixed(ax.y, a, fx.y, src);
                    r0 = mixed(ax.z, a, fx.z, src);
                }
                l1 = mixed(ax.x, a + 1, fx.x, src);
                c1 = mixed(ax.y, a + 1, fx.y, src);
                r1 = mixed(ax.z, a + 1, fx.z, src);
                held = a;
            }
            // d: the pixel below the one finished now (row y - 1).
            vec3 d = mix(c0, c1, fy);
            if (y > y0) {
                vec3 o = sharp(c, l + r + u + d, min(c, min(min(l, r), min(u, d))),
                               max(c, max(max(l, r), max(u, d))));
                imageStore(cp_i_tcb_4A_rgba8, dst.xy + ivec2(x, y - 1), vec4(o, 1.0));
            }
            u = c;
            c = d;
            l = mix(l0, l1, fy);
            r = mix(r0, r1, fy);
        }
    }
}

void main()
{
    ivec4 src = floatBitsToInt(cp_c24.data[0]);
    ivec4 dst = floatBitsToInt(cp_c24.data[1]);
    ivec2 size = dst.zw + 1;
    if (size.x < k_w || size.y < k_h) {
        return;
    }
    vec2 scale = vec2(src.zw + 1) / vec2(size);
    int threads = max(int(gl_NumWorkGroups.x * gl_NumWorkGroups.y), 1) * 128;
    int me = int(gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x) * 128 +
             int(gl_LocalInvocationID.x);
    if (support.runtime.x != 0u) {
        filtered(me, threads, src, dst, size, scale);
    } else {
        walk(me, threads, src, dst, size, scale);
    }
}
