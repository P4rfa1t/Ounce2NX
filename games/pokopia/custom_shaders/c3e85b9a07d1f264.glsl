// Replacement for the game's anti-aliasing ed5f4c6386ca621d (shader_swap in
// patches/80-anti-aliasing.ini): the same picture, fewer instructions.
// The scene (texture 8) is read at the pixel and at its four corners. Where
// their brightness differs enough, the pixel becomes the average of two or
// four reads along the edge. data[6]: the two limits, sharpness and distance;
// data[12].z and data[13].xy: the part of the texture the picture fills;
// data[9].x: strength of a blur towards data[8].xy; data[7].y: gamma;
// data[8].w: brightness.
// The original checks each of the reads against the picture's borders, and
// picks both coordinates of each by the answer. Here one test finds the
// pixels at a border, and only those go through that.
#version 450 core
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

layout (binding = 1, std140) uniform _fp_c5
{
    precise vec4 data[4096];
} fp_c5;

layout (binding = 0) uniform sampler2D fp_t_tcb_8;
layout (location = 0) in vec4 in_attr0;
layout (location = 0) out vec4 out_attr0;

#define LUMA(c) fma(c.z, 0.0713300034, fma(c.x, 0.222014993, c.y * 0.706655025))
#define OUTSIDE(px, py) (px > fp_c5.data[12].z || py < fp_c5.data[13].y || px < fp_c5.data[13].x)

// A read outside the picture's part of the texture is made at the pixel itself.
#define KEEP_INSIDE(ax, ay, bx, by, cx, cy, dx, dy) { \
    if (OUTSIDE(ax, ay)) { ax = x; ay = y; } \
    if (OUTSIDE(bx, by)) { bx = x; by = y; } \
    if (OUTSIDE(cx, cy)) { cx = x; cy = y; } \
    if (OUTSIDE(dx, dy)) { dx = x; dy = y; } \
}

#define READ4(ax, ay, bx, by, cx, cy, dx, dy) { \
    ca = textureLod(fp_t_tcb_8, vec2(ax, ay), 0.0).xyz; \
    cb = textureLod(fp_t_tcb_8, vec2(bx, by), 0.0).xyz; \
    cc = textureLod(fp_t_tcb_8, vec2(cx, cy), 0.0).xyz; \
    cd = textureLod(fp_t_tcb_8, vec2(dx, dy), 0.0).xyz; \
}

vec3 radial_blur(vec3 first, precise float x, precise float y)
{
    precise float cy = fma(y, 2.0, -1.0) + (-fp_c5.data[8].y);
    precise float cx = fma(x, 2.0, -1.0) + (-fp_c5.data[8].x);
    precise float power = exp2(log2(abs(fma(cx, cx, cy * cy))) * fp_c5.data[9].y) * fp_c5.data[9].x;
    precise float sy = cy * power, sx = cx * power;
    precise float px = sx * (-fp_c5.data[0].x), py = sy * (-fp_c5.data[0].y);
    int steps = min(int(trunc(fp_c5.data[9].z)), max(int(trunc(sqrt(fma(px, px, py * py)))), 1));
    precise float total = 1.0;
    precise vec3 sum = first;
    if (steps > 1) {
        precise float part = 1.0 / float(steps);
        for (int i = 1; i < steps; i++) {
            x = sx * (-part) + x;
            y = sy * (-part) + y;
            precise vec3 c = textureLod(fp_t_tcb_8, vec2(x, y), 0.0).xyz;
            precise float w = exp2(log2(abs(clamp(fma((-float(i)), part, 1.0), 0.0, 1.0))) * fp_c5.data[9].w);
            total = w + total;
            sum.x = fma(c.x, w, sum.x);
            sum.y = fma(c.y, w, sum.y);
            sum.z = fma(c.z, w, sum.z);
            if (w < total * 0.00392156886) {
                break;
            }
        }
    }
    precise float one = 1.0 / total;
    return vec3(one * sum.x, one * sum.y, one * sum.z);
}

void main()
{
    precise float x = in_attr0.x, y = in_attr0.y;
    precise vec3 c;
    if (0.0 < fp_c5.data[6].w) {
        ivec2 size = textureSize(fp_t_tcb_8, 0);
        precise float tx = 1.0 / float(size.x), ty = 1.0 / float(size.y);
        precise float x0 = fma(tx, -0.5, x), x1 = fma(tx, 0.5, x);
        precise float y0 = fma(ty, -0.5, y), y1 = fma(ty, 0.5, y);
        precise float ax, ay, bx, by, cx, cy, dx, dy;
        precise vec3 ca, cb, cc, cd;
        if (x0 < fp_c5.data[13].x || x1 > fp_c5.data[12].z || y0 < fp_c5.data[13].y) {
            ax = x0, ay = y0, bx = x1, by = y0, cx = x0, cy = y1, dx = x1, dy = y1;
            KEEP_INSIDE(ax, ay, bx, by, cx, cy, dx, dy)
            READ4(ax, ay, bx, by, cx, cy, dx, dy)
        } else {
            READ4(x0, y0, x1, y0, x0, y1, x1, y1)
        }
        c = textureLod(fp_t_tcb_8, vec2(x, y), 0.0).xyz;
        precise float la = LUMA(ca), lc = LUMA(cc), lb = LUMA(cb) + 0.00260416674, ld = LUMA(cd), l = LUMA(c);
        precise float low = min(min(la, lc), min(ld, lb)), high = max(max(la, lc), max(ld, lb));
        precise float range = (-min(l, low)) + max(l, high);
        if (!(range < max(high * fp_c5.data[6].x, fp_c5.data[6].y))) {
            precise float down = (-la) + ld, up = lc + (-lb);
            precise float gx = up + down, gy = up + (-down);
            precise float one = inversesqrt(fma(gx, gx, gy * gy));
            precise float ux = gx * one, uy = gy * one;
            precise float wx = tx * fp_c5.data[6].w, wy = ty * fp_c5.data[6].w;
            precise float far = 1.0 / (min(abs(ux), abs(uy)) * fp_c5.data[6].z);
            precise float vx = min(max(ux * far, -2.0), 2.0), vy = min(max(uy * far, -2.0), 2.0);
            precise float tx2 = tx * 2.0, ty2 = ty * 2.0;
            ax = fma((-ux), wx, x);
            ay = fma((-uy), wy, y);
            bx = fma(ux, wx, x);
            by = fma(uy, wy, y);
            cx = fma((-vx), tx2, x);
            cy = fma((-vy), ty2, y);
            dx = fma(vx, tx2, x);
            dy = fma(vy, ty2, y);
            if (OUTSIDE(ax, ay) || OUTSIDE(bx, by) || OUTSIDE(cx, cy) || OUTSIDE(dx, dy)) {
                KEEP_INSIDE(ax, ay, bx, by, cx, cy, dx, dy)
            }
            READ4(ax, ay, bx, by, cx, cy, dx, dy)
            precise vec3 two = ca + cb;
            precise vec3 four = two + (cc + cd);
            precise float lf = fma(four.z, 0.0178325009, fma(four.x, 0.0555037484, four.y * 0.176663756));
            c = four * 0.25;
            if (lf < low || lf > high) {
                c = two * 0.5;
            }
        }
    } else {
        c = texelFetch(fp_t_tcb_8, ivec2(int(trunc(gl_FragCoord.x)), int(trunc(gl_FragCoord.y))), 0).xyz;
    }
    if (0.0 != fp_c5.data[9].x || 1.0 != fp_c5.data[7].y) {
        if (0.0 != fp_c5.data[9].x) {
            c = radial_blur(c, x, y);
        }
        if (1.0 != fp_c5.data[7].y) {
            c.x = exp2(log2(abs(c.x)) * fp_c5.data[7].y);
            c.y = exp2(log2(abs(c.y)) * fp_c5.data[7].y);
            c.z = exp2(log2(abs(c.z)) * fp_c5.data[7].y);
        }
    }
    out_attr0 = vec4(c * fp_c5.data[8].w, 1.0);
}
