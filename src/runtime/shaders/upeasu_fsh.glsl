#version 460
// FSR 1's first pass, part two (o2n/upscale.h): EASU, the edge-adaptive
// upscale of AMD FidelityFX FSR 1 (MIT, notice in LICENSE-FSR1.txt).
// Twelve texels around the output pixel's position; the local edge
// direction and length, which EASU adds up from the four nearest texels
// with the pixel's bilinear weights, come blended in one bilinear fetch of
// the first part's result (upeasa_fsh.glsl); then an approximated Lanczos
// 2 kernel stretched along the edge, clamped to the four nearest texels.
// The fetches stay in the crop. Its tone-mapped variant writes the
// tone-mapped result for RCAS or restores linear light for EASU-only, and the source's
// alpha, bilinear from the four nearest texels.

layout (location = 0) out vec4 out_colour;
layout (binding = 0) uniform sampler2D src;
layout (binding = 1) uniform sampler2D ana; // the first part's result: the crop and a ring
layout (std140, binding = 0) uniform Up {
    vec4 frag; // output position: x = fc.x + frag.x, y = fc.y * frag.y + frag.z
    vec4 map;  // source texel coordinate = output position * map.xy + map.zw
    vec4 lim;  // texel centres of the crop's edges
    vec4 misc; // xy: 1 / the size of ana's texture, z: restore linear light
    ivec4 box; // first and last texel of the crop
};

#ifdef O2N_TM
// The tone-mapped variant (o2n/upscale.h; app/Makefile defines O2N_TM):
// the source is linear light, read through c / (1 + max(r, g, b)).
vec3 tonemap(vec3 c)
{
    c = max(c, vec3(0.0));
    return c / (1.0 + max(max(c.r, c.g), c.b));
}
#endif

// One texel of the crop.
#ifdef O2N_TM
#define FETCH(x, y) tonemap(texelFetch(src, ivec2(x, y), 0).rgb)
#else
#define FETCH(x, y) texelFetch(src, ivec2(x, y), 0).rgb
#endif

// One tap of colour c whose offset (texels from the position), rotated
// along the edge and stretched, is v.
void easu_tap(inout vec3 acc, inout float accw, vec2 v, float lob, float clp, vec3 c)
{
    float d2 = min(dot(v, v), clp);
    // (25/16 * (2/5 * x^2 - 1)^2 - (25/16 - 1)) * (lob * x^2 - 1)^2, the
    // first factor expanded: 1/4 x^4 - 5/4 x^2 + 1.
    float wb = (0.25 * d2 - 1.25) * d2 + 1.0;
    float wa = lob * d2 - 1.0;
    float w = wb * (wa * wa);
    acc += c * w;
    accw += w;
}

void main()
{
    vec2 o = vec2(gl_FragCoord.x + frag.x, gl_FragCoord.y * frag.y + frag.z);
    // Relative to the texel centres: f is the texel above left of it.
    vec2 pp = o * map.xy + map.zw - 0.5;
    vec2 fp = floor(pp);
    pp -= fp;
    ivec2 i = ivec2(fp);
    // The crop's columns and rows the twelve texels come from, clamped. The
    // position is inside the crop, so i is from its first texel - 1 to its
    // last: each needs one side only.
    int x0 = max(i.x - 1, box.x), x1 = max(i.x, box.x);
    int x2 = min(i.x + 1, box.z), x3 = min(i.x + 2, box.z);
    int y0 = max(i.y - 1, box.y), y1 = max(i.y, box.y);
    int y2 = min(i.y + 1, box.w), y3 = min(i.y + 2, box.w);
    // Direction and edge length: f, g, j and k's, blended by pp (the
    // texture's bilinear filter does EASU's weighting). The position in
    // ana's texels: its first is the ring's, one before the crop's.
    vec2 at = o * map.xy + map.zw - vec2(box.xy) + 1.0;
    vec3 an = textureLod(ana, at * misc.xy, 0.0).xyz;
    vec2 dir = an.xy;
    float len = an.z;

    // Normalised direction (none: along x).
    float dirr = dot(dir, dir);
    bool zro = dirr < 1.0 / 32768.0;
    dirr = zro ? 1.0 : inversesqrt(dirr);
    dir.x = zro ? 1.0 : dir.x;
    dir *= dirr;
    // Edge length 0..2 to 0..1, shaped.
    len = len * 0.5;
    len *= len;
    // Kernel stretch: 1 along an axis to sqrt(2) on a diagonal.
    float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    // The window: from sqrt(2) to slightly beyond 2 on edges.
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    // A tap's offset is (its texel - the position); rotated by dir and
    // stretched by len2 it is linear in the texel, so the taps step from
    // the one at f: one texel right adds sx, one down adds sy.
    vec2 ax = dir * len2.x, ay = vec2(-dir.y, dir.x) * len2.y;
    vec2 sx = vec2(ax.x, ay.x), sy = vec2(ax.y, ay.y);
    vec2 v0 = -vec2(dot(pp, ax), dot(pp, ay)); // f's
    vec2 vu = v0 - sy, vd = v0 + sy, vd2 = vd + sy; // b's, j's, n's

    //    b c
    //  e f g h
    //  i j k l
    //    n o
    // The four nearest first (the clamp below needs them), each texel
    // fetched just before its tap.
    vec3 acc = vec3(0.0);
    float accw = 0.0;
    vec3 f = FETCH(x1, y1), g = FETCH(x2, y1);
    vec3 j = FETCH(x1, y2), k = FETCH(x2, y2);
    vec3 mn4 = min(min(f, g), min(j, k));
    vec3 mx4 = max(max(f, g), max(j, k));
    easu_tap(acc, accw, v0, lob, clp, f);
    easu_tap(acc, accw, v0 + sx, lob, clp, g);
    easu_tap(acc, accw, vd, lob, clp, j);
    easu_tap(acc, accw, vd + sx, lob, clp, k);
    easu_tap(acc, accw, vu, lob, clp, FETCH(x1, y0));
    easu_tap(acc, accw, vu + sx, lob, clp, FETCH(x2, y0));
    easu_tap(acc, accw, v0 - sx, lob, clp, FETCH(x0, y1));
    easu_tap(acc, accw, v0 + 2.0 * sx, lob, clp, FETCH(x3, y1));
    easu_tap(acc, accw, vd - sx, lob, clp, FETCH(x0, y2));
    easu_tap(acc, accw, vd + 2.0 * sx, lob, clp, FETCH(x3, y2));
    easu_tap(acc, accw, vd2, lob, clp, FETCH(x1, y3));
    easu_tap(acc, accw, vd2 + sx, lob, clp, FETCH(x2, y3));

    // Normalise, and no ringing: within the four nearest texels.
#ifdef O2N_TM
    float fa = texelFetch(src, ivec2(x1, y1), 0).a, ga = texelFetch(src, ivec2(x2, y1), 0).a;
    float ja = texelFetch(src, ivec2(x1, y2), 0).a, ka = texelFetch(src, ivec2(x2, y2), 0).a;
    vec3 c = min(mx4, max(mn4, acc / max(accw, 1.0 / 65536.0)));
    if (misc.z > 0.0) {
        c = clamp(c, vec3(0.0), vec3(1.0 - 1.0 / 4096.0));
        c /= 1.0 - max(max(c.r, c.g), c.b);
    }
    out_colour = vec4(c,
                      mix(mix(fa, ga, pp.x), mix(ja, ka, pp.x), pp.y));
#else
    float alpha = 1.0;
    if (misc.w > 0.0) {
        float a = mix(texelFetch(src, ivec2(x1, y1), 0).a,
                      texelFetch(src, ivec2(x2, y1), 0).a, pp.x);
        float b = mix(texelFetch(src, ivec2(x1, y2), 0).a,
                      texelFetch(src, ivec2(x2, y2), 0).a, pp.x);
        alpha = mix(a, b, pp.y);
    }
    out_colour = vec4(min(mx4, max(mn4, acc / max(accw, 1.0 / 65536.0))), alpha);
#endif
}
