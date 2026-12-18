"""Build private GLSL replacements from the profile's translated shader dump.

Shbuild runs this after translation. For manual use, run
python3 -I -B prepare_shaders.py PATH/TO/build/glsl [--out DIR].
The translator's temporary numbers are specific to these inputs. Reject a
different translation before writing anything. Keep generated GLSL local.
Compile the generated stock-key fragment sources with o2n-uam -s frag.
Set O2N_UAM_MAXREG to 40 for b379732fd2d58b51 and 48 for e8c6740ddc1bbd9e.
Compile 56298d779c82cf9f uncapped. These caps apply to the rewritten sources.
Use the resulting DKSH modules as stock-key overrides in shaders.fix.pack.
"""

import argparse
import gzip
import hashlib
from pathlib import Path
import re


PROFILE = Path(__file__).resolve().parent
# Source key and SHA-256 prefix of the decompressed translation.
GBUFFER = {
    "cfab9b4d4164ed12": ("9564f6626f6a2bc5", (63, 64, 65)),
    "bac3a5c69efb397c": ("704888277e6e166f", (31, 32, 33)),
    "4667d1ae128f4173": ("3cfcbca49efab97b", (35, 36, 37)),
    "c8e34c6099b71072": ("686079b6cbf6bfe4", (43, 44, 45)),
    "6125d3ebdbf8ca8b": ("a7105559fbe30d78", (56, 57, 58)),
    "4f9a3232e4e9a83c": ("6a6efc5bf010b6dc", (37, 38, 39)),
    "205fa2418b443bb4": ("085b8c525560ba27", (64, 65, 66)),
    "81ed74584d939b60": ("bcf9b5cf56cbedc0", (32, 33, 34)),
    "c87d5ab8a0f2ae0b": ("00b03e500ab4a90b", (37, 38, 39)),
    "37c155eb6ca935c9": ("649155c62220cb20", (30, 31, 32)),
}
FORWARD = {
    "57293ab4de10f6a9": "720a88beb743f3a2",
    "d6b987ec001943e0": "1afc7e1dd63a8a11",
    "4d34eaf797fbaa40": "a7edfa12c1ba8b38",
    "a84dfa51840e36a2": "9c75a47857209cd3",
    "5743b0078253f3ed": "b7d789a6fa7bb6d0",
}
ULTRA_FORWARD = {
    "4ec5340bf6475aa3": "430fd41aab4695fc",
    "b5e78c44aefa26bc": "678c85b326e6df4a",
    "ca7d120d3d11bacc": "ecdebfd645d4ebbc",
    "e6e1eac0e6e196fb": "d61a6205e671e34e",
    "0596a4eec56156bf": "bc7489445fa51775",
    "1ae0f907dbcbb074": "52047a5b216a74df",
    "41038ea4412f7874": "d84efdbdc992aa20",
    "520058c892824bfe": "9706b0cf22c00af1",
    "57c57b3bcfb86dc6": "3c6dd1927691a4b6",
    "5a58439ca7b47135": "632fd01885cb73ac",
    "6fda10a420a7d387": "70bab615579c5b8a",
    "d5437dda17e458c8": "c160a6a596f7c00e",
    "e11d687b5044e60a": "13fa7d6af967c688",
    "f1e07186714124c0": "612fbbf777281990",
    "fbd426582a7325d6": "4b000e63e3fcc731",
}
THREE_MRT = {
    "7710736df3c818ae": "ec7792db4a46e627",
    "7301444e097ecb43": "b80e23a761b7d01f",
    "fb29ebca76e7d905": "5600984cdf262372",
    "e496014da6497fad": "9f19eb31e3105346",
    "8eeb9185e1ab1c3d": "968a47ae7b139e4a",
    "26c052f6c13954c6": "107d8682cc1a4ba0",
    "627575edc3053dea": "08fd6277f81850a8",
    "92930bf0c7b1e435": "d428744610bf4a13",
    "f987d7c120c7cab5": "79f964862da555f4",
    "fcff55dc68ca74ce": "6a80f69fb5ec9384",
}
DEFERRED = "88d7f48d93663021"
TEMPORAL = "a962521ff114dbd7"


# Approved input translations for the offline expansion, grouped by transform.
EXTRA_DEFERRED = {
    "02b3b55f6d9e741d": "1b8d432ea6a70bab",
    "0c9e789a31b5806d": "e1be6fc3b19b6066",
    "0d8d04152be13d23": "ebaae7564f49c0fd",
    "1cf7314948c01920": "01e2f6ae2ce955bd",
    "1eb211a364c3cb36": "da167d552569d6cd",
    "3612630a4b8c8340": "d61551cdb6c358c6",
    "3cedf437611e5166": "f38913b886fe333b",
    "449b25bb9b00124a": "c034484148ef0fd9",
    "483e0c58e2da6484": "3cc703086d07e3cf",
    "4de012592b396928": "a2299daf3d63bc3b",
    "5223fb843ffc10f6": "7c80299bd3c64440",
    "5d2e3e3ccfabc61b": "b9afc5f8134d4624",
    "752aa77310a55d24": "06c7b3bfe6b1b25a",
    "7b5d430024781f8b": "344dce59008333da",
    "8e8b24cd2c3adc36": "c8487ace33c336d0",
    "91f03b4327cd56e9": "26bd047faa10e42a",
    "92be47cdff27073d": "4b4bc973b459368d",
    "aeece719945fa076": "a7bc1669d34d7633",
    "dabffe664b0422b2": "3fabf7b12f0d8a94",
    "ddc25bcb67fbe487": "cbc81474521c170a",
    "e3969752136117b4": "4185b716b5dde93c",
    "f531eeb22a10de0c": "5ef85ed2e455da66",
    "fb8341f479d09c0a": "6e4e4d962b2e2dc0",
}
EXTRA_FORWARD = {
    "05aee3738d12f9a6": "3b034f6f51e582e5",
    "0ec8a0fa5e184525": "799573019f63ddfe",
    "121ce9f3bf808680": "48cce31b55c5cded",
    "1e9532f71674cc6f": "0becc51fd258ad88",
    "21b8e88a14f3cddd": "bc80ff52063f0654",
    "24699b66de138d7d": "feec51a97758b952",
    "2be9b9ae18c61df3": "aacc00acdf7c18fa",
    "2c199db912000007": "f3d94d0e257ef8e7",
    "2da2960aa8af49a5": "81a1bb9e0fca333c",
    "30bb9ff1239165c3": "2d51bf146bea519b",
    "448eb75023bcdd64": "34878530b012fc1e",
    "52e82d702676a142": "c32db45e1d407ea3",
    "64b2e105893f7957": "73d62221963cbf1d",
    "67b0c9f35cc41cef": "9bfefff8a1e633a8",
    "6f81a3c385b06385": "ea19f4257bba3f2d",
    "72daafc48311f12e": "591ab6530c72a2af",
    "78407ac43f84f138": "fb8f19be6be0eec7",
    "79c48e9271e0d021": "9cf3a65724bb30db",
    "7e652bbcf81700c5": "865c67be21cf4614",
    "7fa48d78680a43df": "dba087c6d23a2a07",
    "8869d05d79897d9b": "ebdad61e7f741c5e",
    "89e147e3d5c1c7b6": "c414acfeba1c462f",
    "8ada3de5228949d5": "0bbee7492611264b",
    "8b75b73df44e43ab": "3e4aa6a34a7578d3",
    "91cfdc8ca04ef7a6": "7079f903c7b9c1fc",
    "938f32241e72ff47": "22f2c770a32d2c75",
    "9910617e18de306c": "2dd61b24ada0f2f0",
    "996c04eebfc2b76d": "cdf935f4cd297472",
    "999561bfaa6fb7a9": "2e717e8c337fd414",
    "9d2140939b90f96c": "29d0c007919f9a36",
    "9d2b8bfb5e508dea": "700d941b95a1e09d",
    "a308a42aefb1f89a": "33cc46da0b6cf536",
    "aa26247dcf763fa1": "dd38216c6f48be46",
    "b09de2867532bb4c": "f5f5c3b07ccdc6d3",
    "bba93839bca5544e": "5c89262706998473",
    "bd87892a84b93a85": "10d6e2fbe40abd68",
    "c681b47869222f43": "9c68823c77604dce",
    "c695d8b6435d5e8f": "74b424cd6a3e3f1b",
    "c94416280842b49d": "6022e7e6fd4ad128",
    "c953d0fdf174c780": "f75435200006017a",
    "d65c7ba41be4484e": "7bc64b76236a8caa",
    "d6d03328e7bf4099": "17665e2ee0837281",
    "d9add3f9997d9133": "1d4d5bf6f629b155",
    "db904c5028896338": "56868e7d8e889207",
    "e24582bb52a83e04": "458a61c819ce055a",
    "e4428231ce43e616": "63e6221c85e356b4",
    "ebfea7314ef872c8": "1e3634a791019ca4",
    "edb80487bd3ffafc": "61365ad2702a313e",
    "ee8dbf76da432296": "a0fd963c64a149ab",
    "f0b62b263d02fc24": "492131d052e7b467",
    "f67768000f2763b2": "e16a4333c554bfc6",
    "f68b999ed97265f5": "b2d9646eecd78b1d",
}
EXTRA_THREE_MRT = {
    "10f9da812b46b192": "4a7963f2f59fbaa2",
    "21d81e8364887eab": "0472dda5693fa9c8",
    "8d5ae7dde91e8ef1": "366bc691e1b1b5cd",
    "a61f7fb79108e0f5": "7a68cf049725e682",
    "a659d64c3f806c82": "f2b9e1ff5d8a128e",
    "d553fb5218b7ef65": "21bcf9a97cc45a93",
}
EXTRA_GBUFFER = {
    "2e75e61bd7b85342": "4b1eed31596d4527",
    "31716a816784c897": "e64d2cfb86e012ca",
    "89613ae44dd8047a": "a58a3ad3990e63c0",
    "da789f64a650a111": "da7e996495e8c7e5",
}


def digest(text):
    return hashlib.sha256(text.encode()).hexdigest()[:16]


def source(folder, key, expected):
    path = folder / (key + ".glsl.gz")
    if not path.is_file():
        print(f"prepare_shaders: skipping missing {path.name}")
        return None
    with gzip.open(path, "rt", encoding="utf-8") as f:
        text = f.read()
    if digest(text) != expected:
        raise ValueError(f"Unexpected GLSL translation for {key}")
    return text


def geometric_normal(text, components, sign=""):
    # Octahedral packing divides by the L1 norm, so no length correction
    # is needed. Leave cutouts, layer weights, material flags and motion alone.
    for index, axis in zip(components, "xyz"):
        text, count = re.subn(rf"^    temp_{index} = .*;$",
                              f"    temp_{index} = {sign}in_attr1.{axis};", text, flags=re.M)
        if count != 1:
            raise ValueError("Unexpected normal packing")
    return text


def lighting(text, ultra, *, keep_probes=False, forward_probes=False, indent="    "):
    # Use the existing empty-list branches, including their accumulator
    # initialization. Keep global environment, directional light and emission.
    lines = text.splitlines()
    loops = [i for i, line in enumerate(lines) if line.rstrip() == indent + "    do"]
    if len(loops) != 2:
        raise ValueError("Expected probe and light lists")
    if keep_probes:
        # Deferred uses the second list for diffuse and specular IBL.
        loops.pop()
    elif forward_probes:
        # These forward shaders evaluate both probe maps in the first list.
        loops.pop(0)
        end = lines.index("    }", loops[0])
        if any("samplerCube" in line for line in lines[loops[0]:end]):
            raise ValueError("Unexpected probe in local light loop")
    for i in reversed(loops):
        start = max(j for j in range(i) if lines[j].startswith(indent + "if ("))
        end = lines.index(indent + "}", i)
        if lines[end + 1] != indent + "else":
            raise ValueError("Missing empty-list path")
        if ultra or any("samplerCube" in line for line in lines[i:end]):
            del lines[start:end + 2]
    return "\n".join(lines)


def shadow_bias(text, handle):
    # Match perf2's depth and normal bias when reducing the shadow map.
    text = re.sub(r"fp_c5\.data\[23\]\.\w", r"(\g<0> * shadowScale)", text)
    text = re.sub(r"fp_c5\.data\[22\]\.\w", r"(\g<0> * shadowScale - extraBias)", text)
    return text.replace("void main()\n{", """void main()
{
    int width = textureSize(sampler2D(uvec2(floatBitsToUint(%s), 0u)), 0).x;
    float shadowScale = width >= 64 ? clamp(1536.0 / float(width), 1.0, 6.0) : 1.0;
    float extraBias = (shadowScale - 1.0) * 0.0004;""" % handle)


def forward(text):
    # Four directional clusters and one character shadow. Share a single
    # center lookup across the five comparisons in each cluster.
    offset = r"fma\(temp_\d+, fp_c(?:5|16)\.data\[(?:21|4)\]\.\w, (temp_\d+)\)"
    pattern = rf"(temp_\d+) = (texture\(sampler2D\(.*?\), )vec2\({offset}, {offset}\)\).x;"
    centers = {}

    def sample(match):
        name, sampler, x, y = match.groups()
        key = sampler, x, y
        if key in centers:
            return f"{name} = {centers[key]};"
        centers[key] = name
        return f"{name} = {sampler}vec2({x}, {y})).x;"

    text, count = re.subn(pattern, sample, text)
    if count != 25 or len(centers) != 5:
        raise ValueError("Unexpected forward PCF layout")
    lines = text.splitlines()
    for index, name in reversed(list(enumerate(centers.values()))):
        start = next(i for i, line in enumerate(lines) if f"{name} = texture(" in line)
        indent = " " * (len(lines[start]) - len(lines[start].lstrip()))
        stop = lines.index(indent[4:] + "}", start)
        ref = next(i for i in range(start, stop) if " = clamp(" in lines[i])
        branch = next(i for i in range(ref, stop) if lines[i].strip().startswith("if ("))
        # Preserve unrelated assignments before the first conditional.
        if index == 4:
            stop -= 1  # Keep character shadow strength.
        target = lines[stop - (2 if index == 3 else 1)].split()[0]
        threshold = lines[ref].split()[0]
        result = "1.0 : 0.0" if index == 4 else "5 : 0"
        lines[branch:stop] = [f"{indent}{target} = {name} >= {threshold} ? {result};"]
    text = "\n".join(lines)
    return shadow_bias(text, "fp_c6.data[1].x")


def three_mrt(text):
    # These shaders inline the Poisson rotation. Each cascade's first
    # offset has both base coordinates. Reuse its center for all five
    # comparisons, keeping the original reference and visibility math.
    centers = {}
    offset = r"fma\(fma\([^)]+\), temp_\d+, (temp_\d+)\)"
    pattern = (r"(temp_\d+) = (texture\(sampler2D\(uvec2\(floatBitsToUint\("
               r"fp_c6\.data\[[12]\]\.[xz]\), 0u\)\), )vec2\((.*)\)\)\.x;")

    def sample(match):
        name, sampler, coords = match.groups()
        if sampler in centers:
            return f"{name} = {centers[sampler]};"
        x, y = re.fullmatch(f"{offset}, {offset}", coords).groups()
        centers[sampler] = name
        return f"{name} = {sampler}vec2({x}, {y})).x;"

    text, count = re.subn(pattern, sample, text)
    if count != 20 or len(centers) != 4:
        raise ValueError("Unexpected three-target shadow layout")
    return shadow_bias(text, "fp_c6.data[1].x")


def collapse_cascades(text):
    # Remove dead translator copies before identifying the shared result.
    # Five tests of the same depth give either zero or five passing taps.
    lines = clean(text).splitlines()
    targets = set()
    starts = [i for i, line in enumerate(lines)
              if re.search(r"= texture\(sampler2D.*fp_c6.data\[[12]\]\.[xz]", line)]
    if len(starts) != 4:
        raise ValueError("Expected four cascades")
    for index, start in reversed(list(enumerate(starts))):
        name = lines[start].split()[0]
        indent = " " * (len(lines[start]) - len(lines[start].lstrip()))
        stop = lines.index(indent[4:] + "}", start)
        ref = start + 5
        if stop - start != (25 if index == 3 else 27) or " = clamp(" not in lines[ref]:
            raise ValueError("Unexpected shadow comparisons")
        target = lines[stop - (2 if index == 3 else 1)].split()[0]
        targets.add(target)
        depth = lines[ref].split()[0]
        if (not all(line.endswith(f" = {name};") for line in lines[start + 1:ref])
                or sum(f" >= {depth}" in line for line in lines[ref + 1:stop]) != 5):
            raise ValueError("Expected five identical depth tests")
        lines[ref + 1:stop] = [f"{indent}{target} = {name} >= {depth} ? 5 : 0;"]
    if len(targets) != 1:
        raise ValueError("Expected one cascade visibility result")
    return "\n".join(lines)


def ultra_forward(text):
    # Keep local probes and character lighting modes. Drop only the light list.
    text = lighting(text, True, forward_probes=True)
    mode = "floatBitsToInt(fp_c6.data[19].w)"
    if mode not in text:
        raise ValueError("Missing forward lighting selector")
    return text


def ao_off(text):
    # Keep the interleaved depth fetch and image coordinates intact.
    # Only R is visibility. G is depth for the subsequent filter.
    end = text.index("\n", text.index("    temp_9 = textureLod(sampler2DArray"))
    store = text[text.index("    imageStore("):]
    return text[:end] + "\n" + store.replace("vec4(temp_104,", "vec4(1.0,")


def temporal_off(text):
    # The current plane is a scalar. Keep the original center UV offset,
    # sampler binding and replication into all four channels (including W).
    return text[:text.index("void main()")] + """void main()
{
    precise vec2 uv = in_attr0.xy + fp_c5.data[1].xy;
    out_attr0 = vec4(texture(fp_t_tcb_8, uv).x);
}
"""


def schedule_forward(text, first, last, gap):
    # Sink independent definitions toward their first use inside a single
    # straight-line block. Leave a measured gap for latency hiding. These
    # blocks contain only pure expressions and read-only texture accesses.
    lines = text.splitlines()
    begin = next(i for i, line in enumerate(lines) if line.startswith(f"    temp_{first} = "))
    end = 1 + next(i for i, line in enumerate(lines) if line.startswith(f"    temp_{last} = "))
    block = lines[begin:end]
    names = [line.split()[0] for line in block]
    if not block or len(set(names)) != len(block) or not all(
            re.fullmatch(r"    temp_\d+ = .*;", line) for line in block):
        raise ValueError("Unexpected forward lighting block")
    for i in reversed(range(len(block))):
        name = block[i].split()[0]
        reads = set(re.findall(r"temp_\d+", block[i].split(" = ")[1]))
        if reads.intersection(names[i + 1:]):
            raise ValueError("Forward block reads a later destination")
        use = re.compile(rf"\b{name}\b")
        j = next((n for n in range(i + 1, len(block)) if use.search(block[n])), len(block))
        if j > i + gap + 1:
            block.insert(j - gap - 1, block.pop(i))
    lines[begin:end] = block
    return "\n".join(lines) + "\n"


def early_rim(text, before, first, last):
    # Evaluate both rim factors before the probe results become live.
    # Trace the single-assignment dependencies back to the material inputs.
    lines = text.splitlines()
    pos = next(i for i, line in enumerate(lines) if line.startswith(f"    temp_{before} ="))
    needed = {last - 1, last}
    moved = []
    for i in reversed(range(pos, len(lines))):
        match = re.fullmatch(r"    temp_(\d+) = (.*);", lines[i])
        if match and int(match[1]) in needed:
            needed.remove(int(match[1]))
            needed.update(int(n) for n in re.findall(r"temp_(\d+)", match[2])
                          if int(n) >= first)
            moved.append(lines.pop(i))
    if needed or not moved[-1].startswith(f"    temp_{first} ="):
        raise ValueError("Unexpected rim lighting dependencies")
    lines[pos:pos] = reversed(moved)
    return "\n".join(lines) + "\n"


def schedule_deferred(text):
    # Both the entry test and the back edge require a nonzero mask.
    # Visit its lowest set bit and clear only that bit, including bit 31.
    # Keep the exact order of the six log-space accumulations.
    start = text.index("            temp_1537 =")
    end = text.index("            temp_1542 =", start)
    text = text[:start] + "            temp_1538 = findLSB(uint(temp_1529));\n" + text[end:]
    text = re.sub(r"            temp_1558 = .*;",
                  "            temp_1558 = int(uint(temp_1529) & (uint(temp_1529) - 1u));", text)
    start = text.index("        if (!temp_1541)")
    end = text.index("    }\n    else\n    {\n        temp_1589", start)
    text = text[:start] + """        temp_1589 = temp_1565;
        temp_1590 = temp_1581;
        temp_1591 = temp_1584;
""" + text[end:]

    # Default to the reflection vector. Box projection overwrites all
    # three coordinates together. Neither path needs the shifted bit.
    start = text.index("            temp_1560 =")
    end = text.index("                temp_1568 =", start)
    text = text[:start] + """            temp_1565 = temp_1559 + temp_1530;
            temp_1562 = temp_1514;
            temp_1566 = temp_1515;
            temp_1567 = temp_1516;
            if (temp_1548)
            {
""" + text[end:]

    def move(first, stop, before):
        nonlocal text
        start = text.index(f"    temp_{first} =")
        end = text.index(f"    temp_{stop} =", start)
        block = text[start:end]
        text = text[:start] + text[end:]
        pos = text.index(f"    temp_{before} =")
        text = text[:pos] + block + text[pos:]

    # Consume probe results in the global fallback immediately. Finish
    # shadow visibility before the BRDF, then fetch emission near its use.
    move(1600, 1628, 675)
    move(760, 761, 726)
    move(772, 773, 726)
    move(40, 41, 1628)
    move(711, 712, 1628)
    move(762, 766, 1628)
    return text


def deferred_shadows(lines, clusters, visibility):
    for first, ref, end, x, y in reversed(clusters):
        start = next(i for i, line in enumerate(lines) if f"temp_{first} = texture(" in line)
        depth = next(i for i, line in enumerate(lines) if f"temp_{ref} = clamp(" in line)
        lookup = lines[start].split(", vec2(")[0] + f", vec2(temp_{x}, temp_{y})).x;"
        indent = " " * (len(lookup) - len(lookup.lstrip()))
        compare = f"{indent}temp_{visibility} = temp_{first} >= temp_{ref} ? 1.0 : 0.0;"
        lines[start:end] = [lookup, lines[depth], compare]
    text = shadow_bias("\n".join(lines), "fp_c7.data[3].z")
    return lighting(text, True, keep_probes=True)


def deferred_four_cascades(text):
    # Three 25-tap clusters and one 5-tap cluster. The selected visibility
    # is the only value carried past the blend once local lights are off.
    # Leave the original probe mask, box projection and IBL order intact.
    clusters = [
        (196, 222, 2280, 193, 195), (296, 322, 2493, 293, 295),
        (386, 412, 2696, 383, 385), (476, 481, 2744, 475, 473),
    ]
    lines = text.splitlines()
    lines[2747:2898] = ["    temp_571 = temp_279;"]
    return deferred_shadows(lines, clusters, 279)


def deferred(text):
    # (first sample, reference, last accumulation line, center x/y).
    # Keep cascade selection. Use only the selected map in transition bands.
    clusters = [
        (213, 240, 2381, 207, 209), (326, 354, 2613, 320, 321),
        (422, 450, 2832, 416, 417), (514, 519, 2880, 511, 513),
        (540, 546, 2937, 538, 539),
    ]
    lines = text.splitlines()
    # Bypass the second cluster and its rotation state. temp_304 already
    # holds the selected cascade's visibility in [0, 1].
    lines[2950:3165] = ["    temp_672 = temp_304;"]
    text = deferred_shadows(lines, clusters, 304)
    # Evaluate probes just after roughness squared is available. Otherwise
    # the directional BRDF stays live across the loop and raises GPR usage.
    start = text.index("    temp_1511 =")
    end = text.index("    temp_1600 =", start)
    before = text.index("    temp_675 =")
    text = text[:before] + text[start:end] + text[before:start] + text[end:]
    return schedule_deferred(clean(text))


def clean(text):
    # Drop only unused temporary assignments without side effects,
    # unused translated temporaries, including orphaned PCF offsets.
    lines = [line.rstrip() for line in text.splitlines()]
    temp = re.compile(r"\btemp_\d+\b")
    assignment = re.compile(r"^ *(temp_\d+) = ")
    declaration = re.compile(r"^ *(?:precise )?\w+ (temp_\d+);$")
    while True:
        used = set()
        for line in lines:
            if not declaration.match(line):
                used.update(temp.findall(assignment.sub("", line)))
        keep = []
        for line in lines:
            match = assignment.match(line) or declaration.match(line)
            if not match or match[1] in used:
                keep.append(line)
        if len(keep) == len(lines):
            return "\n".join(keep).rstrip() + "\n"
        lines = keep


def diffuse_ibl(text, samples):
    # Scale the azimuth across a full turn. Reversing consecutive indices
    # covers the whole radial distribution even with 64 samples. Keep the
    # stock mip footprint so changing quality only changes quadrature.
    angle = "0.0490873754" if samples == 128 else "0.0981747508"
    start = text.index("    temp_20 = 0;")
    direction = text[text.index("        temp_34 ="):text.index("        temp_49 =")]
    return text[:start] + f"""    precise vec3 total = vec3(0.0);
    for (uint i = 0u; i < {samples}u; ++i)
    {{
        temp_29 = float(i) * {angle} * 0.159154937;
        temp_33 = fma(float(bitfieldReverse(i)), -2.32830644E-10, 1.0);
{direction}        if (temp_48)
        {{
            precise float scale = 1.0 / max(abs(temp_44), max(abs(temp_43), abs(temp_42)));
            precise vec3 coord = vec3(temp_43, temp_42, -temp_44) * scale;
            precise float area = (1.0 / (cp_c3.data[1].w * cp_c3.data[1].w)) * 2.09439468;
            precise float pdf = fma(temp_47, 40.7436752, 9.99999975E-05);
            precise float lod = fma(log2(1.0 / (pdf * area)), 0.5, 1.0);
            total = textureLod(cp_t_tcb_8, coord, lod).xyz + total;
        }}
    }}
    imageStore(cp_i_tcb_48_rgba8, ivec2(temp_0, temp_1), vec4(total * (1.0 / {samples}.0), 0.0));
}}
"""


def specular_ibl(text):
    # Replace the five mask/shift swaps with the equivalent Maxwell BREV.
    return (text[:text.index("temp_31 =")] +
            "temp_35 = float(bitfieldReverse(uint(temp_26))) * 2.32830644E-10;\n            " +
            text[text.index("temp_36 ="):])


def post_mask_loop(text):
    # Both loops visit the lowest set bit first. The inner loop also
    # carries the isolated bit, so keep that value where the shader uses it.
    text, removed = re.subn(r"^ +temp_(?:74|108|109|130|142|143) = .*;\n", "", text, flags=re.M)
    if removed != 6:
        raise ValueError("Unexpected post-processing bitmask loop")
    for dst, expr in (
        (75, "findLSB(uint(temp_57))"), (131, "findLSB(uint(temp_114))"),
        (110, "int(uint(temp_57) & (uint(temp_57) - 1u))"),
        (145, "int(uint(temp_113) & (uint(temp_113) - 1u))"),
        (144, "int(1u << uint(temp_131))"),
    ):
        text, count = re.subn(rf"(^ +temp_{dst} = ).*;$", rf"\g<1>{expr};", text, flags=re.M)
        if count != 1:
            raise ValueError("Unexpected post-processing bitmask loop")
    return text


def post_neighbor_minimum(text):
    # Preserve the original min operands and compare the resulting minimum
    # against each candidate. This keeps the last candidate on equal or
    # unordered comparisons and keeps each ladder's sentinel index.
    for first, candidates, outputs, sentinel in (
        (31, (16, 18, 20, 22, 5, 24, 26, 28, 30), (40,), "4"),
        (96, (89, 91, 93, 95), (100, 101), "4"),
        (136, (129, 131, 133, 135), (140,), "temp_101"),
        (178, (163, 165, 167, 169, 5, 171, 173, 175, 177), (187,), "temp_157"),
    ):
        following = len(candidates) + len(outputs) - 1
        ladder = re.search(rf"(?m)^( +)temp_{first} = min\([^\n]*\n"
                           rf"(?: +temp_\d+ = [^\n]*\n){{{following}}}", text)
        if ladder is None:
            raise ValueError("Unexpected post-processing minimum ladder")
        indent = ladder[1]
        minima = ladder[0].splitlines()[:len(candidates)]
        index = f"temp_{outputs[0]}"
        lines = [minima[0], f"{indent}{index} = temp_{first} < temp_{candidates[0]} ? {sentinel} : 0;"]
        for i, (candidate, minimum) in enumerate(zip(candidates[1:], minima[1:]), 1):
            dest = f"temp_{outputs[-1]}" if i == len(candidates) - 1 else index
            lines.extend((minimum, f"{indent}{dest} = temp_{first + i} < temp_{candidate} ? {index} : {i};"))
        text = text[:ladder.start()] + "\n".join(lines) + "\n" + text[ladder.end():]
    return text


def post_accumulator_inputs(text):
    # The sampled components already carry the same per-lane fallback when
    # the predicate is false. Reuse them for the accumulator in tap order.
    for predicate, staged, sampled, accum in (
        (94, 102, 123, 163), (95, 106, 133, 167), (96, 110, 142, 171), (127, 114, 151, 175),
    ):
        for channel in range(4):
            src = f"temp_{sampled + channel}"
            via = f"temp_{staged + channel}"
            dst = f"temp_{accum + channel}"
            text, count = re.subn(rf"(?m)^( +)if \(!temp_{predicate}\)\n\1\{{\n +{via} = {src};\n"
                                  rf"\1\}}\n\1{dst} = {via};$", rf"\g<1>{dst} = {src};", text)
            if count != 1:
                raise ValueError("Unexpected post-processing accumulator input")
    return text


def stock_overrides(folder):
    for key, expected, transform in (
        ("b379732fd2d58b51", "91bb130598b42f7d", post_mask_loop),
        ("56298d779c82cf9f", "3609e598f6c3834d", post_neighbor_minimum),
        ("e8c6740ddc1bbd9e", "be7cc71045bcfa17", post_accumulator_inputs),
    ):
        text = source(folder, key, expected)
        if text is not None:
            yield key, transform(text)


def centered_deferred(text):
    # Keep the cascade selector, transition blend and probe loop. Replace
    # each integer tap count before its original normalization. Some maps
    # have 25 taps throughout, others switch to five for distant cascades.
    lines = text.splitlines()
    taps = {}
    pattern = re.compile(r" = texture\(sampler2D\(uvec2\(floatBitsToUint\("
                         r"fp_c7\.data\[(3\]\.z|[45]\]\.[xz])\), 0u\)\), vec2\(")
    for i, line in enumerate(lines):
        match = pattern.search(line)
        if match:
            taps.setdefault(match[1], []).append(i)
    if list(taps) not in (["3].z", "4].x", "4].z", "5].x"],
                          ["3].z", "4].x", "4].z", "5].x", "5].z"]):
        raise ValueError("Unexpected cascade handles")
    clusters = []
    for indices in taps.values():
        # A second group of five belongs to the transition band.
        if len(indices) in (10, 30):
            clusters.append(indices[-5:])
            indices = indices[:-5]
        if len(indices) not in (5, 25):
            raise ValueError("Unexpected deferred tap count")
        clusters.append(indices)
    for group in sorted(clusters, reverse=True):
        start = group[0]
        # The translator sometimes hoists one axis. Require an intact
        # two-axis offset elsewhere in the same cluster.
        centers = set()
        for i in group:
            coords = lines[i].split(", vec2(")[1]
            pair = re.findall(r", temp_\d+, (temp_\d+)\)(?=, fma\(|\)\)\.x;)", coords)
            if len(pair) == 2:
                centers.add(tuple(pair))
        if len(centers) != 1:
            raise ValueError("Ambiguous cascade center")
        x, y = centers.pop()
        sample = lines[start].split()[0]
        lines[start] = lines[start].split(", vec2(")[0] + f", vec2({x}, {y})).x;"
        ref = next(i for i in range(group[-1] + 1, group[-1] + 6)
                   if " = clamp(" in lines[i])
        depth = lines[ref].split()[0]
        branch = next(i for i in range(ref, ref + 32) if lines[i].strip().startswith("if ("))
        tests = [i for i in range(ref, ref + 210) if f" >= {depth})" in lines[i]]
        if len(tests) != len(group) - 1 or f" >= {depth};" not in lines[ref + 1]:
            raise ValueError("Unexpected cascade depth comparisons")
        last = tests[-1]
        extra = int(lines[last - 1].endswith(" = undef;"))
        target = lines[last - 1 - extra].split()[0]
        if not lines[last - 1 - extra].endswith(" + 1;") or lines[last + 2].split()[0] != target:
            raise ValueError("Unexpected final tap accumulator")
        indent = lines[start][:len(lines[start]) - len(lines[start].lstrip())]
        end = last + 4 + extra
        if lines[end - 1].strip() != "}" or (extra and lines[last - 1] != lines[last + 3][4:]):
            raise ValueError("Unexpected cascade merge")
        lines[branch:end] = lines[last - extra:last] + [
            f"{indent}{target} = {sample} >= {depth} ? {len(group)} : 0;"
        ]
        for i in group[1:]:
            lines[i] = lines[i].split(" = ")[0] + f" = {sample};"
    text = shadow_bias("\n".join(lines), "fp_c7.data[3].z")
    return lighting(text, True, keep_probes=True, indent="        " if "        do" not in lines else "    ")


def normal_variant(text):
    # Match XYZ in the denominator of the octahedral projection.
    matches = re.findall(r"1\.0 / \(abs\(temp_(\d+)\) \+ \(abs\(temp_(\d+)\) \+ abs\(temp_(\d+)\)\)\)", text)
    if "out vec4 out_attr4;" not in text or len(matches) != 1 or "gl_FrontFacing" in text:
        raise ValueError("Unexpected octahedral projection")
    z, x, y = matches[0]
    if not all(re.search(rf"^    temp_{v} = (?:fma\(|temp_\d+ \* temp_\d+;)", text, re.M)
               for v in (x, y, z)):
        raise ValueError("Expected tangent basis")
    return geometric_normal(text, (x, y, z))


def extra_variants(folder):
    for table, transform, option in (
        (EXTRA_DEFERRED, centered_deferred, "spcf:ultra"),
        (EXTRA_FORWARD, lambda t: ultra_forward(forward(t)), "spcf:ultra"),
        (EXTRA_THREE_MRT, lambda t: collapse_cascades(ultra_forward(three_mrt(t))), "spcf:ultra"),
        (EXTRA_GBUFFER, normal_variant, "gbuf:fast"),
    ):
        for key, expected in table.items():
            text = source(folder, key, expected)
            if text is None:
                continue
            result = clean(transform(text))
            outputs = r"out_attr\d+(?:\.\w+)? ="
            if sorted(re.findall(outputs, text)) != sorted(re.findall(outputs, result)):
                raise ValueError(f"Changed output writes for {key}")
            yield option, key, result


def variants(folder):
    yield from extra_variants(folder)
    diffuse = "c683452aca957fc6"
    specular = "8f207704e19fce85"
    diffuse_text = source(folder, diffuse, "f53748e3b6d22b10")
    specular_text = source(folder, specular, "70b1fa0201c88fd3")
    for option, samples in (("ibl:full", 128), ("ibl:fast", 64)):
        if diffuse_text is not None:
            yield option, diffuse, diffuse_ibl(diffuse_text, samples)
        if specular_text is not None:
            yield option, specular, specular_ibl(specular_text)
    for key, (expected, components) in GBUFFER.items():
        # Two-sided cutouts flip the normal on the back face.
        sign = "temp_20 * " if key == "4f9a3232e4e9a83c" else ""
        text = source(folder, key, expected)
        if text is not None:
            if key == "cfab9b4d4164ed12":
                # Both octahedral fold signs are overwritten before use on
                # negative Z. Drop their dead tangent-space dependencies.
                text = text.replace("temp_73 = temp_54;", "temp_73 = 0.0;")
                text = text.replace("temp_74 = temp_61;", "temp_74 = 0.0;")
            yield "gbuf:fast", key, geometric_normal(text, components, sign)
    # Like 5a58439ca7b47135, all four centered presets share the same
    # forward taps. Only Ultra drops the probe and local light loops.
    key = "d3ed7186284839cb"
    text = source(folder, key, "09723651653b3838")
    if text is not None:
        text = forward(text)
        for preset in ("fast", "sharp", "perf", "perf2"):
            yield "spcf:" + preset, key, text
        yield "spcf:ultra", key, ultra_forward(text)
    for key, expected in FORWARD.items():
        text = source(folder, key, expected)
        if text is None:
            continue
        text = forward(text)
        if key != "5743b0078253f3ed":  # Already mapped in perf2.
            yield "spcf:perf2", key, lighting(text, False)
        text = ultra_forward(text)
        if key == "57293ab4de10f6a9":
            text = schedule_forward(clean(text), 349, 552, 6)
        elif key == "5743b0078253f3ed":
            text = schedule_forward(clean(text), 360, 565, 8)
        elif key == "4d34eaf797fbaa40":
            text = early_rim(clean(text), 400, 1312, 1397)
        elif key == "a84dfa51840e36a2":
            text = early_rim(clean(text), 340, 1255, 1358)
            text = schedule_forward(text, 1255, 1358, 0)
        yield "spcf:ultra", key, text
    for key, expected in ULTRA_FORWARD.items():
        text = source(folder, key, expected)
        if text is None:
            continue
        if key in ("4ec5340bf6475aa3", "f1e07186714124c0"):
            # Inline the hoisted X offset of the fifth character tap.
            text = text.replace("vec2(temp_333, fma(temp_255,",
                                "vec2(fma(temp_251, fp_c16.data[4].x, temp_331), fma(temp_255,")
        elif key == "e11d687b5044e60a":
            # This translation hoists Y instead of X.
            text = text.replace("temp_333), temp_337)).x;",
                                "temp_333), fma(temp_257, fp_c16.data[4].x, temp_334))).x;")
        yield "spcf:ultra", key, ultra_forward(forward(text))
    for key, expected in THREE_MRT.items():
        text = source(folder, key, expected)
        if text is None:
            continue
        text = collapse_cascades(ultra_forward(three_mrt(text)))
        if key == "e496014da6497fad":
            text = schedule_forward(clean(text), 107, 64, 0)
        yield "spcf:ultra", key, text
    for key, expected, shadow in (
        ("ad9be1ba9046ebf7", "33f2082f0b60ad68", forward),
        ("c461c40d210cca38", "1dfd3e0f23162185", three_mrt),
    ):
        text = source(folder, key, expected)
        if text is None:
            continue
        text = lighting(shadow(text), True, forward_probes=True)
        if shadow is forward:
            # Skip the mode 1 point light only. Keep modes 3/4 intact.
            text = text.replace("floatBitsToInt(fp_c6.data[19].w) != 1", "true")
        else:
            text = collapse_cascades(text)
        if text.count("samplerCube") != 5:
            raise ValueError("Missing forward environment or probe lookup")
        yield "spcf:ultra", key, text
    for option, key, expected, transform in (
        ("temporal:off", TEMPORAL, "f1fedb0fd2e15baf", temporal_off),
        ("ao:off", "b6726be4afc44691", "f5559948917c5d2f", ao_off),
        ("spcf:ultra", "8ccdb928dc490123", "d9b80918cffe6b3c", deferred_four_cascades),
        ("spcf:ultra", DEFERRED, "86977950d47bc601", deferred),
    ):
        text = source(folder, key, expected)
        if text is not None:
            yield option, key, transform(text)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("glsl", type=Path)
    parser.add_argument("--out", type=Path, default=PROFILE / "custom_shaders")
    parser.add_argument("--delta-only", action="store_true",
                        help="Generate only the offline expansion and print original/target TSV")
    args = parser.parse_args()
    out = args.out
    # A source change also requires updating the replacement keys in the
    # profile and reviewing any register caps before rebuilding the pack.
    rules = []
    for patch in (PROFILE / "patches").glob("*.ini"):
        for line in patch.read_text(encoding="utf-8").splitlines():
            if line.startswith("shader_swap = "):
                rules.append(tuple(line.split()[2:5]))
    if len(rules) >= 384:  # O2N_SHADER_SWAP_MAX, leave room for local rules.
        raise ValueError("Shader swap table has no headroom")
    perf2 = {key for option, key, _ in rules if option == "@spcf:perf2"}
    ultra = {key for option, key, _ in rules if option == "@spcf:ultra"}
    if perf2 - ultra:
        raise ValueError(f"Missing spcf:ultra swaps for {sorted(perf2 - ultra)}")
    replacements = {}
    generate = extra_variants if args.delta_only else variants
    pairs = []
    for option, key, text in generate(args.glsl):
        if not args.delta_only:
            text = clean(text)
        dest = digest(text)
        if ("@" + option, key, dest) not in rules:
            raise ValueError(f"Missing swap for {option} {key} {dest}")
        replacements[dest] = text
        if args.delta_only:
            pairs.append((key, dest))
    if args.delta_only:
        expected = len(EXTRA_DEFERRED) + len(EXTRA_FORWARD) + len(EXTRA_THREE_MRT) + len(EXTRA_GBUFFER)
        if len(pairs) != expected:
            raise ValueError("Incomplete shader delta")
    else:
        replacements.update(stock_overrides(args.glsl))
    out.mkdir(parents=True, exist_ok=True)
    for dest, text in replacements.items():
        (out / (dest + ".glsl")).write_bytes(text.encode())
    if args.delta_only:
        for key, dest in pairs:
            print(key, dest, sep="\t")
    else:
        print(f"Prepared {len(replacements)} local shaders")


if __name__ == "__main__":
    main()
