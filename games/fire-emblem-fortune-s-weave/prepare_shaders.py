"""Build private GLSL replacements from the profile's translated shader dump.

Shbuild runs this after translation. For manual use, run
python3 -I -B prepare_shaders.py PATH/TO/build/glsl [--out DIR].
The translator's temporary numbers are specific to these inputs. Reject a
different translation before writing anything. Keep generated GLSL local.
Shbuild compiles the stock overrides separately with stock.tsv register caps.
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
    "173d95cb07426281": "9a3e635d47d6a8c2",
    "2a22cc163c50de12": "487b0e85bafd15dc",
    "6172203ad9ef33ed": "c980027ef88b5718",
    "6f77f88c9d78a858": "d3e456984f342958",
    "9ceda86357e4e889": "3d07e5afce9685ed",
    "a2b5a2a920de8ca2": "f490b9356449956a",
    "0487607fe4e245fd": "363641f567a82f81",
    "400a2fe80bff7dbd": "2de4575121513617",
    "5225a44bf0f0940d": "0f619b76670be596",
    "8bc7ee14379a00bf": "342c740aeb0233b8",
    "8c9dac3ec6fac2e6": "7a71aef5110f8cc9",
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
    "324e9b3f2aa198d5": "f4f6670549eaec3d",
    "2e6bb6f98130db22": "284a38140dc62206",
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


def lighting_lists(text, indent="    "):
    lines = text.splitlines()
    starts = [i for i, line in enumerate(lines) if line.rstrip() == indent + "    do"]
    if len(starts) != 2:
        raise ValueError("Expected probe and light lists")
    return [lines[i:lines.index(indent + "}", i)] for i in starts]


def perf2_forward(text):
    # Only the first list contains probe lookups in this preset.
    probe, lights = lighting_lists(text)
    if "samplerCube" in "\n".join(lights) or "samplerCube" not in "\n".join(probe):
        raise ValueError("Unexpected probe order")
    lines = text.splitlines()
    end = lines.index("        do") + len(probe)
    start = max(i for i in range(lines.index("        do")) if lines[i].startswith("    if ("))
    if lines[end + 1] != "    else":
        raise ValueError("Missing empty-list path")
    return "\n".join(lines[:start] + lines[end + 2:])


def unshadowed_lights(text):
    # Use the game's null shadow handle path. It initializes occlusion to
    # zero (full visibility). Keep the light vector, attenuation and both
    # BRDF accumulations outside the guarded texture reads.
    indent = "    " if "\n        do\n" in text else "        "
    lights, probes = lighting_lists(text, indent)
    if "\n".join(probes).count("textureLod(samplerCube") != 2:
        raise ValueError("Unexpected deferred probes")
    return strip_shadow_reads(text, lights)


def strip_shadow_reads(text, lights):
    guard = re.compile(r" +(temp_\d+) = floatBitsToInt\(temp_\d+\) != 0 \|\| "
                       r"floatBitsToInt\((temp_\d+)\) != 0;")
    guards = [m.groups() for line in lights if (m := guard.fullmatch(line))]
    if len(guards) != 2:
        raise ValueError("Expected point and spot shadow guards")
    original = "\n".join(lights)
    for (flag, handle), kind in zip(guards, ("Cube", "2D")):
        off, on = (next(i for i, line in enumerate(lights) if line.strip() == test)
                   for test in (f"if (!{flag})", f"if (!(!{flag}))"))
        pad = lights[on].split("if")[0]
        end = lights.index(pad + "}", on)
        block = "\n".join(lights[on + 2:end])
        taps = re.findall(r"texture(?:Offset)?\(sampler(\w+)\(", block)
        if (off >= on or lights[off + 1] != pad + "{" or lights[off + 3] != pad + "}"
                or not re.fullmatch(r" +temp_\d+ = 0\.0;", lights[off + 2])
                or lights[on + 1] != pad + "{" or set(taps) != {kind}
                or len(taps) not in ((8, 16) if kind == "Cube" else (5,))
                or block.count(f"floatBitsToUint({handle})") != block.count("texture")
                or block.count(" > ") < len(taps)):
            raise ValueError(f"Unexpected local {kind} shadow path")
        del lights[on:end + 1]
        lights[off:off + 4] = [lights[off + 2][4:]]
    result = "\n".join(lights)
    if "texture" in result or text.count(original) != 1 or result.count(" do\n") != 2:
        raise ValueError("Unexpected local light sampling")
    return text.replace(original, result)


def simplify_lights(result):
    # The four area-light angles use a translated software sqrt with a
    # slow path for exceptional inputs. The arguments are 1 - abs(cos)
    # after clamping. Keep the solid angle integral and its five normals.
    lines = result.splitlines()
    for i in reversed([i for i, line in enumerate(lines) if "0x72800000u" in line]):
        pad = lines[i].split("if")[0]
        end = lines.index(pad + "}", lines.index(pad + "else", i))
        block = "\n".join(lines[i:end])
        arg = re.search(r"(temp_\d+) \* inversesqrt\(\1\)", block)[1]
        target, = re.findall(r"(temp_\d+) = intBitsToFloat\(temp_\d+\);", block)
        if not re.search(rf"{arg} = \(-\(abs\(temp_\d+\)\)\) \+ 1\.0;", result):
            raise ValueError("Unexpected area light root")
        lines[i:end + 1] = [f"{pad}{target} = sqrt({arg});"]
    result = "\n".join(lines)
    # The shift is masked to 0..31. The translated funnel shift's
    # high half is zero. Subtract exactly the selected bit, unsigned.
    pattern = (r"~\(uint\((temp_\d+)\) < 32u \? \(\1 == 0 \? 1 : 1 << \1 \| "
               r"int\(0u >> 32 - \1\)\) : \(uint\((temp_\d+)\) < 32u \? 0 << \2 : 0\)\)"
               r" \+ (temp_\d+) \+ 1;")
    return re.sub(pattern, r"int(uint(\3) - (1u << \1));", result)


def schedule_lighting(text, key):
    # Only the profiled layouts below have been checked for lower register
    # pressure. Visit each single-assignment angle dependency close to its
    # consumer. Do not reassociate the integral or change any expression.
    if key not in ("40c4254d76fd350e", "1eb211a364c3cb36", "88d7f48d93663021", "6fda10a420a7d387", "ca7d120d3d11bacc"):
        return text
    lines = text.splitlines()
    names = re.compile(r"\btemp_\d+\b")
    angle = next(i for i, line in enumerate(lines) if "0.018729" in line)
    begin = max(i for i in range(angle) if lines[i].strip() == "{")
    end = lines.index(lines[begin].replace("{", "}"), begin)
    definitions = {}
    seen = set()
    for line in lines[begin + 1:end]:
        name, rhs = line.strip().split(" = ")
        if name in definitions or name in seen or name in names.findall(rhs):
            raise ValueError("Expected independent area light temporaries")
        definitions[name] = line
        seen.update(names.findall(rhs))
    ordered = []

    def visit(name):
        line = definitions.pop(name, None)
        if line:
            deps = names.findall(line.split(" = ")[1])
            for dep in reversed(deps) if key == "1eb211a364c3cb36" else deps:
                visit(dep)
            ordered.append(line)

    for name in reversed(list(definitions)):
        visit(name)
    lines[begin + 1:end] = ordered

    # Delay unconditional expressions used only after the light list.
    # Inputs must have a unique definition up to the insertion point.
    start = lines.index("                do")
    stop = lines.index("    }", start)
    if lines[stop + 1] == "    else":
        stop = lines.index("    }", stop + 1)
    first = lines.index("void main()") + 2
    assign = re.compile(r"^ +(temp_\d+) = ")
    counts = {}
    for line in lines[first:stop + 1]:
        if match := assign.match(line):
            counts[match[1]] = counts.get(match[1], 0) + 1
    needed = set()
    delayed = []
    for i in range(stop, first - 1, -1):
        line = lines[i]
        match = assign.match(line)
        if (match and line.startswith("    temp_") and counts[match[1]] == 1
                and match[1] not in needed and "fp_s" not in line
                and all(counts.get(v) == 1 for v in names.findall(line[match.end():]))):
            delayed.append(line)
            lines[i] = ""
        else:
            needed.update(names.findall(line))
    lines[stop + 1:stop + 1] = reversed(delayed)
    return "\n".join(filter(None, lines))


def local_specular(text, key):
    # Restrict changes to the nested tile/bit loop. A few materials have
    # no local GGX term and only need the angle and bit mask changes.
    indent = "    " if "\n        do\n" in text else "        "
    lights, = (block for block in lighting_lists(text, indent)
               if sum(line.strip() == "do" for line in block) == 2)
    original = "\n".join(lights)
    if "texture" in original:
        raise ValueError("Unexpected local light fetch")
    count = original.count(", 16.0)")
    if not count:
        # Four variants inline the angular inputs and have no root merge.
        if "floatBitsToInt((-(abs(min(max(" in original:
            return text
        return prune_cycles(text.replace(original, simplify_lights(original)))
    if original.count("0x72800000u") != 4:
        raise ValueError("Unexpected area light layout")
    definitions = dict(re.findall(r"(temp_\d+) = (.*);", original))

    def lobe(match):
        # Replace the capped microfacet term with a broad F0/pi lobe.
        # Keep the material tint, light intensity, N.L and both diffuse
        # accumulators. Some translations name the product before min().
        term = match[1]
        product = definitions.get(term, term)
        if count == 3:
            factor = product.split(" * ")[0]
            if "0.0399999991" not in definitions.get(factor, product):
                raise ValueError("Unexpected fixed Fresnel tint")
            return "(0.0399999991 * 0.318309963)"
        tint = re.fullmatch(r"fma\([^,]+, temp_\d+, (temp_\d+)\) \* temp_\d+", product)
        if not tint:
            raise ValueError("Unexpected local Fresnel term")
        return f"({tint[1]} * 0.318309963)"

    result, changed = re.subn(r"min\(([^;]*?), 16\.0\)", lobe, original)
    if changed != count or count not in (3, 9):
        raise ValueError("Unexpected local specular layout")
    text = prune_cycles(text.replace(original, simplify_lights(result)))
    text = schedule_lighting(clean(text), key)
    if key in ("1eb211a364c3cb36", "6fda10a420a7d387"):
        return hot_lighting(text, key)
    return text


def prune_cycles(text):
    # The translator carries dead registers around both loop back edges.
    # Mark from control flow and all non-temporary writes, following every
    # definition of a live temporary, including branch merges.
    lines = text.splitlines()
    temp = re.compile(r"\btemp_\d+\b")
    assign = re.compile(r"^ *(temp_\d+) = ")
    deps = {}
    live = set()
    for line in lines:
        match = assign.match(line)
        if match:
            deps.setdefault(match[1], set()).update(temp.findall(line[match.end():]))
        elif not re.fullmatch(r" *(?:precise )?\w+ temp_\d+;", line):
            live.update(temp.findall(line))
    pending = list(live)
    while pending:
        for name in deps.get(pending.pop(), ()):
            if name not in live:
                live.add(name)
                pending.append(name)
    return "\n".join(line for line in lines if not (m := assign.match(line)) or m[1] in live)


def light_records(text):
    # The light index is bounded by the outer bit scan and
    # inner 5-bit scan. Convert the 160-byte stride to words once.
    base, = re.findall(r"(temp_\d+) = .* \* 160;", text)
    offsets = {name: int(value) for name, value in
               re.findall(rf"(temp_\d+) = {base} \+ (\d+);", text)}
    offsets[base] = 0

    def field(match):
        name, offset = match.groups()
        if name not in offsets:
            return match[0]
        byte = offsets[name] + int(offset or 0)
        if not 0 <= byte < 160 or byte % 4:
            raise ValueError("Invalid light offset")
        return f"[{base} + {byte // 4}]"

    text = text.replace(" * 160;", " * 40;")
    return clean(re.sub(r"\[int\(uint\((temp_\d+)(?: \+ (\d+))?\) >> 2\)\]", field, text))


def hot_lighting(text, key):
    # findLSB returns -1 on zero, including the empty-list sentinel.
    text, scans = re.subn(
        r"(temp_\d+) = findMSB\(uint\(bitfieldReverse\((temp_\d+)\)\)\);\n"
        r"( +temp_\d+ = )\1 != -1 \? \1 \^ 31 : \1;",
        r"\1 = findLSB(uint(\2));\n\3\1;", text)
    # Probe masks also carry the selected bit as a float through a merge.
    text, masks = re.subn(
        r"uint\((temp_\d+)\) < 32u \? \(intBitsToFloat\(\1 == 0 \? 1 : 1 << \1 \| "
        r"int\(0u >> 32 - \1\)\)\) : \(intBitsToFloat\(uint\((temp_\d+)\) < 32u \? 0 << \2 : 0\)\)",
        r"uintBitsToFloat(1u << \1)", text)
    if scans != (2 if key == "40c4254d76fd350e" else 3) or masks != scans - 2:
        raise ValueError("Unexpected light list scans")
    if key == "6fda10a420a7d387":
        # The unconditional fetch dominates the special character path.
        first, second = (re.search(rf"temp_{i} = (texture\(.*);", text)[1] for i in (399, 1318))
        if first != second:
            raise ValueError("Expected identical character samples")
        text = text.replace(f"temp_1318 = {second};", "temp_1318 = temp_399;")
    # Cube lookup already projects by the major axis. Explicit LOD does
    # not depend on derivatives. Keep handedness and both probe samples.
    scales = {
        "1eb211a364c3cb36": (763, 1586, 1643, 1681, 1682),
        "6fda10a420a7d387": (650, 735, 1305, 1472),
        "40c4254d76fd350e": (783, 787, 788),
    }
    for index in scales[key]:
        text, count = re.subn(rf"temp_{index} = 1.0 / max\(.*;", f"temp_{index} = 1.0;", text)
        if count != 1:
            raise ValueError("Expected cube direction scale")
    result = light_records(text)
    if key == "1eb211a364c3cb36":
        return compact_deferred_lighting(result)
    return result


def compact_deferred_lighting(text):
    # All ranges and channel mappings below refer to the cleaned ultra layout.
    if digest(text) != "d96bd0cf9fa11dc8":
        raise ValueError("Unexpected deferred lighting layout")
    lines = text.splitlines()

    def pos(n, start=0):
        return next(i for i in range(start, len(lines))
                    if lines[i].lstrip().startswith(f"temp_{n} = "))

    def span(first, last):
        start = pos(first)
        return [line.strip() for line in lines[start:pos(last, start) + 1]]

    def block(body):
        return ["{", *("    " + line for line in body), "}"]

    # Point and spot share the same direction, two lobes and six FMAs.
    # Preserve their separate attenuation expressions. The range factor is
    # clamp(1 - d*d, 0, 1)^2. N.L alone cannot reject the second lobe.
    point = span(1120, 1124) + span(1225, 1225) + ["if (temp_1225 >= 1.0) continue;"] + span(1128, 1130)
    # With local shadows off, the three extra products multiply by 1.
    common = span(1234, 1234) + span(1236, 1237) + span(1243, 1032)
    common = [line.replace("temp_1239", "temp_1234").replace("temp_1240", "temp_1236")
              .replace("temp_1241", "temp_1237") for line in common]
    spot = span(1277, 1277)[0]
    for old, new in ((1277, 1232), (1267, 1225), (1257, 1124), (1258, 1129),
                     (1259, 1128), (1260, 1130)):
        spot = spot.replace(f"temp_{old}", f"temp_{new}")
    point += [
        "if (kind == 0x8360)", *block(span(1232, 1232)), "else", *block([spot]),
        "if (temp_1232 == 0.0) continue;",
        *span(1217, 1223), *span(1228, 1228), *common,
    ]
    # Keep the facing test and the full solid angle integral within range.
    area = [*span(1320, 1324), "if (temp_1324 > 0.0)", *block([
        *span(1441, 1454), "if (temp_1454 >= 1.0) continue;", *span(1455, 1027),
    ])]
    # Eleven record fields are only read by the type 4 volume.
    box = span(1064, 1074) + span(1460, 1032)
    # Clear the lowest set bit before any continue. Keep both masks and
    # the six accumulators in place across empty lists and rejected lights.
    outputs = (979, 1566, 980, 1565, 1568, 1567)
    body = [
        "temp_1023 = findLSB(uint(temp_987));",
        "temp_987 = int(uint(temp_987) & (uint(temp_987) - 1u));",
        *span(1034, 1034), *span(1035, 1063), *span(1075, 1076),
        "int kind = floatBitsToInt(temp_1076);",
        "if (kind == 0x8360 || kind == 0x9A70)", *block(point),
        "else if (kind == 0xA810)", *block(area),
        "else if (floatBitsToInt(temp_1038) == 4)", *block(box),
    ]
    loop = [
        *(f"temp_{n} = 0.0;" for n in outputs),
        "while (temp_868 != 0)", *block([
            "temp_919 = findLSB(uint(temp_868));",
            "temp_868 &= temp_868 - 1;",
            *span(982, 982), *span(987, 987),
            "while (temp_987 != 0)", *block(body),
        ]),
    ]
    result = "\n".join("    " + line for line in loop)
    for i, n in enumerate(outputs):
        for base in (1013, 1027):
            result = result.replace(f"temp_{base + i}", f"temp_{n}")
    lines[pos(870):pos(1657, pos(870))] = [result]

    # Flatten both translated dispatch tables without assuming the tags
    # match cascade indices. Retain all nine centered shadow lookups.
    for selector, tags, starts, dest, stop in (
        (603, ("5550", "5A30", "5F10"), (607, 633, 657, 679), 632, 699),
        (313, ("2310", "3610", "4910"), (317, 413, 509, 536), 311, 569),
    ):
        branches = []
        for i, first in enumerate(starts):
            guard = "else" if i else ""
            if i < len(tags):
                guard = (guard + f" if (floatBitsToInt(temp_{selector}) == 0x{tags[i]})").strip()
            branches.extend([guard, *block(span(first, dest))])
        end = pos(stop)
        if selector == 313:
            end -= 1
        lines[pos(selector) + 1:end] = ["        " + line for line in branches]

    # The seven probe sums are weight and two log RGB triples in register
    # order. Zero weight leaves all seven unchanged, including the weight
    # used by the fallback environment. Both cube reads use explicit LOD.
    probe = [
        "temp_1603 = findLSB(uint(temp_1582));",
        "temp_1582 = int(uint(temp_1582) & (uint(temp_1582) - 1u));",
        *span(1607, 1616), *span(1622, 1622), *span(1624, 1624),
        "if (temp_1624 == 0.0) continue;",
        "temp_1627 = temp_1579;", "temp_1631 = temp_1580;", "temp_1632 = temp_1581;",
        "if (temp_1613)", *block(span(1633, 1632)),
        *span(1637, 1645), *span(1630, 1630), *span(1646, 1651),
    ]
    result = "\n".join("    " + line for line in [
        *span(1583, 1593), "while (temp_1582 != 0)", *block(probe),
        *span(1658, 1664),
    ])
    for i, n in enumerate((1654, 1655, 1652, 1653, 1656, 1604, 1605)):
        for old in (n, 1595 + i, 1645 + i if i else 1630):
            result = result.replace(f"temp_{old}", f"temp_{1587 + i}")
    lines[pos(1582) + 1:pos(1665)] = [result]

    # Only compute further sphere distances when reaching their parent
    # cascade. The next sphere rejects blending with >, not >=.
    cascades = ["else", *block(["temp_119 = 4;", "temp_127 = 4;"])]
    for i in reversed(range(4)):
        distance = (83, 84, 135, 160)[i]
        radius = 24 + i
        check = f"temp_{distance} < fp_c5.data[28].{'xyzw'[i]}"
        guard = ("else " if i == 3 else "") + f"if ({check})"
        fade = [
            f"temp_131 = clamp(fma(-(-sqrt(temp_{distance}) + fp_c5.data[{radius}].w),"
            " fp_c5.data[20].x, 1.0), 0.0, 1.0);"
        ]
        if i < 3:
            reject = (117, 143, 167)[i]
            fade = [*span(reject, reject), f"if (!temp_{reject})", *block(fade)]
        cascades = [guard, *block([f"temp_119 = {i};", f"temp_127 = {i + 1};", *fade]), *cascades]
        if i in (1, 2):
            distances = span(132, 135) if i == 1 else span(158, 160)
            cascades = ["else", *block(distances + cascades)]
    lines[pos(108):pos(195)] = ["    temp_131 = 0.0;", *("    " + line for line in cascades)]
    return clean("\n".join(lines))


def hot_material(text):
    # Material flags are 0 or 2. Bit 4 and emissive scale share one predicate.
    text, count = re.subn(r"    temp_64 = temp_62;.*?    temp_69 = temp_65;",
                  "    temp_66 = temp_62 | (temp_59 ? 0u : 16u);\n"
                  "    temp_69 = temp_59 ? temp_61 : exp2(fp_c8.data[3].y);", text, flags=re.S)
    if count != 1:
        raise ValueError("Expected material scale branches")
    return clean(text)


def compact_five_mrt(text, key):
    # Pin the cleaned fast variants too: the material block spans below
    # depend on the exact live assignments left after normal-map removal.
    layouts = {
        # Fast digest, emissive predicate, base flags, packed flags
        "89613ae44dd8047a": ("3481b31a51c04e8b", 93, 103, 105),
        "c8e34c6099b71072": ("1667f0a9b3a6a6df", 59, 63, 65),
        "cfab9b4d4164ed12": ("ca9698e22ed843dd", 88, 99, 101),
    }
    if key not in layouts:
        return text
    expected, mode, flags, packed = layouts[key]
    text = clean(text)
    if digest(text) != expected:
        raise ValueError(f"Unexpected fast material layout for {key}")

    # The 4x4 dither matrix uses bits 1..2 of each pixel coordinate.
    # Address it directly instead of packing and unpacking a linear index.
    if key != "cfab9b4d4164ed12":
        text = text.replace("fp_c1.data[int(temp_4 >> 2)][int(temp_4) & 3]",
                            "fp_c1.data[(int(gl_FragCoord.y) >> 1) & 3]"
                            "[(int(gl_FragCoord.x) >> 1) & 3]")

    # Select the subtraction order instead of multiplying by a sign.
    # Keep >= for both signs of zero and leave the packing FMA intact.
    text, count = re.subn(
        r"\((temp_\d+) >= 0.0 \? 1.0 : -1.0\) \* \(1.0 - abs\((temp_\d+)\)\)",
        r"(\1 >= 0.0 ? 1.0 - abs(\2) : abs(\2) - 1.0)", text)
    if count != 2:
        raise ValueError(f"Unexpected fold for {key}")

    # All four flag values (0, 2, 16, 18) are exact floats. Keep the
    # original comparison and final UNORM scale without an integer round trip.
    start = text.index(f"    temp_{flags} = uint(")
    predicate = text[start:].split("uint(", 1)[1].split(" ? 0 : 2);", 1)[0]
    end = text.index("\n", text.index(f"    temp_{packed} = ", start))
    material = (f"    precise float flags = {predicate} ? 0.0 : 2.0;\n"
                f"    precise float bits = flags + (temp_{mode} ? 0.0 : 16.0);")
    if key != "c8e34c6099b71072":
        # Both layered materials select the same scale twice. Preserve
        # the intervening albedo power and the order of emissive products.
        first, power, linear, scale = ((99, 102, 95, 106) if mode == 93 else (95, 98, 90, 102))
        begin = text.index(f"    temp_{first} = ")
        material = text[text.index(f"    temp_{power} = ", begin):start] + material
        start = begin
        end = text.index("\n", text.index(f"    temp_{scale} = ", end))
        material += f"\n    temp_{scale} = temp_{mode} ? temp_{linear} : exp2(fp_c8.data[11].y);"
    text = text[:start] + material + text[end:]
    return clean(text.replace(f"out_attr2.w = float(temp_{packed})", "out_attr2.w = bits"))


def compact_normal(text, key):
    # The original fold spreads the two selects across several branches.
    # Keep the precise L1 projection, zero sign, quantization and motion.
    layouts = {
        "2e75e61bd7b85342": (283, 288, 287, 303, 300),
        "31716a816784c897": (234, 238, 237, 253, 252),
        "cfab9b4d4164ed12": (66, 68, 69, 83, 87),
        "c8e34c6099b71072": (46, 48, 49, 56, 55),
        "4667d1ae128f4173": (38, 42, 41, 58, 55),
        "89613ae44dd8047a": (74, 77, 76, 91, 90),
    }
    if key not in layouts:
        return text
    flag, x, y, packed_x, packed_y = layouts[key]
    text = re.sub(rf"^    if \(!?temp_{flag}\)\n    {{\n(?:        temp_\d+ = .*;\n)+    }}\n",
                  "", text, flags=re.M)
    for a, b, dest in ((x, y, packed_x), (y, x, packed_y)):
        fold = f"(temp_{a} >= 0.0 ? 1.0 : -1.0) * (1.0 - abs(temp_{b}))"
        text, count = re.subn(rf"^    temp_{dest} = .*;$",
                              f"    temp_{dest} = temp_{flag} ? temp_{a} : {fold};", text, flags=re.M)
        if count != 1:
            raise ValueError("Unexpected octahedral fold")
    # A discarded invocation cannot reach the identical second guard.
    text = re.sub(r"(    if \(temp_9\)\n    {\n        discard;\n    }\n)"
                  r"    if \(temp_9\)\n    {\n(?:        out_attr\d\.\w = intBitsToFloat\(undef\);\n)+"
                  r"        return;\n    }\n", r"\1", text)
    return compact_five_mrt(text, key)


def shadow_bias(text, handle, normal="fp_c5.data[23]", depth="fp_c5.data[22]"):
    # Match perf2's depth and normal bias when reducing the shadow map.
    text = re.sub(re.escape(normal) + r"\.\w", r"(\g<0> * shadowScale)", text)
    text = re.sub(re.escape(depth) + r"\.\w", r"(\g<0> * shadowScale - extraBias)", text)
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
    # Restoring the light loop makes some interleaved register copies live.
    # Only the separately checked c461c40d210cca38 can drop the whole block.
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
    probes, lights = lighting_lists(text)
    if ("texture" in "\n".join(lights) or "\n".join(probes).count("textureLod(samplerCube") != 2
            or not any(line.strip() == "do" for line in lights[1:])):
        raise ValueError("Unexpected forward light or probe list")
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


def stock_overrides(folder, selected=None):
    for key, expected, transform in (
        ("b379732fd2d58b51", "91bb130598b42f7d", post_mask_loop),
        ("56298d779c82cf9f", "3609e598f6c3834d", post_neighbor_minimum),
        ("e8c6740ddc1bbd9e", "be7cc71045bcfa17", post_accumulator_inputs),
    ):
        if selected is not None and key not in selected:
            continue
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
    return unshadowed_lights(text)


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
        (EXTRA_THREE_MRT, lambda t: ultra_forward(three_mrt(t)), "spcf:ultra"),
        (EXTRA_GBUFFER, normal_variant, "gbuf:fast"),
    ):
        for key, expected in table.items():
            text = source(folder, key, expected)
            if text is None:
                continue
            result = clean(transform(text))
            if option == "spcf:ultra":
                result = clean(local_specular(result, key))
            else:
                result = clean(compact_normal(result, key))
            outputs = r"out_attr\d+(?:\.\w+)? =(?! intBitsToFloat\(undef\))"
            if sorted(re.findall(outputs, text)) != sorted(re.findall(outputs, result)):
                raise ValueError(f"Changed output writes for {key}")
            yield option, key, result


def translucent_cascades(text):
    # These four 3x3 kernels accumulate integer counts. Keep the original
    # biased depth, cascade selection and downstream division by nine.
    lines = text.splitlines()
    starts = [i for i, line in enumerate(lines)
              if " = texture(sampler2D(uvec2(floatBitsToUint(fp_c14.data[7" in line]
    if len(starts) != 4:
        raise ValueError("Expected four translucent cascade centers")
    targets = set()
    for i in reversed(starts):
        pad = lines[i].split("temp_")[0]
        end = lines.index(pad[4:] + "}", i)
        center = lines[i].split()[0]
        depth = lines[i + 8].split()[0]
        block = "\n".join(lines[i - 1:end])
        if (block.count("textureOffset(") != 8 or "fp_c14.data[11]" not in lines[i + 8]
                or block.count(f" >= {depth}") != 9 or f"{center} >= {depth}" not in lines[i + 9]):
            raise ValueError("Unexpected translucent PCF comparisons")
        last = end - 2 if lines[end - 1].strip() == "}" else end - 1
        target = lines[last].split()[0]
        targets.add(target)
        lines[i - 1:end] = [lines[i], lines[i + 8],
                            f"{pad}{target} = {center} >= {depth} ? 9 : 0;"]
    if len(targets) != 1:
        raise ValueError("Expected shared translucent visibility")
    return shadow_bias("\n".join(lines), "fp_c14.data[72].x", "fp_c14.data[12]", "fp_c14.data[11]")


def translucent_lights(text, view, vectors):
    lights, probes = lighting_lists(text)
    if "\n".join(probes).count("textureLod(samplerCube") != 1:
        raise ValueError("Unexpected translucent probe list")
    text = strip_shadow_reads(text, lights)
    local = "\n".join(lighting_lists(text)[0])
    # Unlike the capped GGX variants these use a material exponent.
    # Factor the common inverse length out of each three-component dot.
    # Leave light RGB, falloff, cone, diffuse and specular tint untouched.
    result = simplify_lights(local)
    lobes = re.findall(r"exp2\(log2\(abs\(clamp\(fma\(.*?\* fp_c15\.data\[5\]\.w\)", result)
    if len(lobes) != 3:
        raise ValueError("Expected three translucent light lobes")
    for lobe, (x, inv) in zip(lobes, vectors):
        dot = (f"fma(temp_{view + 2}, temp_{x + 2}, fma(temp_{view + 1}, temp_{x + 1}, "
               f"temp_{view} * temp_{x}))")
        result = result.replace(lobe, f"pow(clamp({dot} * temp_{inv}, 0.0, 1.0), fp_c15.data[5].w)")
    return prune_cycles(translucent_cascades(text.replace(local, result)))


# The centered presets predate the Ultra expansion. Their output keys are
# pinned to the same translator inputs as Ultra, including the output map.
CENTERED_FORWARD = {k: v for k, v in ULTRA_FORWARD.items() if k != 'b5e78c44aefa26bc'}
CENTERED_FORWARD.update({key: THREE_MRT[key] for key in (
    '627575edc3053dea', '92930bf0c7b1e435', 'f987d7c120c7cab5', 'fcff55dc68ca74ce')})
CENTERED_FORWARD['5743b0078253f3ed'] = FORWARD['5743b0078253f3ed']
CENTERED_DEFERRED = {**EXTRA_DEFERRED, DEFERRED: '86977950d47bc601',
                     '8ccdb928dc490123': 'd9b80918cffe6b3c'}
GRID = (('0.35', '0.15'), ('-0.15', '0.35'), ('-0.35', '-0.15'), ('0.15', '-0.35'))


def arguments(text):
    """Split one expression's arguments, including nested FMA calls."""
    start = depth = 0
    args = []
    for i, c in enumerate(text):
        if c == ',' and depth == 0:
            args.append(text[start:i].strip())
            start = i + 1
        depth += (c == '(') - (c == ')')
        if depth < 0:
            raise ValueError('Unbalanced GLSL expression')
    if depth:
        raise ValueError('Unbalanced GLSL expression')
    return args + [text[start:].strip()]


def shadow_groups(lines, deferred):
    # Group by lexical branch as well as radius and center. Transition bands
    # can read the same handle as the main cascade under another condition.
    groups = {}
    defs = {}
    scope = []
    direct = r'fp_c7\.data\[[345]\]\.[xz]' if deferred else r'fp_c6\.data\[[12]\]\.[xz]'
    assignment = re.compile(r' *(temp_\d+) = (.*);')
    for i, line in enumerate(lines):
        if line.strip() == '{':
            scope.append(i)
        elif line.strip() == '}':
            scope.pop()
        m = assignment.fullmatch(line)
        if not m:
            continue
        dest, expr = m.groups()
        defs[dest] = expr
        if not expr.startswith('texture(sampler2D(') or not expr.endswith(')).x'):
            continue
        sampler, sep, uv = expr[8:-4].partition(', vec2(')
        if not sep:
            continue
        indirect = re.fullmatch(r'sampler2D\(uvec2\(floatBitsToUint\(temp_\d+\), 0u\)\)', sampler)
        if not re.search(direct, sampler) and not indirect:
            continue
        axes = []
        for component in arguments(uv):
            value = defs.get(component, component)
            if not value.startswith('fma('):
                break
            a, radius, center = arguments(value[4:-1])
            # The radius can be on either side of the product.
            if indirect and ('textureSize(' + sampler in defs.get(a, '') or a == 'fp_c16.data[4].x'):
                radius = a
            if not re.fullmatch(r'temp_\d+', center):
                break
            axes.append((radius, center))
        if len(axes) != 2 or axes[0][0] != axes[1][0]:
            if indirect:
                continue
            raise ValueError('Missing shadow center')
        radius = axes[0][0]
        if indirect and not (('textureSize(' + sampler) in defs.get(radius, '') if deferred
                             else radius == 'fp_c16.data[4].x'):
            continue
        group = tuple(scope), sampler, radius, axes[0][1], axes[1][1]
        groups.setdefault(group, []).append((i, dest))
    if not groups or any(len(group) not in (5, 10, 25, 30) for group in groups.values()):
        raise ValueError('Unexpected shadow clusters')
    return groups


def centered_filter(lines, groups, fast, deferred):
    # Keep the translated depth comparisons and normalization. Repeated
    # comparisons use opposing taps in pairs for the four-tap grid.
    result = lines.copy()
    grid = fast and deferred
    for (_, sampler, radius, x, y), group in groups.items():
        for n, (i, _) in enumerate(group):
            if n < (4 if grid else 1):
                u, v = x, y
                if grid:
                    dx, dy = GRID[n]
                    u, v = f'fma({dx}, {radius}, {x})', f'fma({dy}, {radius}, {y})'
                value = f'texture({sampler}, vec2({u}, {v})).x'
            else:
                value = group[(0, 2, 1, 3)[n % 4] if grid else 0][1]
            result[i] = lines[i].partition(' = ')[0] + ' = ' + value + ';'
    # Forward materials share taps, but the two selectable presets retain
    # distinct source identities as in the original profile.
    return '// Centered shadow filter ' + ('fast' if fast else 'sharp') + '\n' + '\n'.join(result)


def global_lighting(text):
    # Fold both local lists to their original empty-list branches. This keeps
    # the global environment map, sunlight and material output untouched.
    lines = text.splitlines()
    indent = '    ' if '\n        do\n' in text else '        '
    lists = lighting_lists(text, indent)
    for body, count, anchor in zip(reversed(lists), (7, 6), ('fp_c9.data', 'fp_s1.data')):
        if anchor not in '\n'.join(body) or re.search(r'imageStore|atomic\w*\(|discard|out_attr', '\n'.join(body)):
            raise ValueError('Unexpected local lighting side effect')
        end = next(i for i, line in enumerate(lines) if line == body[0] and
                   lines[i:i + len(body)] == body) + len(body)
        start = max(i for i in range(end - len(body)) if lines[i].startswith(indent + 'if ('))
        zeros = lines[end + 3:end + 3 + count]
        if (lines[end:end + 3] != [indent + '}', indent + 'else', indent + '{'] or
                lines[end + 3 + count] != indent + '}' or
                not all(re.fullmatch(r' +temp_\d+ = 0\.0;', line) for line in zeros)):
            raise ValueError('Expected an empty lighting list')
        lines[start:end + 4 + count] = [line[4:] for line in zeros]
    return '\n'.join(lines)


def performance_two(text):
    # Only this deferred translation has a separate Performance 2 mapping.
    # Use the null point-shadow branch and the central spot comparison.
    lines = text.splitlines()
    def at(index):
        return next(i for i, line in enumerate(lines) if line.strip().startswith(f'temp_{index} = '))

    guard = at(1091)
    if 'floatBitsToInt' not in lines[guard] or 'texture(' not in lines[at(1223)]:
        raise ValueError('Unexpected local shadow guards')
    first = next(i for i in range(guard, len(lines)) if lines[i].strip() == 'if (!(!temp_1091))')
    last = lines.index(lines[first].partition('if')[0] + '}', first)
    if '\n'.join(lines[first:last]).count('texture(samplerCube') != 8:
        raise ValueError('Unexpected point shadow taps')
    lines[guard] = lines[guard].split(' = ')[0] + ' = false;'
    del lines[first:last + 1]
    for i in (1222, 1224, 1225, 1226):
        if 'textureOffset(' not in lines[at(i)]:
            raise ValueError('Unexpected spot taps')
        lines[at(i)] = ''
    lines[at(1228)] = lines[at(1228)].replace('temp_1224', 'temp_1223')
    final = next(i for i in range(at(1228), len(lines)) if 'temp_1218 = ' in lines[i])
    lines[final] = lines[final].split(' = ')[0] + ' = intBitsToFloat(temp_1228);'
    lines[final + 1] = lines[final + 1].replace('temp_1226', 'temp_1223')
    # Preserve the loop's running weight and six color channels when the
    # contribution is below the cutoff. Still advance to the next probe.
    start, end = at(1560), at(1586) + 1
    if '\n'.join(lines[start:end]).count('textureLod(samplerCube') != 2:
        raise ValueError('Unexpected reflection probe range')
    pad = lines[start].split('temp_')[0]
    carry = [f'{pad}temp_{dst} = temp_{src};' for dst, src in
             zip([1565, *range(1581, 1587)], range(1530, 1537))]
    lines[start:end] = (carry + [pad + 'if (temp_1559 > 1.0 / 256.0)', pad + '{'] +
                        ['    ' + line for line in lines[start:end]] + [pad + '}'])
    return shadow_bias('\n'.join(lines), 'fp_c7.data[3].z')


def temporal_motion(text, gather):
    lines = text.splitlines()
    fetch = re.compile(r'    temp_(\d+) = texture\(fp_t_tcb_([E8]), (vec2\(.*\))\)\.x;')
    samples = {int(m[1]): (i, m[2], m[3]) for i, line in enumerate(lines) if (m := fetch.fullmatch(line))}
    if list(samples) != [5, 8, 10, 11, 12, 20, 21, 22, 23, 24]:
        raise ValueError('Unexpected temporal footprint')
    if not gather:
        motion = next(i for i, line in enumerate(lines) if 'temp_17 = texture(fp_t_tcb_C,' in line)
        lines[motion] = f'    temp_17 = texture(fp_t_tcb_C, {samples[5][2]}).xy;'
        return '\n'.join(lines)
    # Gather only on coincident texel centers at base LOD. Outside that
    # footprint keep individual samples with derivatives computed uniformly.
    code = ['    vec2 uv = vec2(temp_3, temp_2);', '    vec2 stepUV = fp_c5.data[0].xy;',
            '    vec2 dims = vec2(textureSize(fp_t_tcb_E, 0));',
            '    vec2 gx = dFdx(uv), gy = dFdy(uv);', '    vec2 mid = floor(uv * dims) + 0.5;',
            '    if (all(equal(dims, vec2(textureSize(fp_t_tcb_8, 0))))',
            '        && all(equal(1.0 / dims, stepUV)) && all(equal(uv * dims, mid))',
            '        && all(equal(vec2(temp_6, temp_9) * dims, mid - 1.0))',
            '        && all(equal(vec2(temp_7, temp_4) * dims, mid + 1.0))',
            '        && max(dot(gx * dims, gx * dims), dot(gy * dims, gy * dims)) <= 1.0)', '    {']
    for tex in ('E', '8'):
        for corner, sign in (('lo', '-'), ('hi', '+')):
            code.append(f'        vec4 {corner}{tex} = textureGather(fp_t_tcb_{tex}, (mid {sign} 0.5) * stepUV);')
    # GLSL gather order is upper left, upper right, lower right, lower left.
    for n, lane in zip(samples, ['loE.y', 'hiE.x', 'loE.x', 'hiE.z', 'loE.z',
                                 'hi8.x', 'lo8.x', 'lo8.z', 'hi8.z', 'lo8.y']):
        code.append(f'        temp_{n} = {lane};')
    code.extend(['    }', '    else', '    {'])
    for n, (i, tex, uv) in samples.items():
        code.append(f'        temp_{n} = textureGrad(fp_t_tcb_{tex}, {uv}, gx, gy).x;')
        lines[i] = ''
    lines[samples[12][0]] = '\n'.join(code + ['    }'])
    return '\n'.join(lines)


def three_tap_ao(text):
    # Preserve the first, middle and last terms of the five-tap FMA chain.
    # Their weights add to five so the original normalization still applies.
    match = re.search(r'^( +temp_102 = )(fma\(.*\));$', text, re.M)
    if not match:
        raise ValueError('Missing AO accumulator')
    rest = match[2]
    terms = []
    for weight in ('1.5', None, '2.0', None, '1.5'):
        value, falloff, rest = arguments(rest[4:-1])
        if weight:
            terms.append(f'fma({weight} * {value}, {falloff}, ')
    if rest != 'temp_58':
        raise ValueError('Unexpected AO seed')
    return text[:match.start(2)] + ''.join(terms) + rest + ')))' + text[match.end(2):]


def centered_variants(folder):
    for deferred, table in ((False, CENTERED_FORWARD), (True, CENTERED_DEFERRED)):
        for key, expected in table.items():
            text = source(folder, key, expected)
            if text is None:
                continue
            lines = text.splitlines()
            groups = shadow_groups(lines, deferred)
            fast = centered_filter(lines, groups, True, deferred)
            sharp = centered_filter(lines, groups, False, deferred)
            perf = global_lighting(sharp) if deferred else sharp
            yield 'spcf:fast', key, fast
            yield 'spcf:sharp', key, sharp
            yield 'spcf:perf', key, perf
            yield 'spcf:perf2', key, performance_two(sharp) if key == DEFERRED else perf
    for key, expected in (('50461cd65da128e6', 'd583ead0d86ec259'), ('1488323d7dc360f7', '25d39c3cd530fa05')):
        text = source(folder, key, expected)
        if text is not None:
            output = re.findall(r'^layout \(location = 0\) out vec4 out_attr0;$', text, re.M)
            if len(output) != 1:
                raise ValueError('Unexpected contact shadow mask output')
            yield 'cshadow:off', key, '#version 450\n\n' + output[0] + '\n\nvoid main()\n{\n    out_attr0 = vec4(1.0);\n}\n'
    text = source(folder, TEMPORAL, 'f1fedb0fd2e15baf')
    if text is not None:
        yield 'temporal:fast', TEMPORAL, temporal_motion(text, False)
        yield 'temporal:gather', TEMPORAL, temporal_motion(text, True)
    key = 'b6726be4afc44691'
    text = source(folder, key, 'f5559948917c5d2f')
    if text is not None:
        yield 'ao:3tap', key, three_tap_ao(text)


def variants(folder):
    yield from centered_variants(folder)
    yield from extra_variants(folder)
    for option, key, text in standard_variants(folder):
        if option == "spcf:ultra":
            text = local_specular(clean(text), key)
        elif option == "gbuf:fast":
            text = compact_normal(text, key)
            if key == "4667d1ae128f4173":
                text = hot_material(text)
        yield option, key, text

    # This translucent material has one nested light list and no probe
    # list. Keep the full light integral, reflections and alpha.
    key = "40c4254d76fd350e"
    text = source(folder, key, "225c8e0efbf5057b")
    if text is not None:
        lines = text.splitlines()
        start = lines.index("        do")
        lights = lines[start:lines.index("    }", start)]
        text = clean(strip_shadow_reads(text, lights))
        text = clean(prune_cycles(simplify_lights(text)))
        yield "spcf:ultra", key, hot_lighting(schedule_lighting(text, key), key)

    for key, expected, view, vectors in (
        ("0a08da44b6e9c1d1", "2b9952aaf8cdf982", 59, ((483, 487), (504, 509), (708, 715))),
        ("785f7f20590192e9", "c700a650485c229c", 57, ((478, 482), (499, 504), (703, 710))),
    ):
        text = source(folder, key, expected)
        if text is not None:
            yield "spcf:ultra", key, translucent_lights(text, view, vectors)


def standard_variants(folder):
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
    # The remaining centered presets share the same forward taps for this shader.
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
            yield "spcf:perf2", key, perf2_forward(text)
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
        elif key in ("6172203ad9ef33ed", "e11d687b5044e60a"):
            # This translation hoists Y instead of X.
            text = text.replace("temp_333), temp_337)).x;",
                                "temp_333), fma(temp_257, fp_c16.data[4].x, temp_334))).x;")
        yield "spcf:ultra", key, ultra_forward(forward(text))
    for key, expected in THREE_MRT.items():
        text = source(folder, key, expected)
        if text is None:
            continue
        text = ultra_forward(three_mrt(text))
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
        text = ultra_forward(shadow(text))
        if shadow is three_mrt:
            text = collapse_cascades(text)
        if text.count("samplerCube") != 5:
            raise ValueError("Missing forward environment or probe lookup")
        yield "spcf:ultra", key, text
    for option, key, expected, transform in (
        ("temporal:off", TEMPORAL, "f1fedb0fd2e15baf", temporal_off),
        ("ao:off", "b6726be4afc44691", "f5559948917c5d2f", ao_off),
        ("spcf:ultra", "8ccdb928dc490123", "d9b80918cffe6b3c", centered_deferred),
        ("spcf:ultra", DEFERRED, "86977950d47bc601", centered_deferred),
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
    parser.add_argument('--stock-only', nargs='+', help='Prepare only selected original keys')
    args = parser.parse_args()
    if args.stock_only:
        args.out.mkdir(parents=True, exist_ok=True)
        for key, text in stock_overrides(args.glsl, args.stock_only):
            (args.out / (key + '.glsl')).write_bytes(text.encode())
        return
    out = args.out
    # A source change also requires updating the replacement keys in the
    # profile and reviewing any register caps before rebuilding the pack.
    rules = []
    for patch in (PROFILE / "patches").glob("*.ini"):
        for line in patch.read_text(encoding="utf-8").splitlines():
            if line.startswith("shader_swap = "):
                rules.append(tuple(line.split()[2:5]))
    if len(rules) > 400:  # O2N_SHADER_SWAP_MAX
        raise ValueError("Shader swap table exceeds capacity")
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
        for key, text in stock_overrides(args.glsl):
            replacements[key] = text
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
