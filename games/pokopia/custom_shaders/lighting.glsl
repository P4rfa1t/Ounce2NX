// The game's deferred lighting, written anew for the replacements of its two
// lighting passes (shader_swap in patches/77-lighting.ini): the including
// file has the pass's textures and says what it does differently. The picture
// is the originals'. What this does less of:
// - the two or three rim lights. The originals turn the view direction into
//   two angles (an arc tangent and an arc sine), and the angles back into
//   sines and cosines, once per rim light; here they are the ratios
//   themselves, worked out once. They also work out every rim light for every
//   pixel and multiply it by a factor that is 0 on the side of the light it
//   is not for; here the factor comes first;
// - lights of the pixel's cell that do not reach the pixel: with a strength
//   of 0 they add nothing, and are skipped before their shading.
// Everything else has the originals' constants and order of operations.
//
// OWN_RIMS: the first rim light is the pixel's own (its material's row of
// t_ramp_rows), and so is having a ramp; at a distance the ramp of row 40
// fades in. Without it: rim light 13 and the material's ramp everywhere,
// what glows by itself in four strengths, and two kinds of marked things.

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

// 0: the main light's direction. 1: its colour. 2: ambient. 3: the camera's
// place. 4 to 6: world to camera. 64 rim lights: 7 on, their colours and
// powers; 71 on, the two more that go with each and its kind; 136 on, two
// rows each, their angles; 0x107 on, two rows each, their strengths. 0x187
// to 0x18a: the light cells.
// 0x198 to 0x19b: screen to world. 0x19c to 0x19e: normals to world.
layout (binding = 1, std140) uniform _fp_c3
{
    precise vec4 data[4096];
} fp_c3;
#define C fp_c3.data

// The original's own constants, not read: its table is below.
layout (binding = 2, std140) uniform _fp_c1
{
    precise vec4 data[4096];
} fp_c1;

layout (location = 0) in vec4 in_attr0;

layout (location = 0) out vec4 out_attr0;

#define P precise float

float sat(P x) { return clamp(x, 0.0, 1.0); }
float dot3(P ax, P ay, P az, P bx, P by, P bz) { return fma(az, bz, fma(ax, bx, ay * by)); }
int word(P x) { return floatBitsToInt(x); }

P nx, ny, nz;             // normal
P vx, vy, vz;             // to the camera
P f0r, f0g, f0b;          // reflectance
P a4, a4_1, vis, vis_1;   // roughness terms
P side;                   // how much of a light the reflection keeps
bool wrap;
P ramp_v, open_edge;
P near;                   // 0 far away, 1 close by: rim lights, own ramps
#ifdef OWN_RIMS
bool has_ramp;
P far_ramp_v;
#else
const bool has_ramp = true;
#endif

// How light falls off over a surface that faces it by nl, at u of its ramp.
vec3 ramp_at(P u, P nl)
{
#ifdef OWN_RIMS
    if (!has_ramp)
    {
        return vec3(sat(nl));
    }
    if (near < 1.0)
    {
        precise vec3 far = textureLod(t_ramp, vec2(u, far_ramp_v), 0.0).xyz;
        if (!(near <= 9.99999975E-05))
        {
            precise vec3 own = textureLod(t_ramp, vec2(u, ramp_v), 0.0).xyz;
            far = fma(own - far, vec3(near), far);
        }
        return far;
    }
#endif
    return textureLod(t_ramp, vec2(u, ramp_v), 0.0).xyz;
}

P rim_nx, rim_ny, rim_nz;                      // normal seen from the camera
P rim_ux, rim_uy, rim_uz;                      // the axis of the turn sideways
P rim_sin_side, rim_cos_side, rim_sin_up, rim_cos_up;

void rim_setup()
{
    P a = dot3(vx, vy, vz, C[4].x, C[4].y, C[4].z);
    P c = dot3(vx, vy, vz, C[6].x, C[6].y, C[6].z);
    P b = dot3(vx, vy, vz, C[5].x, C[5].y, C[5].z) * (1.0 / C[0x196].w);
    P flat2 = fma(c, c, a * a);
    P flat_inv = inversesqrt(max(flat2, 1e-20));
    rim_sin_side = -a * flat_inv;
    rim_cos_side = -c * flat_inv;
    rim_sin_up = b;
    rim_cos_up = sqrt(max(fma(-b, b, 1.0), 0.0));
    rim_ux = -(a * b);
    rim_uy = flat2;
    rim_uz = -(c * b);
    P x = dot3(nx, ny, nz, C[4].x, C[4].y, C[4].z);
    P y = dot3(nx, ny, nz, C[5].x, C[5].y, C[5].z);
    P z = dot3(nx, ny, nz, C[6].x, C[6].y, C[6].z);
    P inv = inversesqrt(fma(z, z, fma(x, x, y * y)));
    rim_nx = x * inv;
    rim_ny = y * inv;
    rim_nz = z * inv;
}

// How much rim light i shows on the light's side of it: kind 1 colours the
// surface, kind 2 the lit surface.
float rim_part(int i, int kind, P nl, P lit_1)
{
    if (kind != 1 && kind != 2)
    {
        return 0.0;
    }
    P edge = nl - C[136 + 2 * i].y;
    return sat((kind == 1 ? edge : lit_1 + edge) * C[0x108 + 2 * i].w);
}

// Rim light i's strength: the reflectance of an edge seen from a direction
// that is turned with the view (its own two angles, then the view's).
float rim(int i)
{
    P yaw = C[136 + 2 * i].z;
    P pitch = C[136 + 2 * i].w;
    P index = C[0x107 + 2 * i].w;
    P cp = cos(pitch);
    P dx = sin(yaw) * cp;
    P dy = sin(pitch);
    P dz = cos(yaw) * cp;
    // Turned up or down about k = u x d.
    P kx = fma(rim_uy, dz, -(rim_uz * dy));
    P ky = fma(rim_uz, dx, -(rim_ux * dz));
    P kz = fma(rim_ux, dy, -(rim_uy * dx));
    P m = -(1.0 - rim_cos_up) * fma(dz, kz, fma(dx, kx, dy * ky));
    P wx = fma(rim_sin_up, fma(dy, kz, -(dz * ky)), fma(-dx, rim_cos_up, kx * m));
    P wy = fma(rim_sin_up, fma(dz, kx, -(dx * kz)), fma(-dy, rim_cos_up, ky * m));
    P wz = fma(rim_sin_up, fma(dx, ky, -(dy * kx)), fma(-dz, rim_cos_up, kz * m));
    // Turned sideways about u.
    m = (1.0 - rim_cos_side) * fma(rim_uz, wz, fma(rim_ux, wx, rim_uy * wy));
    P rx = fma(rim_sin_side, fma(rim_uy, wz, -(rim_uz * wy)), fma(wx, rim_cos_side, rim_ux * m));
    P ry = fma(rim_sin_side, fma(rim_uz, wx, -(rim_ux * wz)), fma(wy, rim_cos_side, rim_uy * m));
    P rz = fma(rim_sin_side, fma(rim_ux, wy, -(rim_uy * wx)), fma(wz, rim_cos_side, rim_uz * m));
    P inv = inversesqrt(fma(rz, rz, fma(rx, rx, ry * ry)));
    P facing = dot3(rim_nx, rim_ny, rim_nz, rx * inv, ry * inv, rz * inv);

    P e = exp2(log2(abs(sat(sat(facing - C[0x107 + 2 * i].x) * C[0x108 + 2 * i].x))) * C[7 + i].w);
    P n = max(abs(index), 1.19209299E-05);
    P g2 = fma(e, e, fma(n, n, -1.0));
    P f = 1.0;
    if (g2 > 0.0)
    {
        P g = sqrt(g2);
        P sum = e + g;
        P dif = g - e;
        P q = dif * (1.0 / sum);
        P h = fma(e, sum, -1.0) * (1.0 / fma(e, dif, 1.0));
        f = q * q * 0.5 * fma(h, h, 1.0);
    }
    return near * (!(index >= 0.0) ? 1.0 - f : f) * C[0x107 + 2 * i].y;
}

// The reflection's shape for a light: (V + L) as h, not yet of length 1.
float shape(P hx, P hy, P hz, out P fresnel)
{
    P inv = inversesqrt(fma(hz, hz, fma(hx, hx, hy * hy)));
    hx *= inv;
    hy *= inv;
    hz *= inv;
    P vh = dot3(vx, vy, vz, hx, hy, hz);
    P nh = dot3(nx, ny, nz, hx, hy, hz);
    P f = 1.0 - sat(vh);
    P d = fma(nh * nh, a4_1, 1.0);
    P g = fma(vh, vis_1, vis);
    fresnel = f * (f * f * (f * f));
    return a4 * (1.0 / max(d * d * 4.0, 1.00000001E-10)) * (1.0 / (g * g));
}

P dr, dg, db, sr, sg, sb; // light so far: diffuse, reflected

void add_light(P lx, P ly, P lz, P strength, P r, P g, P b, P occlusion)
{
    P nl = dot3(nx, ny, nz, lx, ly, lz);
    P u = occlusion * C[0x195].x;
    if (wrap)
    {
        u = fma(max(0.0, fma(nl, 0.5, 0.5) - open_edge), C[0x193].z, C[0x195].x);
    }
    precise vec3 ramp = ramp_at(u, nl);
    P scaled = has_ramp ? strength * C[0x195].w : strength;
    r *= scaled;
    g *= scaled;
    b *= scaled;
    P keep = side * sat(nl);
    P f;
    P d = shape(vx + lx, vy + ly, vz + lz, f);
    sr = fma(r * (fma(1.0 - f0r, f, f0r) * d), keep, sr);
    sg = fma(g * (fma(1.0 - f0g, f, f0g) * d), keep, sg);
    sb = fma(b * (fma(1.0 - f0b, f, f0b) * d), keep, sb);
    dr = fma(r, ramp.x, dr);
    dg = fma(g, ramp.y, dg);
    db = fma(b, ramp.z, db);
}

// A light's own shape: a layer of t_shapes, looked up by the angles to the
// light's axis (ax..az) and to its side (bx..bz).
float light_shape(P x, P y, P z, P d2, P ax, P ay, P az, P bx, P by, P bz, P layer)
{
    P inv = inversesqrt(d2);
    x *= inv;
    y *= inv;
    z *= inv;
    P down = dot3(-x, -y, -z, ax, ay, az);
    P turn = dot3(-x, -y, -z, bx, by, bz) * inversesqrt(fma(-down, down, 1.0));
    P v = fma(turn, -0.25, 0.25);
    if (!(fma(-z, fma(bx, ay, -(by * ax)),
              fma(-x, fma(by, az, -(bz * ay)), y * (-fma(bz, ax, -(bx * az))))) >= 0.0))
    {
        v = fma(turn, 0.25, 0.75);
    }
    uint l = clamp(uint(max(roundEven(float(floatBitsToUint(layer))), 0.0)), 0u, 0xFFFFu);
    return textureLod(t_shapes, vec3(fma(down, -0.5, 0.5), v, float(int(l))), 0.0).x;
}

float marked(P x, P y)
{
    return uint(max(trunc(fma(texture(t_normal, vec2(x, y)).z, 255.0, 0.5)), 0.0)) > 9u ? 1.0 : 0.0;
}

void main()
{
    ivec2 at = ivec2(trunc(gl_FragCoord.xy));
    vec4 g_normal = texelFetch(t_normal, at, 0);
    P depth = texelFetch(t_depth, at, 0).x;
    vec4 g_surface = texelFetch(t_surface, ivec3(at, 0), 0);
    vec4 g_colour = texelFetch(t_colour, at, 0);
    vec3 glow = texelFetch(t_glow, ivec3(at, 0), 0).xyz;
    vec3 occ = texelFetch(t_surface, ivec3(at, 3), 0).xyw;
    P w_inv = 1.0 / in_attr0.w;
    vec3 ambient = texture(t_ambient, vec2(fma(in_attr0.x * w_inv, 0.5, 0.5) * C[0x1A2].x,
                                           fma(in_attr0.y * w_inv, -0.5, 0.5) * C[0x1A2].x)).xyz;
    uint pack = uint(max(trunc(g_normal.w * 65535.0), 0.0));
    P row = float(pack >> 8) + 0.5;
    P open = g_colour.w;

    // The normal, from its octahedron.
    P oa = fma(g_normal.x, 2.0, -1.0);
    P ob = fma(g_normal.y, 2.0, -1.0);
    P ra = 1.0 - abs(oa);
    P rb = 1.0 - abs(ob);
    P oz = ra - abs(ob);
    P ox = oa;
    P oy = ob;
    if (!(ra >= abs(ob)))
    {
        ox = oa >= 0.0 ? rb : -rb;
        oy = ob >= 0.0 ? ra : -ra;
    }
    P inv = inversesqrt(fma(oz, oz, fma(ox, ox, oy * oy)));
    ox *= inv;
    oy *= inv;
    oz *= inv;
    nx = fma(oz, C[0x19E].x, fma(ox, C[0x19C].x, oy * C[0x19D].x));
    ny = fma(oz, C[0x19E].y, fma(ox, C[0x19C].y, oy * C[0x19D].y));
    nz = fma(oz, C[0x19E].z, fma(ox, C[0x19C].z, oy * C[0x19D].z));

    // The place, and the direction to the camera.
    P x = in_attr0.x;
    P y = in_attr0.y;
    P rw = 1.0 / (fma(depth, C[0x19A].w, fma(x, C[0x198].w, y * C[0x199].w)) + C[0x19B].w);
    P px = (fma(depth, C[0x19A].x, fma(x, C[0x198].x, y * C[0x199].x)) + C[0x19B].x) * rw;
    P py = (fma(depth, C[0x19A].y, fma(x, C[0x198].y, y * C[0x199].y)) + C[0x19B].y) * rw;
    P pz = (fma(depth, C[0x19A].z, fma(x, C[0x198].z, y * C[0x199].z)) + C[0x19B].z) * rw;
    vx = C[3].x - px;
    vy = C[3].y - py;
    vz = C[3].z - pz;
    inv = inversesqrt(fma(vz, vz, fma(vx, vx, vy * vy)));
    vx *= inv;
    vy *= inv;
    vz *= inv;

    uint row_word = floatBitsToUint(texelFetch(t_ramp_rows, int(trunc(row))).x);
#ifdef OWN_RIMS
    int slot = min(int(row_word >> 8) & 255, 63);
    has_ramp = (int(row_word >> 16) & 255) != 0;
#else
    const int slot = 13;
#endif

    // Light added at the edges.
    P er = 0.0;
    P eg = 0.0;
    P eb = 0.0;
    int first = word(C[71 + slot].z);
    for (int k = 0; k < 2; k++)
    {
        int i = k == 0 ? slot : first;
        if (i > -1 && word(C[71 + i].x) == 2 && word(C[71 + i].y) == 0)
        {
            inv = inversesqrt(fma(vz, vz, fma(vx, vx, vy * vy)));
            P e = exp2(log2(abs(1.0 - sat(dot3(nx, ny, nz, vx * inv, vy * inv, vz * inv)))) * C[7 + i].w);
            er = fma(e, C[7 + i].x, er);
            eg = fma(e, C[7 + i].y, eg);
            eb = fma(e, C[7 + i].z, eb);
        }
    }

    uint id = uint(max(trunc(fma(g_normal.z, 255.0, 0.100000001)), 0.0));
    uint kind = id - ((id * 205u) >> 11) * 10u;
    P sun_shadow = fma(max(occ.z, float(pack & 255u) * 0.00392156886) - occ.z, C[0x18C].z, occ.z);
    P lit = sun_shadow;
#ifndef OWN_RIMS
    lit = kind == 3u ? 1.0 : lit;
#endif
    P lit_1 = lit - 1.0;
    P nl = fma(-nz, C[0].z, fma(-ny, C[0].y, -(nx * C[0].x)));

    // The rim lights: the pixel's (or the material's) and the two that go
    // with it.
    near = 1.0;
    if (!(depth >= 0.00150000001))
    {
        near = !(depth <= 0.00100000005) ? fma(depth, 1999.99988, -2.0) : 0.0;
    }
    int second = word(C[71 + slot].x);
    int third = word(C[71 + slot].y);
    int second_kind = second > 0 ? word(C[71 + second].z) : 0;
    int third_kind = third > 0 ? word(C[71 + third].z) : 0;
#ifdef OWN_RIMS
    if (slot == 0)
    {
        first = 0;
        second_kind = 0;
        third_kind = 0;
    }
#endif
    P part1 = rim_part(slot, first, nl, lit_1);
    P part2 = rim_part(second, second_kind, nl, lit_1);
    P part3 = rim_part(third, third_kind, nl, lit_1);
    if (!(near < 9.99999975E-05) && (part1 > 0.0 || part2 > 0.0 || part3 > 0.0))
    {
        rim_setup();
        if (part1 > 0.0)
        {
            part1 *= rim(slot);
        }
        if (part2 > 0.0)
        {
            part2 *= rim(second);
        }
        if (part3 > 0.0)
        {
            part3 *= rim(third);
        }
    }
    else
    {
        part1 = 0.0;
        part2 = 0.0;
        part3 = 0.0;
    }

    P cr = g_colour.x;
    P cg = g_colour.y;
    P cb = g_colour.z;
    if (first == 1)
    {
        cr = sat(fma(part1, C[7 + slot].x, cr));
        cg = sat(fma(part1, C[7 + slot].y, cg));
        cb = sat(fma(part1, C[7 + slot].z, cb));
    }
    if (second_kind == 1)
    {
        cr = sat(fma(part2, C[7 + second].x, cr));
        cg = sat(fma(part2, C[7 + second].y, cg));
        cb = sat(fma(part2, C[7 + second].z, cb));
    }
    if (third_kind == 1)
    {
        cr = sat(fma(part3, C[7 + third].x, cr));
        cg = sat(fma(part3, C[7 + third].y, cg));
        cb = sat(fma(part3, C[7 + third].z, cb));
    }

    // Reflectance and roughness, changed where it is wet.
    P sx = fma(x, C[0x1A0].x, C[0x1A0].z);
    P sy = fma(y, C[0x1A0].y, C[0x1A0].w);
    vec2 mask = texture(t_mask, vec2(sx, sy)).xy;
    P rough = g_surface.w * 2.0;
    f0r = g_surface.x;
    f0g = g_surface.y;
    f0b = g_surface.z;
    bool wet = 0.0 < C[0x1A1].w;
    if (wet)
    {
        P up = ny * inversesqrt(fma(nz, nz, fma(nx, nx, ny * ny)));
        P much = (!(up < 0.949999988) ? mask.x : 1.0) * C[0x1A1].w * (open * open);
        P more = sat(C[0x1A1].w * 1.25 * rough);
        P little = much * 0.0500000007;
        f0r = fma(little, more, f0r);
        f0g = fma(little, more, f0g);
        f0b = fma(much * 0.100000001, more, f0b);
        rough = fma(much, -0.449999988, 1.0) * rough;
    }

    // What glows by itself.
    P gr = glow.x;
    P gg = glow.y;
    P gb = glow.z;
#ifndef OWN_RIMS
    if (kind < 4u)
    {
        P scale = kind == 0u ? 1.0 : kind == 1u ? 150.0 : kind == 2u ? 15.0 : 675.0;
        gr *= scale;
        gg *= scale;
        gb *= scale;
        if (kind == 3u)
        {
            gr *= C[0x1A2].y;
            gg *= C[0x1A2].y;
            gb *= C[0x1A2].y;
        }
    }
#endif

    // The main light.
    wrap = !(open < C[0x194].w);
    open_edge = sat(1.0 - C[0x195].z);
    P u;
    if (wrap)
    {
        u = fma(max(0.0, fma(nl, 0.5, 0.5) - C[0x193].x), C[0x193].z, C[0x195].x);
    }
    else
    {
        u = min(fma(lit, C[0x194].y, open), 1.0) * C[0x195].x;
    }
    P ramp_rows = 1.0 / float(word(C[0x192].y));
    ramp_v = (float(int(row_word >> 16) & 255) - 0.5) * ramp_rows;
#ifdef OWN_RIMS
    if (near < 1.0)
    {
        far_ramp_v = (float(int(floatBitsToUint(texelFetch(t_ramp_rows, 40).x) >> 16) & 255) - 0.5) * ramp_rows;
    }
#endif
    precise vec3 ramp = ramp_at(u, nl);

    P a2 = rough * rough * (rough * rough);
    a4 = a2 * a2;
    a4_1 = a4 - 1.0;
    vis = a2 * 0.5;
    vis_1 = 1.0 - vis;
    P nv = dot3(vx, vy, vz, nx, ny, nz);
    P around = open + sat(nv);
    P closed = sat(open + fma(around, around, -1.0));
    P in_ramp = has_ramp ? C[0x194].z : 1.0;
    P k1 = C[0x18C].x * in_ramp;
    P k2 = C[0x18C].y * in_ramp;
    P keep_open = fma(open, k1, 1.0 - k1);
    side = fma(closed, k2, 1.0 - k2);
    P main_lit = has_ramp ? fma(lit_1, C[0x194].x, 1.0) : sun_shadow;
    P f;
    P d = shape(vx - C[0].x, vy - C[0].y, vz - C[0].z, f);
    P keep = main_lit * (side * sat(nl));
    sr = fma(1.0 - f0r, f, f0r) * d * C[1].x * keep;
    sg = fma(1.0 - f0g, f, f0g) * d * C[1].y * keep;
    sb = fma(1.0 - f0b, f, f0b) * d * C[1].z * keep;
    dr = main_lit * (ramp.x * C[1].x);
    dg = main_lit * (ramp.y * C[1].y);
    db = main_lit * (ramp.z * C[1].z);

    // The lights of the pixel's cell: points, then spots.
    if (mask.y > 0.0)
    {
        P far = fma(depth, C[0x189].x, C[0x189].y);
        uint slice = uint(max(trunc(max(0.0, fma(log2(far), C[0x189].z, C[0x189].w))), 0.0));
        if (slice < 16u)
        {
            int cell = (int(uint(max(trunc(gl_FragCoord.x * 0.015625), 0.0))) + int(slice) * word(C[0x188].x) +
                        int(uint(max(trunc(gl_FragCoord.y * 0.015625), 0.0))) * word(C[0x187].x)) << 1;
            uint counts = floatBitsToUint(texelFetch(t_cells, cell + 1).x);
            int next = word(texelFetch(t_cells, cell).x);
            P t = sat((-(1.0 / far) - C[0x18A].y) * (1.0 / (C[0x18A].x - C[0x18A].y)));
            P fade = fma(t, -2.0, 3.0) * (t * t);
            int stop = next + int(counts >> 16);
            for (; next < stop; next++)
            {
                int l = word(texelFetch(t_cells, next).x);
                vec4 place = texelFetch(t_point_places, l);
                l *= 3;
                vec3 to = vec3(place.x - px, place.y - py, place.z - pz);
                P d2 = fma(to.z, to.z, fma(to.x, to.x, to.y * to.y));
                P e2 = d2 + 6.10351635E-05;
                int type = word(texelFetch(t_point_kinds, l).x);
                P strength;
                if (type == 3)
                {
                    P reach = place.w * place.w;
                    P end = sat(fma(-e2, 1.0 / reach, 1.0));
                    if (!(end > 0.0))
                    {
                        continue;
                    }
                    vec3 b = texelFetch(t_points, l + 1).xyz;
                    vec3 a = texelFetch(t_points, l + 2).xyz;
                    strength = reach * light_shape(to.x, to.y, to.z, d2, a.x, a.y, a.z, b.x, b.y, b.z,
                                                   texelFetch(t_point_kinds, l + 2).x) * (1.0 / e2) * end;
                }
                else
                {
                    vec3 b = texelFetch(t_points, l + 1).xyz;
                    strength = type == 2 ? min(b.y * exp2(b.x * e2 * -1.44269502), 1.0)
                                         : 1.0 / fma(b.z, e2, fma(b.y, e2 * inversesqrt(e2), b.x));
                }
                strength = fade * strength;
                if (strength != 0.0)
                {
                    vec3 colour = texelFetch(t_points, l).xyz;
                    inv = inversesqrt(e2);
                    add_light(to.x * inv, to.y * inv, to.z * inv, strength, colour.x, colour.y, colour.z, open);
                }
            }
            stop = next + int(counts & 0xFFFFu);
            for (; next < stop; next++)
            {
                int l = word(texelFetch(t_cells, next).x);
                int s = l * 5;
                l *= 3;
                vec3 place = texelFetch(t_spots, s).xyz;
                vec3 a = texelFetch(t_spots, s + 1).xyz;
                vec3 cone = texelFetch(t_spots, s + 4).xyz;
                vec3 to = vec3(place.x - px, place.y - py, place.z - pz);
                P d2 = fma(to.z, to.z, fma(to.x, to.x, to.y * to.y));
                P e2 = d2 + 6.10351635E-05;
                inv = inversesqrt(e2);
                P lx = to.x * inv;
                P ly = to.y * inv;
                P lz = to.z * inv;
                P inside = sat(fma(cone.z, dot3(a.x, a.y, a.z, lx, ly, lz), cone.y));
                if (!(inside > 0.0))
                {
                    continue;
                }
                int type = word(texelFetch(t_spot_kinds, l).x);
                P strength;
                if (type == 3)
                {
                    P end = sat(fma(-e2, 1.0 / cone.x, 1.0));
                    if (!(end > 0.0))
                    {
                        continue;
                    }
                    vec3 b = texelFetch(t_spots, s + 3).xyz;
                    strength = cone.x * light_shape(to.x, to.y, to.z, d2, a.x, a.y, a.z, b.x, b.y, b.z,
                                                    texelFetch(t_spot_kinds, l + 2).x) * (1.0 / e2) * end;
                }
                else
                {
                    vec3 b = texelFetch(t_spots, s + 3).xyz;
                    strength = type == 2 ? min(b.y * exp2(b.x * e2 * -1.44269502), 1.0)
                                         : 1.0 / fma(b.z, e2, fma(b.y, e2 * inversesqrt(e2), b.x));
                }
                strength = fade * (inside * strength);
                if (strength != 0.0)
                {
                    vec3 colour = texelFetch(t_spots, s + 2).xyz;
                    add_light(lx, ly, lz, strength, colour.x, colour.y, colour.z, open);
                }
            }
        }
    }

    // The sky's light, from all around and mirrored.
    P back = dot3(nx, ny, nz, -vx, -vy, -vz);
    back = back + back;
    P mx = fma(nx, -back, -vx);
    P my = fma(ny, -back, -vy);
    P mz = fma(nz, -back, -vz);
    P sky = 1.0;
    P mirror = 1.0;
    if (0.0 != C[0x191].x)
    {
        P s = main_lit - 1.0;
        sky = fma(s, min((max(0.0, -ny) + max(0.0, nl)) * C[0x191].x, 1.0), 1.0);
        mirror = fma(s, min((max(0.0, -my) +
                             max(0.0, fma(mz, -C[0].z, fma(mx, -C[0].x, my * (-C[0].y))))) * C[0x191].x, 1.0), 1.0);
    }
    vec3 all_round = textureLod(t_sky, vec3(nx, ny, nz), 6.0).xyz;
    vec3 mirrored = textureLod(t_sky, vec3(mx, my, mz), rough * rough * 6.0).xyz;
    vec2 lut = texture(t_reflection, vec2(nv, rough * 0.5)).xy;
    P o1 = fma(open, C[0x190].w, 1.0 - C[0x190].w);
    P o2 = fma(open, C[0x18F].w, 1.0 - C[0x18F].w);
    P mirror_open = fma(fma(o1, fma(closed, 1.0 - o1, o1), -1.0), in_ramp, 1.0) * (1.0 - occ.x);
    P shade = occ.y;
#ifdef OWN_RIMS
    shade = sat(shade + (1.0 - texture(t_shade, vec2(sx, sy)).w));
#endif
    P shut = sat(fma(1.0 - min(min(keep_open, 1.0), fma(o2 - 1.0, in_ramp, 1.0) * (1.0 - shade)),
                     C[0x18D].w, -C[0x18E].x)) *
             (1.0 / max(C[0x18E].y - C[0x18E].x, 0.001192));

    P r = fma(ambient.x + dr + er + fma(all_round.x * sky, C[0x18F].x, C[2].x),
              (1.0 - f0r) * fma(shut, C[0x18D].x - cr, cr), gr);
    P g = fma(ambient.y + dg + eg + fma(all_round.y * sky, C[0x18F].y, C[2].y),
              (1.0 - f0g) * fma(shut, C[0x18D].y - cg, cg), gg);
    P b = fma(ambient.z + db + eb + fma(all_round.z * sky, C[0x18F].z, C[2].z),
              (1.0 - f0b) * fma(shut, C[0x18D].z - cb, cb), gb);
    if (first == 2 && has_ramp)
    {
        r = fma(part1, C[7 + slot].x, r * (1.0 - part1));
        g = fma(part1, C[7 + slot].y, g * (1.0 - part1));
        b = fma(part1, C[7 + slot].z, b * (1.0 - part1));
    }
    if (second_kind == 2 && has_ramp)
    {
        r = fma(part2, C[7 + second].x, (1.0 - part2) * r);
        g = fma(part2, C[7 + second].y, (1.0 - part2) * g);
        b = fma(part2, C[7 + second].z, (1.0 - part2) * b);
    }
    if (third_kind == 2 && has_ramp)
    {
        r = fma(part3, C[7 + third].x, (1.0 - part3) * r);
        g = fma(part3, C[7 + third].y, (1.0 - part3) * g);
        b = fma(part3, C[7 + third].z, (1.0 - part3) * b);
    }
    r = fma(mirrored.x * mirror * C[0x190].x * fma(lut.x, f0r, lut.y), mirror_open, sr) + r;
    g = fma(mirrored.y * mirror * C[0x190].y * fma(lut.x, f0g, lut.y), mirror_open, sg) + g;
    b = fma(mirrored.z * mirror * C[0x190].z * fma(lut.x, f0b, lut.y), mirror_open, sb) + b;

    if (id > 9u)
    {
        // Marked things: a checkered pattern in the world, an outline.
        P x0 = sx - 0.00124999997;
        P x1 = sx + 0.00124999997;
        P y0 = sy - 0.00222222228;
        P y1 = sy + 0.00222222228;
        P much = fma(marked(x0, y0) + marked(sx, y0) + marked(x1, y0) + marked(x0, sy) + marked(x1, sy) +
                     marked(x0, y1) + marked(sx, y1) + marked(x1, y1), -0.075000003, 0.600000024);
        if (!(much < 0.00100000005))
        {
            uint square = uint(max(trunc(fma(px, 0.25, 30000.0)), 0.0)) ^
                          uint(max(trunc(fma(pz, 0.25, 30000.0)), 0.0)) ^
                          uint(max(trunc(fma(py, 0.25, 250.0)), 0.0));
            much = (square & 1u) != 0u ? much : 0.0;
#ifdef OWN_RIMS
            much = !(much < 0.0199999996) ? much : 0.0199999996;
#endif
        }
        else
        {
            much = 0.00999999978;
        }
        r = fma(C[0x1A1].x - r, much, r);
        g = fma(C[0x1A1].y - g, much, g);
        b = fma(C[0x1A1].z - b, much, b);
    }
#ifndef OWN_RIMS
    else if (kind == 4u)
    {
        P grey = fma(b, 0.00376200001, fma(r, 0.00986699946, g * 0.019371001));
        r = grey * 90.0;
        g = grey * 17.3999996;
        b = grey * 18.0;
    }
#endif

    if (wet)
    {
        P top = max(max(g, b), r);
        P k = C[0x1A1].w * 0.600000024;
        P top_inv = 1.0 / top;
        if (r < top)
        {
            P q = fma(top_inv, -r, 1.0);
            r = fma(-k, q * q, 1.0) * r;
        }
        if (g < top)
        {
            P q = fma(-g, top_inv, 1.0);
            g = fma(q * q, -k, 1.0) * g;
        }
        if (b < top)
        {
            P q = fma(-b, top_inv, 1.0);
            b = fma(q * q, -k, 1.0) * b;
        }
    }
    out_attr0 = vec4(r, g, b, 1.0);
}
