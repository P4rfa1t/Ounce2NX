# SPDX-License-Identifier: MIT
"""Writes limitlessNX's network kernels as GLSL templates (weights read from a
"wt" uniform block) and packs each slice's weights, from extract.extract()."""
import struct

GUIDE_SCALE = 1.0

# Batched texture fetches in corr_flow_q/p, corr_mix_dual_q/p and
# corr_mix_mask_q: the same samples, the same float operations in the same
# order, but the fetches are written in groups so uam issues several before
# waiting on one. Off: the kernels as before (pack version a4a32ede...).
BATCH_FETCH = True

CONV_TAPS = [(-1, -1), (-1, 0), (-1, 1), (0, -1), (0, 0), (0, 1), (1, -1), (1, 0), (1, 1)]
ROW_TAPS = [(-1, -1), (0, -1), (1, -1), (-1, 0), (0, 0), (1, 0), (-1, 1), (0, 1), (1, 1)]

# Weight slice instances per mode: name -> module id
QUALITY_INSTANCES = [
    ("alpha0", 365), ("alpha1", 366), ("alpha2", 367), ("alpha3", 368),
    ("beta0", 373), ("beta1", 374), ("beta2", 375), ("beta3", 376), ("beta4", 377),
    ("gamma0", 355), ("gamma1", 357), ("gamma2", 358), ("gamma3", 359), ("gamma4", 360),
    ("delta1", 361), ("delta2", 362), ("delta3", 363), ("delta4", 364),
    ("delta5", 356), ("delta6", 369), ("delta7", 370), ("delta8", 371), ("delta9", 372),
]
PERF_INSTANCES = [
    ("alpha0", 388), ("alpha1", 389), ("alpha2", 390), ("alpha3", 391),
    ("beta0", 396), ("beta1", 397), ("beta2", 398), ("beta3", 399), ("beta4", 400),
    ("gamma0", 378), ("gamma1", 380), ("gamma2", 381), ("gamma3", 382), ("gamma4", 383),
    ("delta1", 384), ("delta2", 385), ("delta3", 386), ("delta4", 387),
    ("delta5", 379), ("delta6", 392), ("delta7", 393), ("delta8", 394), ("delta9", 395),
]

# kernel id per module id
def kernel_for(mid, m):
    if mid in (373, 396):
        return "corr_mix_mask_q" if mid == 373 else "corr_mix_mask_p"
    if mid in (356, 379):
        return "corr_mix_dual_q" if mid == 356 else "corr_mix_dual_p"
    if mid in (355, 378):
        return "corr_flow_q" if mid == 355 else "corr_flow_p"
    if mid in (377, 400):
        return "guide_mips"
    if mid in (360, 364):
        return "flow_update_m4"
    if mid in (383, 387):
        return "flow_update_m2"
    if mid == 372:
        return "flow_residual_m2"
    if mid == 395:
        return "flow_residual_m1"
    if m["kind"].startswith("conv3x3"):
        l = m["layers"][0]
        ch = tuple(im["channels"] for im in l["input_maps"])
        om = l["out_channels"] // 4
        two_x = any(im["coord"] == "uv_2x" for im in l["input_maps"])
        table = {
            ((4,), 1, False): "conv_m1_o1",
            ((4,), 2, True): "conv_m1_o2_2x",
            ((4, 4), 2, False): "conv_m2_o2",
            ((4, 4), 4, True): "conv_m2_o4_2x",
            ((4, 4, 4, 4), 4, False): "conv_m4_o4",
            ((4, 4, 1), 4, False): "conv_m2s1_o4",
            ((4, 4, 1), 2, False): "conv_m2s1_o2",
            ((1,), 2, True): "conv_s1_o2_2x",
            ((1,), 1, True): "conv_s1_o1_2x",
        }
        return table[(ch, om, two_x)]
    raise RuntimeError(f"unhandled module {mid} {m['kind']}")

# ---------------------------------------------------------------------------
# Weight packing (returns list of f32 values, matching GLSL std140 layout)
# ---------------------------------------------------------------------------

def pack_conv(m):
    l = m["layers"][0]
    W = l["weights"]          # [out_ch][in_map][tap][in_ch]
    bias = l["bias"]          # [out_ch]
    in_ch = [im["channels"] for im in l["input_maps"]]
    out_maps = l["out_channels"] // 4
    maps4 = [i for i, c in enumerate(in_ch) if c == 4]
    maps1 = [i for i, c in enumerate(in_ch) if c == 1]
    out = []
    # vec4 bias[out_maps]
    for om in range(out_maps):
        for c in range(4):
            out.append(bias[om * 4 + c])
    # mat4 w4[out_maps][maps4][9]
    for om in range(out_maps):
        for im in maps4:
            for t in range(9):
                for cin in range(4):
                    for o in range(4):
                        out.append(W[om * 4 + o][im][t][cin])
    # vec4 w1[out_maps][maps1][9]
    for om in range(out_maps):
        for im in maps1:
            for t in range(9):
                for o in range(4):
                    out.append(W[om * 4 + o][im][t][0])
    return out

def pack_flow_update(m):
    l = m["layers"][0]
    W = l["weights"]  # [2][inmap][9][4]
    bias = l["bias"]
    nm = len(l["input_maps"])
    out = [bias[0], bias[1], 0.0, 0.0]
    for comp in range(2):
        for im in range(nm):
            for t in range(9):
                for cin in range(4):
                    out.append(W[comp][im][t][cin])
    return out

def pack_flow_residual(m):
    l = m["layers"][0]
    W = l["weights"]  # [4][inmap][9][4]
    bias = l["bias"]
    nm = len(l["input_maps"])
    out = list(bias[:4])
    for im in range(nm):
        for t in range(9):
            for cin in range(4):
                for o in range(4):
                    out.append(W[o][im][t][cin])
    return out

def pack_corr_flow(m):
    maps = m["correlation"]["maps"]
    out = []
    for i, mp in enumerate(maps):
        if i < 2:
            for c in range(4):
                out.append(mp["mean"][c])
            for c in range(4):
                out.append(mp["scale"][c])
            for c in range(4):
                out.append(mp["bias"][c])
        else:
            out.extend([mp["mean"], mp["scale"], mp["bias"], 0.0])
    return out

def pack_corr_mix_dual(m):
    ml = m["mix_layer"]
    sigs = ml["signals"]
    assert len(sigs) == 12
    out_maps = ml["out_channels"] // 4
    out = []
    def norm_table(key):
        vals = []
        for s in sigs:
            v = s[key]
            if isinstance(v, list):
                vals += v[:4]
            else:
                vals += [v, 0.0, 0.0, 0.0]
        return vals
    out += norm_table("mean")
    out += norm_table("scale")
    out += norm_table("bias")
    # vec4 mixBias[out_maps]
    for om in range(out_maps):
        for c in range(4):
            out.append(ml["bias"][om * 4 + c])
    # vec4 mixW[out_maps][36]
    for om in range(out_maps):
        for j in range(36):
            for c in range(4):
                out.append(ml["weights"][om * 4 + c][j])
    return out

def pack_corr_mix_mask(m):
    ml = m["mix_layer"]
    sigs = ml["signals"]
    assert len(sigs) == 6
    out_maps = ml["out_channels"] // 4
    out = []
    def norm_table(key):
        vals = []
        for s in sigs:
            v = s[key]
            if isinstance(v, list):
                vals += v[:4]
            else:
                vals += [v, 0.0, 0.0, 0.0]
        return vals
    out += norm_table("mean")
    out += norm_table("scale")
    out += norm_table("bias")
    for om in range(out_maps):
        for c in range(4):
            out.append(ml["bias"][om * 4 + c])
    for om in range(out_maps):
        for j in range(18):
            for c in range(4):
                out.append(ml["weights"][om * 4 + c][j])
    return out

def pack_guide_mips(m):
    l = m["layers"][0]
    W = l["weights"]  # [2][9][4]
    out = []
    for im in range(2):
        for t in range(9):
            for c in range(4):
                out.append(W[im][t][c])
    out += [l["exp_bias"], 0.0, 0.0, 0.0]
    return out

PACKERS = {
    "conv": pack_conv,
    "flow_update": pack_flow_update,
    "flow_residual": pack_flow_residual,
    "corr_flow": pack_corr_flow,
    "corr_mix_dual": pack_corr_mix_dual,
    "corr_mix_mask": pack_corr_mix_mask,
    "guide_mips": pack_guide_mips,
}

def packer_for_kernel(k):
    if k.startswith("conv_"):
        return "conv"
    if k.startswith("flow_update"):
        return "flow_update"
    if k.startswith("flow_residual"):
        return "flow_residual"
    if k.startswith("corr_flow"):
        return "corr_flow"
    if k.startswith("corr_mix_dual"):
        return "corr_mix_dual"
    if k.startswith("corr_mix_mask"):
        return "corr_mix_mask"
    if k == "guide_mips":
        return "guide_mips"
    raise RuntimeError(k)

# ---------------------------------------------------------------------------
# GLSL emission
# ---------------------------------------------------------------------------

CB_DECL = """layout(std140, binding = 0) uniform CB {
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
"""

def emit_conv(kernel):
    specs = {
        "conv_m1_o1": ([4], 1, False),
        "conv_m1_o2_2x": ([4], 2, True),
        "conv_m2_o2": ([4, 4], 2, False),
        "conv_m2_o4_2x": ([4, 4], 4, True),
        "conv_m4_o4": ([4, 4, 4, 4], 4, False),
        "conv_m2s1_o4": ([4, 4, 1], 4, False),
        "conv_m2s1_o2": ([4, 4, 1], 2, False),
        "conv_s1_o2_2x": ([1], 2, True),
        "conv_s1_o1_2x": ([1], 1, True),
    }
    in_ch, OM, two_x = specs[kernel]
    NM4 = sum(1 for c in in_ch if c == 4)
    NM1 = sum(1 for c in in_ch if c == 1)
    NT = len(in_ch)
    L = []
    L.append("#version 460")
    L.append("// Generic 3x3 convolution kernel (weights in UBO binding 1)")
    L.append("layout(local_size_x = 8, local_size_y = 8) in;")
    L.append("layout(std140, binding = 1) uniform Weights {")
    L.append(f"    vec4 bias[{OM}];")
    if NM4:
        L.append(f"    mat4 w4[{OM}][{NM4}][9];")
    if NM1:
        L.append(f"    vec4 w1[{OM}][{NM1}][9];")
    L.append("} wt;")
    L.append(f"layout(binding = 0) uniform sampler2D src[{NT}];")
    L.append(f"layout(binding = 0, rgba8) uniform writeonly image2D dst[{OM}];")
    L.append("void main() {")
    L.append("    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);")
    L.append("    ivec2 size = ivec2(textureSize(src[0], 0));")
    if two_x:
        L.append("    vec2 uv = (vec2(gid) * 2.0 + 0.5) / vec2(size);")
    else:
        L.append("    vec2 uv = (vec2(gid) + 0.5) / vec2(size);")
    for om in range(OM):
        L.append(f"    vec4 acc{om} = wt.bias[{om}];")
    if NM4:
        for im in range(NM4):
            for idx, (ox, oy) in enumerate(CONV_TAPS):
                L.append(f"    vec4 s{im}_{idx} = textureLodOffset(src[{im}], uv, 0.0, ivec2({ox}, {oy}));")
            for om in range(OM):
                for idx in range(9):
                    L.append(f"    acc{om} += wt.w4[{om}][{im}][{idx}] * s{im}_{idx};")
    if NM1:
        for is_ in range(NM1):
            si = NM4 + is_
            for idx, (ox, oy) in enumerate(CONV_TAPS):
                L.append(f"    float s1_{is_}_{idx} = textureLodOffset(src[{si}], uv, 0.0, ivec2({ox}, {oy})).x;")
            for om in range(OM):
                for idx in range(9):
                    L.append(f"    acc{om} += wt.w1[{om}][{is_}][{idx}] * s1_{is_}_{idx};")
    for om in range(OM):
        L.append(f"    imageStore(dst[{om}], gid, acc{om});")
    L.append("}")
    return "\n".join(L) + "\n"

def emit_flow_update(kernel):
    NM = 4 if kernel == "flow_update_m4" else 2
    L = []
    L.append("#version 460")
    L.append("// Flow residual update: mat4x2 conv + antisymmetric accumulation + guide attenuation")
    L.append("layout(local_size_x = 8, local_size_y = 8) in;")
    L.append("layout(std140, binding = 0) uniform CB {")
    L.append("    uvec2 InputOffset; uint FirstIter; uint FirstIterS;")
    L.append("    uint AdvancedColorKind; uint HdrSupport;")
    L.append("    float ResolutionInvScale; float Timestamp; float UiThreshold;")
    L.append("    uint _pad0; uint _pad1; uint _pad2;")
    L.append("} cb;")
    L.append("layout(std140, binding = 1) uniform Weights {")
    L.append("    vec4 bias;")
    L.append(f"    vec4 wa[{NM}][9];")
    L.append(f"    vec4 wb[{NM}][9];")
    L.append("} wt;")
    L.append(f"layout(binding = 0) uniform sampler2D src[{NM}];")
    L.append(f"layout(binding = {NM}) uniform sampler2D flowTex;")
    L.append(f"layout(binding = {NM + 1}) uniform sampler2D guideTex;")
    L.append("layout(binding = 0, rgba16f) uniform writeonly image2D dst;")
    L.append("void main() {")
    L.append("    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);")
    L.append("    ivec2 isz = ivec2(textureSize(src[0], 0));")
    L.append("    vec2 S = vec2(isz);")
    L.append("    vec2 p = vec2(gid) + 0.5;")
    L.append("    vec2 uv = p / S;")
    L.append("    vec2 d = vec2(0.0);")
    for t, (ox, oy) in enumerate(CONV_TAPS):
        for im in range(NM):
            L.append(f"    vec4 s{im}_{t} = textureLodOffset(src[{im}], uv, 0.0, ivec2({ox}, {oy}));")
        for im in range(NM):
            L.append(f"    d += mat4x2(vec2(wt.wa[{im}][{t}].x, wt.wb[{im}][{t}].x), vec2(wt.wa[{im}][{t}].y, wt.wb[{im}][{t}].y), vec2(wt.wa[{im}][{t}].z, wt.wb[{im}][{t}].z), vec2(wt.wa[{im}][{t}].w, wt.wb[{im}][{t}].w)) * s{im}_{t};")
    L.append("    vec2 F = d + wt.bias.xy;")
    L.append("    vec4 inc = textureLod(flowTex, uv, 0.0) * 2.0;")
    L.append("    vec2 v1 = inc.xy + F;")
    L.append("    vec2 v2 = inc.zw - F;")
    L.append("    float ts = cb.Timestamp;")
    L.append("    vec2 g1uv = (p + (v1 * (2.0 * ts)) * 0.25) / S;")
    L.append("    vec2 g2uv = (p + (v2 * (2.0 * (1.0 - ts))) * 0.25) / S;")
    L.append(f"    v1 *= 1.0 - {GUIDE_SCALE!r} * textureLod(guideTex, g1uv, 0.0).x;")
    L.append(f"    v2 *= 1.0 - {GUIDE_SCALE!r} * textureLod(guideTex, g2uv, 0.0).x;")
    L.append(f"    vec4 outv = vec4(v1.x, v1.y, v2.x, v2.y) * (1.0 - {GUIDE_SCALE!r} * textureLod(guideTex, uv, 0.0).x);")
    L.append("    imageStore(dst, gid, outv);")
    L.append("}")
    return "\n".join(L) + "\n"

def emit_flow_residual(kernel):
    NM = 2 if kernel == "flow_residual_m2" else 1
    L = []
    L.append("#version 460")
    L.append("// Logit residual conv + unconditional accumulation of coarser logits")
    L.append("layout(local_size_x = 8, local_size_y = 8) in;")
    L.append("layout(std140, binding = 1) uniform Weights {")
    L.append("    vec4 bias;")
    L.append(f"    mat4 w[{NM}][9];")
    L.append("} wt;")
    L.append(f"layout(binding = 0) uniform sampler2D src[{NM}];")
    L.append(f"layout(binding = {NM}) uniform sampler2D flowTex;")
    L.append("layout(binding = 0, rgba16f) uniform writeonly image2D dst;")
    L.append("void main() {")
    L.append("    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);")
    L.append("    ivec2 isz = ivec2(textureSize(src[0], 0));")
    L.append("    vec2 uv = (vec2(gid) + 0.5) / vec2(isz);")
    L.append("    vec4 acc = wt.bias;")
    for t, (ox, oy) in enumerate(CONV_TAPS):
        for im in range(NM):
            L.append(f"    vec4 s{im}_{t} = textureLodOffset(src[{im}], uv, 0.0, ivec2({ox}, {oy}));")
        for im in range(NM):
            L.append(f"    acc += wt.w[{im}][{t}] * s{im}_{t};")
    L.append("    acc += textureLod(flowTex, uv, 0.0);")
    L.append("    imageStore(dst, gid, acc);")
    L.append("}")
    return "\n".join(L) + "\n"

def emit_corr_flow(kernel):
    NM = 4 if kernel == "corr_flow_q" else 2
    L = []
    L.append("#version 460")
    L.append("// Warped feature correlation maps with per-channel affine normalization")
    L.append("layout(local_size_x = 8, local_size_y = 8) in;")
    L.append("layout(std140, binding = 0) uniform CB {")
    L.append("    uvec2 InputOffset; uint FirstIter; uint FirstIterS;")
    L.append("    uint AdvancedColorKind; uint HdrSupport;")
    L.append("    float ResolutionInvScale; float Timestamp; float UiThreshold;")
    L.append("    uint _pad0; uint _pad1; uint _pad2;")
    L.append("} cb;")
    L.append("layout(std140, binding = 1) uniform Weights {")
    L.append("    vec4 n1mean; vec4 n1scale; vec4 n1bias;")
    L.append("    vec4 n2mean; vec4 n2scale; vec4 n2bias;")
    L.append("    vec4 n3m;")
    L.append("} wt;")
    L.append(f"layout(binding = 0) uniform sampler2D maps[{2 * NM + 1}];")
    L.append("layout(binding = 0, rgba8) uniform writeonly image2D dst[3];")
    L.append("void main() {")
    L.append("    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);")
    L.append("    ivec2 isz = ivec2(textureSize(maps[0], 0));")
    L.append("    vec2 S = vec2(isz);")
    L.append("    vec2 p = vec2(gid) + 0.5;")
    L.append("    vec2 uv = p / S;")
    L.append(f"    vec4 fl = textureLod(maps[{2 * NM}], uv, 0.0);")
    L.append("    vec2 dA = fl.xy * cb.Timestamp;")
    L.append("    vec2 dB = fl.zw * (1.0 - cb.Timestamp);")
    L.append("    vec2 uvA = (p + dA) / S;")
    L.append("    vec2 uvB = (p + dB) / S;")
    for m in range(NM):
        L.append(f"    vec4 a{m} = textureLod(maps[{m}], uvA, 0.0);")
    if BATCH_FETCH:
        _corr_flow_taps_batched(L, NM)
        L.append("}")
        return "\n".join(L) + "\n"
    cs = []
    for t, (ox, oy) in enumerate(ROW_TAPS):
        terms = []
        for m in range(NM):
            L.append(f"    vec4 b{m}_{t} = textureLodOffset(maps[{NM + m}], uvB, 0.0, ivec2({ox}, {oy}));")
            terms.append(f"dot(a{m}, b{m}_{t})")
        L.append(f"    float c{t} = {' + '.join(terms)};")
        cs.append(f"c{t}")
    L.append(f"    vec4 o1 = (vec4({cs[0]}, {cs[1]}, {cs[2]}, {cs[3]}) - wt.n1mean) * wt.n1scale + wt.n1bias;")
    L.append(f"    vec4 o2 = (vec4({cs[4]}, {cs[5]}, {cs[6]}, {cs[7]}) - wt.n2mean) * wt.n2scale + wt.n2bias;")
    L.append(f"    float o3 = ({cs[8]} - wt.n3m.x) * wt.n3m.y + wt.n3m.z;")
    L.append("    imageStore(dst[0], gid, o1);")
    L.append("    imageStore(dst[1], gid, o2);")
    L.append("    imageStore(dst[2], gid, vec4(o3, 0.0, 0.0, 0.0));")
    L.append("}")
    return "\n".join(L) + "\n"

def _corr_flow_taps_batched(L, NM):
    """corr_flow's taps with each tap's samples fetched two maps at a time.
    Mesa's tree grafting moves a value that is assigned once and used once
    down into its use, which puts every sample right before its dot() and
    makes uam wait on each in turn; dot(a, max(b, b)) uses the sample twice,
    so it stays where it is written. max(b, b) is b and leaves no instruction
    (nv50's AlgebraicOpt drops it, as NIR does on desktop drivers). The sums
    go into vector components (c03.x = ...), which Mesa does not move either,
    in the same left-to-right order as c{t} = dot + dot + ...; o1 and o2 are
    computed as soon as their four sums are in."""
    acc = [f"c03.{c}" for c in "xyzw"] + [f"c47.{c}" for c in "xyzw"] + ["c8v.x"]
    L.append("    vec4 c03;")
    L.append("    vec4 c47;")
    L.append("    vec4 c8v;")
    for t, (ox, oy) in enumerate(ROW_TAPS):
        for m0 in range(0, NM, 2):
            ms = range(m0, min(m0 + 2, NM))
            for m in ms:
                L.append(f"    vec4 b{m}_{t} = textureLodOffset(maps[{NM + m}], uvB, 0.0, ivec2({ox}, {oy}));")
            terms = [f"dot(a{m}, max(b{m}_{t}, b{m}_{t}))" for m in ms]
            e = acc[t] if m0 else terms.pop(0)
            for tm in terms:
                e = f"({e} + {tm})"
            L.append(f"    {acc[t]} = {e};")
        if t == 3:
            L.append("    vec4 o1 = (c03 - wt.n1mean) * wt.n1scale + wt.n1bias;")
        if t == 7:
            L.append("    vec4 o2 = (c47 - wt.n2mean) * wt.n2scale + wt.n2bias;")
    L.append("    float o3 = (c8v.x - wt.n3m.x) * wt.n3m.y + wt.n3m.z;")
    L.append("    imageStore(dst[0], gid, o1);")
    L.append("    imageStore(dst[1], gid, o2);")
    L.append("    imageStore(dst[2], gid, vec4(o3, 0.0, 0.0, 0.0));")


def _signal_slot(t):
    """Signal group and channel of tap t (as the emitters below)."""
    if t < 4:
        return 0, t
    if t < 8:
        return 1, t - 4
    return 2, 0


def _fetch_runs(fetches, consume, L, run=3):
    """Writes the fetches `run` at a time, each run followed by the math its
    samples allow (consume(name) -> lines)."""
    for i in range(0, len(fetches), run):
        chunk = fetches[i:i + run]
        for _, ln in chunk:
            L.append(ln)
        for name, _ in chunk:
            L.extend(consume(name))


def _corr_mix_dual_taps_batched(L, NM, OM):
    """corr_mix_dual's taps with the fetches three at a time across taps, the
    order as before (per tap the b samples, then the a samples). Each sum is
    built term by term in a vector component (corrv{t}.x = ... + dot(...)),
    in its original left-to-right order; a tap's signals and mix fmas follow
    as soon as its last term is in."""
    comps = "xyzw"
    fetches = []
    for t, (ox, oy) in enumerate(ROW_TAPS):
        for kind in ("b", "a"):
            for m in range(NM):
                mp = NM + m if kind == "b" else m
                fetches.append(((kind, t, m), f"    vec4 {kind}{t}_{m} = textureLodOffset(maps[{mp}], uv, 0.0, ivec2({ox}, {oy}));"))
    done = {}

    def consume(name):
        kind, t, m = name
        out = []
        if t not in done:
            out.append(f"    vec4 corrv{t};")
            done[t] = 0
        # cA (Aa, b) in .x, cC (Ac, b) in .z, cB (Bb, a) in .y, cD (Bd, a) in .w
        for c, A in ((("x", "Aa"), ("z", "Ac")) if kind == "b" else (("y", "Bb"), ("w", "Bd"))):
            term = f"dot({A}{m}, {kind}{t}_{m})"
            out.append(f"    corrv{t}.{c} = {term};" if m == 0 else f"    corrv{t}.{c} = corrv{t}.{c} + {term};")
        done[t] += 1
        if done[t] == 2 * NM:
            sg, ch = _signal_slot(t)
            c = comps[ch]
            s = [g * 3 + sg for g in range(4)]
            out.append(f"    vec4 meanv{t} = vec4(wt.sigMean[{s[0]}].{c}, wt.sigMean[{s[1]}].{c}, wt.sigMean[{s[2]}].{c}, wt.sigMean[{s[3]}].{c});")
            out.append(f"    vec4 scalev{t} = vec4(wt.sigScale[{s[0]}].{c}, wt.sigScale[{s[1]}].{c}, wt.sigScale[{s[2]}].{c}, wt.sigScale[{s[3]}].{c});")
            out.append(f"    vec4 biasv{t} = vec4(wt.sigBias[{s[0]}].{c}, wt.sigBias[{s[1]}].{c}, wt.sigBias[{s[2]}].{c}, wt.sigBias[{s[3]}].{c});")
            out.append(f"    vec4 valv{t} = clamp(fma(corrv{t} - meanv{t}, scalev{t}, biasv{t}), 0.0, 1.0);")
            for g in range(4):
                j = g * 9 + t
                for om in range(OM):
                    out.append(f"    acc{om} = fma(wt.mixW[{om}][{j}], vec4(valv{t}.{comps[g]}), acc{om});")
        return out

    _fetch_runs(fetches, consume, L)
    for om in range(OM):
        L.append(f"    imageStore(dst[{om}], gid, acc{om});")


def _corr_mix_mask_taps_batched(L, NM, OM):
    """corr_mix_mask's taps with the fetches three at a time across taps, the
    sums built as in _corr_mix_dual_taps_batched (cA in .x, cB in .y)."""
    comps = "xyzw"
    fetches = []
    for t, (ox, oy) in enumerate(ROW_TAPS):
        for m in range(NM):
            fetches.append(((t, m), f"    vec4 C{t}_{m} = textureLodOffset(maps[{2 * NM + m}], uv, 0.0, ivec2({ox}, {oy}));"))

    def consume(name):
        t, m = name
        out = []
        if m == 0:
            out.append(f"    vec2 corrv{t};")
            out.append(f"    corrv{t}.x = dot(A0, C{t}_0);")
            out.append(f"    corrv{t}.y = dot(B0, C{t}_0);")
        else:
            out.append(f"    corrv{t}.x = corrv{t}.x + dot(A{m}, C{t}_{m});")
            out.append(f"    corrv{t}.y = corrv{t}.y + dot(B{m}, C{t}_{m});")
        if m == NM - 1:
            sg, ch = _signal_slot(t)
            c = comps[ch]
            sa, sb = sg, 3 + sg
            out.append(f"    vec2 meanv{t} = vec2(wt.sigMean[{sa}].{c}, wt.sigMean[{sb}].{c});")
            out.append(f"    vec2 scalev{t} = vec2(wt.sigScale[{sa}].{c}, wt.sigScale[{sb}].{c});")
            out.append(f"    vec2 biasv{t} = vec2(wt.sigBias[{sa}].{c}, wt.sigBias[{sb}].{c});")
            out.append(f"    vec2 valv{t} = clamp(fma(corrv{t} - meanv{t}, scalev{t}, biasv{t}), 0.0, 1.0);")
            for g in range(2):
                j = g * 9 + t
                for om in range(OM):
                    out.append(f"    acc{om} = fma(wt.mixW[{om}][{j}], vec4(valv{t}.{comps[g]}), acc{om});")
        return out

    _fetch_runs(fetches, consume, L)
    for om in range(OM):
        L.append(f"    imageStore(dst[{om}], gid, acc{om});")


def emit_corr_mix_dual(kernel):
    NM = 4 if kernel == "corr_mix_dual_q" else 2
    OM = 2 if NM == 4 else 1
    L = []
    L.append("#version 460")
    L.append("// Dual-flow two-step warped correlation + clamped signals + 1x1 mix")
    L.append("layout(local_size_x = 8, local_size_y = 8) in;")
    L.append("layout(std140, binding = 0) uniform CB {")
    L.append("    uvec2 InputOffset; uint FirstIter; uint FirstIterS;")
    L.append("    uint AdvancedColorKind; uint HdrSupport;")
    L.append("    float ResolutionInvScale; float Timestamp; float UiThreshold;")
    L.append("    uint _pad0; uint _pad1; uint _pad2;")
    L.append("} cb;")
    L.append("layout(std140, binding = 1) uniform Weights {")
    L.append("    vec4 sigMean[12];")
    L.append("    vec4 sigScale[12];")
    L.append("    vec4 sigBias[12];")
    L.append(f"    vec4 mixBias[{OM}];")
    L.append(f"    vec4 mixW[{OM}][36];")
    L.append("} wt;")
    L.append(f"layout(binding = 0) uniform sampler2D maps[{2 * NM + 2}];")
    L.append(f"layout(binding = 0, rgba8) uniform writeonly image2D dst[{OM}];")
    L.append("void main() {")
    L.append("    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);")
    L.append("    ivec2 isz = ivec2(textureSize(maps[0], 0));")
    L.append("    vec2 S = vec2(isz);")
    L.append("    vec2 p = vec2(gid) + 0.5;")
    L.append("    vec2 uv = p / S;")
    L.append("    float ts = cb.Timestamp;")
    L.append("    float t1 = 1.0 - ts;")
    if BATCH_FETCH:
        # Both flow samples first, then the four that depend on them.
        F, F1 = 2 * NM, 2 * NM + 1
        L.append(f"    vec4 f1 = textureLod(maps[{F}], uv, 0.0);")
        L.append(f"    vec4 f2 = textureLod(maps[{F1}], uv, 0.0);")
        L.append(f"    vec4 g_ab = vec4(textureLod(maps[{F}], (p + f1.xy * t1) / S, 0.0).xy, textureLod(maps[{F}], (p + f1.zw * ts) / S, 0.0).zw);")
        L.append(f"    vec4 g_cd = vec4(textureLod(maps[{F1}], (p + f2.xy * t1) / S, 0.0).xy, textureLod(maps[{F1}], (p + f2.zw * ts) / S, 0.0).zw);")
        L.append("    vec2 uv_a = (p + g_ab.xy) / S;")
        L.append("    vec2 uv_b = (p + g_ab.zw) / S;")
        L.append("    vec2 uv_c = (p + g_cd.xy) / S;")
        L.append("    vec2 uv_d = (p + g_cd.zw) / S;")
    else:
        L.append(f"    vec4 f1 = textureLod(maps[{2 * NM}], uv, 0.0);")
        L.append(f"    vec2 uv_a = (p + textureLod(maps[{2 * NM}], (p + f1.xy * t1) / S, 0.0).xy) / S;")
        L.append(f"    vec2 uv_b = (p + textureLod(maps[{2 * NM}], (p + f1.zw * ts) / S, 0.0).zw) / S;")
        L.append(f"    vec4 f2 = textureLod(maps[{2 * NM + 1}], uv, 0.0);")
        L.append(f"    vec2 uv_c = (p + textureLod(maps[{2 * NM + 1}], (p + f2.xy * t1) / S, 0.0).xy) / S;")
        L.append(f"    vec2 uv_d = (p + textureLod(maps[{2 * NM + 1}], (p + f2.zw * ts) / S, 0.0).zw) / S;")
    for m in range(NM):
        L.append(f"    vec4 Aa{m} = textureLod(maps[{m}], uv_a, 0.0);")
        L.append(f"    vec4 Bb{m} = textureLod(maps[{NM + m}], uv_b, 0.0);")
    for m in range(NM):
        L.append(f"    vec4 Ac{m} = textureLod(maps[{m}], uv_c, 0.0);")
        L.append(f"    vec4 Bd{m} = textureLod(maps[{NM + m}], uv_d, 0.0);")
    for om in range(OM):
        L.append(f"    vec4 acc{om} = wt.mixBias[{om}];")
    if BATCH_FETCH:
        _corr_mix_dual_taps_batched(L, NM, OM)
        L.append("}")
        return "\n".join(L) + "\n"
    comps = "xyzw"
    for t, (ox, oy) in enumerate(ROW_TAPS):
        for m in range(NM):
            L.append(f"    vec4 b{t}_{m} = textureLodOffset(maps[{NM + m}], uv, 0.0, ivec2({ox}, {oy}));")
        for m in range(NM):
            L.append(f"    vec4 a{t}_{m} = textureLodOffset(maps[{m}], uv, 0.0, ivec2({ox}, {oy}));")
        L.append(f"    float cA{t} = " + " + ".join(f"dot(Aa{m}, b{t}_{m})" for m in range(NM)) + ";")
        L.append(f"    float cB{t} = " + " + ".join(f"dot(Bb{m}, a{t}_{m})" for m in range(NM)) + ";")
        L.append(f"    float cC{t} = " + " + ".join(f"dot(Ac{m}, b{t}_{m})" for m in range(NM)) + ";")
        L.append(f"    float cD{t} = " + " + ".join(f"dot(Bd{m}, a{t}_{m})" for m in range(NM)) + ";")
        if t < 4:
            sg, ch = 0, t
        elif t < 8:
            sg, ch = 1, t - 4
        else:
            sg, ch = 2, 0
        c = comps[ch]
        s = [g * 3 + sg for g in range(4)]
        L.append(f"    vec4 corrv{t} = vec4(cA{t}, cB{t}, cC{t}, cD{t});")
        L.append(f"    vec4 meanv{t} = vec4(wt.sigMean[{s[0]}].{c}, wt.sigMean[{s[1]}].{c}, wt.sigMean[{s[2]}].{c}, wt.sigMean[{s[3]}].{c});")
        L.append(f"    vec4 scalev{t} = vec4(wt.sigScale[{s[0]}].{c}, wt.sigScale[{s[1]}].{c}, wt.sigScale[{s[2]}].{c}, wt.sigScale[{s[3]}].{c});")
        L.append(f"    vec4 biasv{t} = vec4(wt.sigBias[{s[0]}].{c}, wt.sigBias[{s[1]}].{c}, wt.sigBias[{s[2]}].{c}, wt.sigBias[{s[3]}].{c});")
        L.append(f"    vec4 valv{t} = clamp(fma(corrv{t} - meanv{t}, scalev{t}, biasv{t}), 0.0, 1.0);")
        for g in range(4):
            j = g * 9 + t
            for om in range(OM):
                L.append(f"    acc{om} = fma(wt.mixW[{om}][{j}], vec4(valv{t}.{comps[g]}), acc{om});")
    for om in range(OM):
        L.append(f"    imageStore(dst[{om}], gid, acc{om});")
    L.append("}")
    return "\n".join(L) + "\n"

def emit_corr_mix_mask(kernel):
    NM = 4 if kernel == "corr_mix_mask_q" else 2
    OM = 2
    L = []
    L.append("#version 460")
    L.append("// Guide/mask branch: center feature correlations with 3x3 neighborhood + clamped signals + 1x1 mix")
    L.append("layout(local_size_x = 8, local_size_y = 8) in;")
    L.append("layout(std140, binding = 1) uniform Weights {")
    L.append("    vec4 sigMean[6];")
    L.append("    vec4 sigScale[6];")
    L.append("    vec4 sigBias[6];")
    L.append(f"    vec4 mixBias[{OM}];")
    L.append(f"    vec4 mixW[{OM}][18];")
    L.append("} wt;")
    L.append(f"layout(binding = 0) uniform sampler2D maps[{3 * NM}];")
    L.append(f"layout(binding = 0, rgba8) uniform writeonly image2D dst[{OM}];")
    L.append("void main() {")
    L.append("    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);")
    L.append(f"    ivec2 isz = ivec2(textureSize(maps[{2 * NM}], 0));")
    L.append("    vec2 uv = (vec2(gid) + 0.5) / vec2(isz);")
    for m in range(NM):
        L.append(f"    vec4 A{m} = textureLod(maps[{m}], uv, 0.0);")
        L.append(f"    vec4 B{m} = textureLod(maps[{NM + m}], uv, 0.0);")
    for om in range(OM):
        L.append(f"    vec4 acc{om} = wt.mixBias[{om}];")
    # corr_mix_mask_p is left as it is: batched it needs 51 registers (47
    # now), one occupancy step more, for no fewer waits at runs of 2.
    if BATCH_FETCH and kernel == "corr_mix_mask_q":
        _corr_mix_mask_taps_batched(L, NM, OM)
        L.append("}")
        return "\n".join(L) + "\n"
    comps = "xyzw"
    for t, (ox, oy) in enumerate(ROW_TAPS):
        if t < 4:
            sg, ch = 0, t
        elif t < 8:
            sg, ch = 1, t - 4
        else:
            sg, ch = 2, 0
        for m in range(NM):
            L.append(f"    vec4 C{t}_{m} = textureLodOffset(maps[{2 * NM + m}], uv, 0.0, ivec2({ox}, {oy}));")
        L.append(f"    float cA{t} = " + " + ".join(f"dot(A{m}, C{t}_{m})" for m in range(NM)) + ";")
        L.append(f"    float cB{t} = " + " + ".join(f"dot(B{m}, C{t}_{m})" for m in range(NM)) + ";")
        c = comps[ch]
        sa, sb = sg, 3 + sg
        L.append(f"    vec2 corrv{t} = vec2(cA{t}, cB{t});")
        L.append(f"    vec2 meanv{t} = vec2(wt.sigMean[{sa}].{c}, wt.sigMean[{sb}].{c});")
        L.append(f"    vec2 scalev{t} = vec2(wt.sigScale[{sa}].{c}, wt.sigScale[{sb}].{c});")
        L.append(f"    vec2 biasv{t} = vec2(wt.sigBias[{sa}].{c}, wt.sigBias[{sb}].{c});")
        L.append(f"    vec2 valv{t} = clamp(fma(corrv{t} - meanv{t}, scalev{t}, biasv{t}), 0.0, 1.0);")
        for g in range(2):
            j = g * 9 + t
            for om in range(OM):
                L.append(f"    acc{om} = fma(wt.mixW[{om}][{j}], vec4(valv{t}.{comps[g]}), acc{om});")
    for om in range(OM):
        L.append(f"    imageStore(dst[{om}], gid, acc{om});")
    L.append("}")
    return "\n".join(L) + "\n"

def emit_guide_mips():
    L = []
    L.append("#version 460")
    L.append("// Guide/UI logit, sigmoid threshold, shared-memory 6-level mip chain")
    L.append("layout(local_size_x = 32, local_size_y = 32) in;")
    L.append("layout(std140, binding = 0) uniform CB {")
    L.append("    uvec2 InputOffset; uint FirstIter; uint FirstIterS;")
    L.append("    uint AdvancedColorKind; uint HdrSupport;")
    L.append("    float ResolutionInvScale; float Timestamp; float UiThreshold;")
    L.append("    uint _pad0; uint _pad1; uint _pad2;")
    L.append("} cb;")
    L.append("layout(std140, binding = 1) uniform Weights {")
    L.append("    vec4 gw[2][9];")
    L.append("    vec4 extra;")
    L.append("} wt;")
    L.append("layout(binding = 0) uniform sampler2D src[2];")
    L.append("layout(binding = 0, r8) uniform writeonly image2D outImg[6];")
    L.append("shared float gs[32][32];")
    L.append("void main() {")
    L.append("    uvec2 gid = gl_GlobalInvocationID.xy;")
    L.append("    ivec2 isz = ivec2(textureSize(src[0], 0));")
    L.append("    vec2 uv = (vec2(gid) + 0.5) / vec2(isz);")
    L.append("    float sum = 0.0;")
    for t, (ox, oy) in enumerate(CONV_TAPS):
        L.append(f"    vec4 s0_{t} = textureLodOffset(src[0], uv, 0.0, ivec2({ox}, {oy}));")
        L.append(f"    vec4 s1_{t} = textureLodOffset(src[1], uv, 0.0, ivec2({ox}, {oy}));")
        L.append(f"    sum += dot(wt.gw[0][{t}], s0_{t}) + dot(wt.gw[1][{t}], s1_{t});")
    L.append("    float prob = 1.0 / (1.0 + exp(wt.extra.x - sum));")
    L.append("    float gated = step(cb.UiThreshold, prob) * prob;")
    L.append("    uint lx = gl_LocalInvocationID.x;")
    L.append("    uint ly = gl_LocalInvocationID.y;")
    L.append("    imageStore(outImg[0], ivec2(gid), vec4(gated));")
    L.append("    gs[ly][lx] = gated;")
    L.append("    barrier();")
    stages = [(1, 1, 2), (2, 2, 4), (3, 4, 8), (4, 8, 16), (5, 16, 32)]
    # output mip k = 1..5, step=2^(k-1), divisor=2^k
    L.append("    float val = gated;")
    for out_idx, step, div in stages:
        L.append(f"    if (((lx & {div - 1}u) == 0u) && ((ly & {div - 1}u) == 0u)) {{")
        L.append(f"        val = 0.25 * (gs[ly][lx] + gs[ly][lx + {step}u] + gs[ly + {step}u][lx] + gs[ly + {step}u][lx + {step}u]);")
        L.append(f"        imageStore(outImg[{out_idx}], ivec2(gid / {div}u), vec4(val));")
        if out_idx != 5:
            L.append(f"        gs[ly][lx] = val;")
        L.append("    }")
        L.append("    barrier();")
    L.append("}")
    return "\n".join(L) + "\n"

def emit_kernel(k):
    if k.startswith("conv_"):
        return emit_conv(k)
    if k.startswith("flow_update"):
        return emit_flow_update(k)
    if k.startswith("flow_residual"):
        return emit_flow_residual(k)
    if k.startswith("corr_flow"):
        return emit_corr_flow(k)
    if k.startswith("corr_mix_dual"):
        return emit_corr_mix_dual(k)
    if k.startswith("corr_mix_mask"):
        return emit_corr_mix_mask(k)
    if k == "guide_mips":
        return emit_guide_mips()
    raise RuntimeError(k)

def generate(params):
    """params: extract.extract()'s result. Returns (templates, blobs, manifest):
    templates {kernel: GLSL}, blobs {"quality"|"perf": packed f32 weights} and
    manifest {"modes": {mode: {"slices": {slice: {...}}}}}."""
    manifest = {"modes": {}}
    kernels = set()
    blobs = {}
    for mode, instances in (("quality", QUALITY_INSTANCES), ("perf", PERF_INSTANCES)):
        slices = {}
        offset = 0
        blob = bytearray()
        for name, mid in instances:
            m = params[str(mid)]
            k = kernel_for(mid, m)
            kernels.add(k)
            values = PACKERS[packer_for_kernel(k)](m)
            raw = struct.pack("<%df" % len(values), *values)
            size = len(raw)
            pad = (256 - (size % 256)) % 256
            assert offset % 256 == 0
            slices[name] = {"module": mid, "kernel": k, "offset": offset,
                            "size": size, "floats": len(values)}
            blob += raw + b"\0" * pad
            offset += size + pad
        manifest["modes"][mode] = {"slices": slices, "total_bytes": len(blob)}
        blobs[mode] = bytes(blob)
    templates = {k: emit_kernel(k) for k in sorted(kernels)}
    return templates, blobs, manifest
