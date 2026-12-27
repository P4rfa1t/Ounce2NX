// Replacement for the game's SMAA blend pass (pixel shader f9b50f0536b57926;
// shader_swap in patches/80-anti-aliasing.ini): FXAA on the scene, in that
// one pass. The pass's bindings: texture binding 1 (the scene: linear light
// in a float format, sampled linear and clamped), texture binding 0 (SMAA's
// blend weights, not read here), push constants (bank 24): data[0].xy one
// pixel in texture coordinates. in_attr0.xy is the pixel's texture
// coordinate.
// The algorithm is the runtime's own FXAA (src/runtime/shaders/
// upfxaa_fsh.glsl, after the quality path of FXAA 3.11):
// - a pixel whose cross of neighbours has little contrast stays as it is;
// - else the edge runs along the rows or along the columns, whichever way
//   the luma changes less;
// - a walk along the edge, on the line half a pixel toward the steeper
//   neighbour, finds both of its ends;
// - the pixel is blended with that neighbour by how near it is to the
//   nearer end, at least by a sub-pixel term from its 3x3 neighbourhood.
// The luma is the square root of the linear luma, so the thresholds see
// about a perceptual scale: the game's edge pass compares the square roots
// of the colours the same way.
#version 450 core

layout (binding = 1, std140) uniform _fp_c24
{
    precise vec4 data[4096];
} fp_c24;

layout (binding = 1) uniform sampler2D fp_t_tcb_8;
layout (location = 0) in vec4 in_attr0;

layout (location = 0) out vec4 out_attr0;

// Contrast below the larger of these is no edge: an absolute floor (dark
// areas) and a part of the brightest luma of the cross.
const float k_edge_min = 0.0312;
const float k_edge_rel = 0.125;
// How much of the sub-pixel term (single-pixel detail) is used.
const float k_subpix = 0.75;

vec4 colour(vec2 uv)
{
    return textureLod(fp_t_tcb_8, uv, 0.0);
}

float luma(vec2 uv)
{
    return sqrt(max(dot(colour(uv).rgb, vec3(0.299, 0.587, 0.114)), 0.0));
}

// The linear luma at uv, less mid.
float over(vec2 uv, float mid)
{
    vec3 c = colour(uv).rgb;
    return c.r * 0.299 + (c.g * 0.587 + (c.b * 0.114 - mid));
}

// Where an edge ends one way: d how far, l the luma there (less mid), go
// whether the walk still goes on.
struct End {
    float d, l;
    bool go;
};

// Three looks of the walk, at pixels at along dir: the edge ends at the first
// one whose luma is limit or more from the edge's, or else for now at the last.
void look(vec2 on, vec2 dir, vec3 at, float mid, float limit, inout End end)
{
    vec3 l = vec3(over(on + dir * at.x, mid), over(on + dir * at.y, mid),
                  over(on + dir * at.z, mid));
    bool x = abs(l.x) >= limit, y = abs(l.y) >= limit, z = abs(l.z) >= limit;
    end.d = mix(end.d, mix(mix(at.z, at.y, y), at.x, x), end.go);
    end.l = mix(end.l, mix(mix(l.z, l.y, y), l.x, x), end.go);
    end.go = end.go && !(x || y || z);
}

void main()
{
    vec2 uv = in_attr0.xy, px = fp_c24.data[0].xy;
    vec4 cm = colour(uv);
    // The cross: the rows before and after (n, s) and the columns left and
    // right (w, e).
    float lm = sqrt(max(dot(cm.rgb, vec3(0.299, 0.587, 0.114)), 0.0));
    float ln = luma(vec2(uv.x, uv.y - px.y)), ls = luma(vec2(uv.x, uv.y + px.y));
    float lw = luma(vec2(uv.x - px.x, uv.y)), le = luma(vec2(uv.x + px.x, uv.y));
    float lo = min(lm, min(min(ln, ls), min(lw, le)));
    float hi = max(lm, max(max(ln, ls), max(lw, le)));
    float range = hi - lo;
    if (range < max(k_edge_min, hi * k_edge_rel)) {
        out_attr0 = cm; // no edge: the scene as it is
        return;
    }
    float lnw = luma(uv - px), lse = luma(uv + px);
    float lne = luma(vec2(uv.x + px.x, uv.y - px.y)), lsw = luma(vec2(uv.x - px.x, uv.y + px.y));

    // How much the luma bends across the rows (an edge along the rows) and
    // across the columns, the middle line counted twice.
    float across_rows = abs(lnw + lsw - 2.0 * lw) + 2.0 * abs(ln + ls - 2.0 * lm) +
                        abs(lne + lse - 2.0 * le);
    float across_cols = abs(lnw + lne - 2.0 * ln) + 2.0 * abs(lw + le - 2.0 * lm) +
                        abs(lsw + lse - 2.0 * ls);
    bool rows = across_rows >= across_cols;

    // The two neighbours across the edge; the steeper side is the one the
    // edge lies toward.
    float l1 = rows ? ln : lw, l2 = rows ? ls : le;
    float g1 = abs(l1 - lm), g2 = abs(l2 - lm);
    bool side1 = g1 >= g2;
    float g = 0.25 * max(g1, g2);
    float l_edge = 0.5 * (lm + (side1 ? l1 : l2));
    vec2 across = rows ? vec2(0.0, px.y) : vec2(px.x, 0.0);
    across = side1 ? -across : across;
    vec2 along = rows ? vec2(px.x, 0.0) : vec2(0.0, px.y);

    // The walk, on the line between the pixel and that neighbour (a
    // bilinear tap there averages the two rows or columns). An end is where
    // the luma is g or more from l_edge. Without the square root: where the
    // linear luma is 2 * l_edge * g or more from l_edge^2 + g^2.
    vec2 on = uv + 0.5 * across;
    float mid = l_edge * l_edge + g * g, limit = 2.0 * l_edge * g;
    // Fine near the pixel, wider apart further away; three looks each way at
    // a time.
    End e1 = End(0.0, 0.0, true), e2 = e1;
    look(on, -along, vec3(1.0, 2.0, 3.0), mid, limit, e1);
    look(on, along, vec3(1.0, 2.0, 3.0), mid, limit, e2);
    if (e1.go || e2.go) {
        look(on, -along, vec3(4.0, 5.0, 6.5), mid, limit, e1);
        look(on, along, vec3(4.0, 5.0, 6.5), mid, limit, e2);
        if (e1.go || e2.go) {
            look(on, -along, vec3(8.5, 10.5, 12.5), mid, limit, e1);
            look(on, along, vec3(8.5, 10.5, 12.5), mid, limit, e2);
            if (e1.go || e2.go) {
                look(on, -along, vec3(14.5, 18.5, 26.5), mid, limit, e1);
                look(on, along, vec3(14.5, 18.5, 26.5), mid, limit, e2);
            }
        }
    }
    bool near1 = e1.d < e2.d;
    float offset = 0.5 - min(e1.d, e2.d) / (e1.d + e2.d);
    // Blend only toward an end where the luma goes the other way than here.
    if (((near1 ? e1.l : e2.l) < -g * g) == (lm < l_edge)) {
        offset = 0.0;
    }

    // The sub-pixel term: the pixel against its 3x3 neighbourhood.
    float l_avg = (2.0 * (ln + ls + lw + le) + lnw + lne + lsw + lse) / 12.0;
    float sub = clamp(abs(l_avg - lm) / range, 0.0, 1.0);
    sub = (-2.0 * sub + 3.0) * sub * sub;
    offset = max(offset, sub * sub * k_subpix);

    // A bilinear tap that far toward the neighbour blends the two.
    out_attr0 = colour(uv + offset * across);
}
