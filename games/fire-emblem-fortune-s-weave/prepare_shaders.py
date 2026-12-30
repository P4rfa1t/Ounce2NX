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
    "41b4df634989248b": ("cc677c74c665ab6b", (33, 34, 35)),
    "52843aad17b9608c": ("d67a6ddb6aa86f21", (32, 33, 34)),
    "cfab9b4d4164ed12": ("9564f6626f6a2bc5", (63, 64, 65)),
    "bac3a5c69efb397c": ("704888277e6e166f", (31, 32, 33)),
    "4667d1ae128f4173": ("3cfcbca49efab97b", (35, 36, 37)),
    "445a848a654aa02a": ("a4a20209d6ea110b", (40, 41, 42)),
    "c8e34c6099b71072": ("686079b6cbf6bfe4", (43, 44, 45)),
    "6125d3ebdbf8ca8b": ("a7105559fbe30d78", (56, 57, 58)),
    "517a48c05d196125": ("d8cf3658642a58ca", (64, 65, 66)),
    "4f9a3232e4e9a83c": ("6a6efc5bf010b6dc", (37, 38, 39)),
    "205fa2418b443bb4": ("085b8c525560ba27", (64, 65, 66)),
    "81ed74584d939b60": ("bcf9b5cf56cbedc0", (32, 33, 34)),
    "c87d5ab8a0f2ae0b": ("00b03e500ab4a90b", (37, 38, 39)),
    "37c155eb6ca935c9": ("649155c62220cb20", (30, 31, 32)),
}
GBUFFER_VERTEX = {
    "7da63118050d544d": "6e4a0a27085ced16",
    "442fa9b224505bfb": "4c6ac291ca9211f6",
}

# The forward skinned variants share two four-component influence selectors.
# Their current and previous pose calculations must both remain intact.
SKINNED_VERTEX = {
    "6d00daf1040a2fe1": "8089aae86126204d",
    "71380d42692c8401": "714a35e6ea854a36",
    "703b25438332dbb4": "9ff9e83c6c8700b5",
    "89490faf74ddfb4f": "8089aae86126204d",
    "4623a8f3ee2e2740": "c90942304fba8a4d",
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
# Number of capped GGX terms in the profiled forward layouts after
# removing their local light and probe lists.
FORWARD_SPECULAR_LOBES = {
    "173d95cb07426281": 9,
    "1ae0f907dbcbb074": 3,
    "2a22cc163c50de12": 9,
    "4ec5340bf6475aa3": 1,
    "520058c892824bfe": 3,
    "57293ab4de10f6a9": 15,
    "5743b0078253f3ed": 9,
    "6172203ad9ef33ed": 1,
    "6f77f88c9d78a858": 1,
    "9ceda86357e4e889": 1,
    "a2b5a2a920de8ca2": 3,
    "a84dfa51840e36a2": 3,
    "b5e78c44aefa26bc": 1,
    "ca7d120d3d11bacc": 3,
    "d3ed7186284839cb": 9,
    "d5437dda17e458c8": 3,
    "e11d687b5044e60a": 1,
    "f1e07186714124c0": 1,
    "fbd426582a7325d6": 3,
}
GLOBAL_FORWARD_KEYS = FORWARD.keys() | THREE_MRT.keys() | FORWARD_SPECULAR_LOBES.keys()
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


def compact_hot_forward(text, key):
    # Both four-target materials have the same three bit scans and light
    # record layout. Preserve the -1 sentinel, selected probe bit and
    # traversal order. The record stride is converted to words once.
    layouts = {
        "5743b0078253f3ed": ("8d77337e6c7ba1f8", 398, 1318),
        "57293ab4de10f6a9": ("ccc42ca8db938964", 386, 1285),
    }
    expected, first, second = layouts[key]
    if digest(text) != expected:
        raise ValueError(f"Unexpected hot forward layout for {key}")
    # The unconditional constant-coordinate sample dominates the later
    # material branch. Both the bindless handle and coordinates match.
    read, duplicate = (re.search(rf"temp_{n} = (texture\(.*);", text)[1]
                       for n in (first, second))
    if read != duplicate:
        raise ValueError("Expected identical material samples")
    text = text.replace(f"temp_{second} = {duplicate};", f"temp_{second} = temp_{first};")
    text, scans = re.subn(
        r"(temp_\d+) = findMSB\(uint\(bitfieldReverse\((temp_\d+)\)\)\);\n"
        r"( +temp_\d+ = )\1 != -1 \? \1 \^ 31 : \1;",
        r"\1 = findLSB(uint(\2));\n\3\1;", text)
    text, masks = re.subn(
        r"uint\((temp_\d+)\) < 32u \? \(intBitsToFloat\(\1 == 0 \? 1 : 1 << \1 \| "
        r"int\(0u >> 32 - \1\)\)\) : \(intBitsToFloat\(uint\((temp_\d+)\) < 32u \? 0 << \2 : 0\)\)",
        r"uintBitsToFloat(1u << \1)", text)
    if scans != 3 or masks != 1:
        raise ValueError("Unexpected forward light or probe scans")
    return light_records(clean(text))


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


def compact_hot_deferred(text):
    # Pin the already reduced ultra shader, including its temporary layout.
    # All light types and both probe reads remain available indoors.
    if digest(text) != "41ca6605419873b9":
        raise ValueError("Unexpected hot deferred lighting layout")
    lines = light_records(text).splitlines()

    def pos(n, start=0):
        return next(i for i in range(start, len(lines))
                    if lines[i].lstrip().startswith(f"temp_{n} = "))

    def span(first, last):
        start = pos(first)
        return [line.strip() for line in lines[start:pos(last, start) + 1]]

    def block(body):
        return ["{", *("    " + line for line in body), "}"]

    def rename(line, mapping):
        return re.sub(r"\btemp_(\d+)\b",
                      lambda m: f"temp_{mapping.get(int(m[1]), int(m[1]))}", line)

    # Clear each mask bit before processing its record. Retain the record
    # order and the two RGB sums (the first has B and G reversed in the
    # translated register order). Empty lists leave all six sums at zero.
    outputs = (942, 944, 943, 1501, 1502, 1503)
    accum = {old: out for i, out in enumerate(outputs)
             for old in (1001 + i, 981 + i)}

    def accumulate(body):
        return [rename(line, accum) for line in body]

    # Point and spot use the same direction, falloff, N.L and second lobe.
    # Keep the separate attenuation products, including the spot cone.
    # The squared range falloff is zero beyond its radius. Reject only
    # those lights, before computing directions or evaluating the lobes.
    point = (span(1088, 1092) + span(1104, 1104) +
             ["if (temp_1104 >= 1.0) continue;"] + span(1093, 1096) +
             span(1097, 1099) + span(1103, 1103) + span(1106, 1107))
    spot = rename(span(1208, 1208)[0], {
        1208: 1111, 1204: 1104, 1201: 1093, 1196: 1096, 1194: 1094, 1195: 1095,
    })
    point += ["if (kind == 0x8390)", *block(span(1111, 1111)), "else",
              *block([spot, rename(span(1213, 1213)[0], {1213: 1111, 1208: 1111})])]
    # The ultra preset has already set local shadow occlusion to zero.
    point += span(1171, 1171) + span(1173, 1174) + span(1181, 1006)
    point = [rename(line, {1177: 1173, 1178: 1174, 1172: 1171}) for line in point]

    # Area lights retain their original facing test and solid-angle
    # integral. Compute their range before the expensive angle evaluation.
    area_body = span(1260, 1001)
    range_lines = span(1373, 1373) + span(1386, 1386)
    area_body = [line for line in area_body if line not in range_lines]
    area = span(1253, 1257) + ["if (temp_1257 > 0.0)", *block([
        *range_lines, "if (temp_1386 >= 1.0) continue;", *area_body,
    ])]
    # Volume-light fields are only fetched by the volume-light path.
    volume = span(1039, 1049) + span(1391, 1006)
    body = [
        "temp_991 = findLSB(uint(temp_956));",
        "temp_956 = int(uint(temp_956) & (uint(temp_956) - 1u));",
        *span(1009, 1038), *span(1050, 1051),
        "int kind = floatBitsToInt(temp_1051);",
        "if (kind == 0x8390 || kind == 0x9220)", *block(accumulate(point)),
        "else if (kind == 0x9E00)", *block(accumulate(area)),
        "else if (floatBitsToInt(temp_1013) == 4)", *block(accumulate(volume)),
    ]
    loop = [
        *(f"temp_{n} = 0.0;" for n in outputs),
        "while (temp_818 != 0)", *block([
            "temp_877 = findLSB(uint(temp_818));",
            "temp_818 = int(uint(temp_818) & (uint(temp_818) - 1u));",
            *span(946, 946), "temp_956 = floatBitsToInt(temp_946);",
            "while (temp_956 != 0)", *block(body),
        ]),
    ]
    lines[pos(821):pos(1592, pos(821))] = ["    " + line for line in loop]

    # Preserve all seven probe accumulators and both explicit-LOD reads.
    # A zero blend weight contributes nothing, so no cube read is needed.
    probe = [
        "temp_1538 = findLSB(uint(temp_1517));",
        "temp_1517 = int(uint(temp_1517) & (uint(temp_1517) - 1u));",
        *span(1542, 1551), *span(1557, 1557), *span(1559, 1559),
        "if (temp_1559 == 0.0) continue;",
        "temp_1565 = temp_1559 + temp_1522;",
        "temp_1562 = temp_1514;", "temp_1566 = temp_1515;", "temp_1567 = temp_1516;",
        "if (temp_1548)", *block(span(1568, 1567)), *span(1572, 1586),
    ]
    probe = [rename(line, {1530 + i: 1522 + i for i in range(7)}) for line in probe]
    probe += [f"temp_{dst} = temp_{src};" for dst, src in
              zip(range(1522, 1529), (1565, 1581, 1582, 1583, 1584, 1585, 1586))]
    loop = span(1518, 1528) + ["while (temp_1517 != 0)", *block(probe)]
    loop += [f"temp_{n} = temp_{v};" for n, v in
             zip(range(1593, 1600), (1522, 1527, 1528, 1524, 1523, 1526, 1525))]
    lines[pos(1517) + 1:pos(1600)] = ["    " + line for line in loop]

    # Cube sampling already projects nonzero vectors by their major axis.
    # Keep their orientation, explicit LOD and the fallback environment.
    for n in (718, 1521, 1578, 1616, 1617):
        i = pos(n)
        lines[i] = lines[i].split(" = ")[0] + " = 1.0;"

    # Flatten the shadow dispatch while preserving both selector tables,
    # centered comparisons, and cascade blend.
    for selector, tags, starts, dest, stop in (
        (306, ("2320", "3630", "4940"), (310, 406, 502, 528), 304, 557),
        (581, ("5580", "5A60", "5F40"), (585, 608, 630, 651), 607, 670),
    ):
        branches = []
        for i, first in enumerate(starts):
            guard = "else" if i else ""
            if i < len(tags):
                guard = (guard + f" if (floatBitsToInt(temp_{selector}) == 0x{tags[i]})").strip()
            branches.extend([guard, *block(span(first, dest))])
        end = pos(stop) - (1 if selector == 306 else 0)
        lines[pos(selector) + 1:end] = ["        " + line for line in branches]

    # Only calculate the later sphere distances when their parent cascade
    # is reached. The next sphere rejects blending with >, including its
    # original boundary behavior. Preserve the fade and map indices.
    cascades = ["else", *block(["temp_118 = 4;", "temp_126 = 4;"])]
    for i in reversed(range(4)):
        distance = (82, 83, 133, 157)[i]
        fade = [f"temp_130 = clamp(fma(-(-sqrt(temp_{distance}) + fp_c5.data[{24+i}].w),"
                " fp_c5.data[20].x, 1.0), 0.0, 1.0);"]
        if i < 3:
            reject = (116, 139, 165)[i]
            fade = span(reject, reject) + [f"if (!temp_{reject})", *block(fade)]
        guard = ("else " if i == 3 else "") + f"if (temp_{distance} < fp_c5.data[28].{'xyzw'[i]})"
        cascades = [guard, *block([f"temp_118 = {i};", f"temp_126 = {i + 1};", *fade]), *cascades]
        if i in (1, 2):
            distances = span(131, 133) if i == 1 else span(154, 157)
            cascades = ["else", *block(distances + cascades)]
    lines[pos(108):pos(193)] = ["    temp_130 = 0.0;", *("    " + line for line in cascades)]
    return clean("\n".join(lines))


def shared_deferred_cascades(text):
    # The centered cascade comparisons differ only in matrix, handle and
    # bias. Preserve the two selector tables, their default fifth matrix,
    # and the optional second comparison at the original blend factor.
    if digest(text) != "9db5424322b48273":
        raise ValueError("Unexpected ultra deferred cascade layout")
    begin = text.index("    temp_193 =")
    end = text.index("    temp_672 =", begin)
    project = text[text.index("        temp_198 =", begin):
                   text.index("        temp_302 =", begin)]
    project = re.sub(r"fp_c5.data\[([0-3])\]", r"fp_c5.data[shadowRow + \1]", project)
    project = re.sub(r"(fp_c5.data\[2[23]\])\.x", r"\1[min(shadowIndex, 3)]", project)
    project = project.replace("floatBitsToUint(fp_c7.data[3].z)",
                              "floatBitsToUint(shadowHandle)")
    body = [
        "    temp_569 = 0.0;",
        "    for (int shadowPass = 0; shadowPass < 2; ++shadowPass)",
        "    {",
        "        if (shadowPass == 1 && !(temp_130 > 0.0)) break;",
        "        int shadowIndex = 0;",
        "        if (shadowPass != 0 || temp_118 != 0)",
        "        {",
        "            int table = shadowPass == 0 ? 13 : 14;",
        "            int index = shadowPass == 0 ? temp_118 : temp_126;",
        "            int tag = floatBitsToInt(fp_c1.data[table][int(min(uint(index - 1), 3u))]);",
        "            shadowIndex = tag == (shadowPass == 0 ? 0x2320 : 0x5580) ? 1 :",
        "                (tag == (shadowPass == 0 ? 0x3630 : 0x5A60) ? 2 :",
        "                (tag == (shadowPass == 0 ? 0x4940 : 0x5F40) ? 3 : 4));",
        "        }",
        "        int shadowRow = shadowIndex * 4;",
        "        precise float shadowHandle = fp_c7.data[3 + (shadowIndex + 1) / 2]"
        "[(shadowIndex & 1) == 0 ? 2 : 0];",
        project.rstrip(),
        # Both original integer comparison results scale to exactly 1.0.
        "        float visible = temp_213 >= temp_240 ? 1.0 : 0.0;",
        "        temp_569 = shadowPass == 0 ? visible : fma(visible - temp_569, temp_130, temp_569);",
        "    }",
    ]
    return clean(text[:begin] + "\n".join(body) + "\n" + text[end:])


def compact_global_forward(text, key):
    # The ultra variant has already selected the empty local probe list.
    # Its global weight is one, so the remaining phi chain reduces to two
    # cube reads and six logarithms. Cube sampling projects by the major
    # axis, including the third, independently sampled environment mask.
    layouts = {
        "57293ab4de10f6a9": (
            "d74fbef3b14a4dd8", 590, 732, (424, 425, 426, 108), (76, 75, 77),
            (712, 723), 725, (726, 727, 728, 729, 730, 731), 1273,
            (391, 389, 388, 396, 393, 415),
        ),
        "5743b0078253f3ed": (
            "d6e7029f51498563", 606, 746, (443, 444, 445, 119), (79, 78, 80),
            (729, 739), 740, (741, 742, 743, 744, 745, 746), 1303,
            (410, 421, 419, 417, 427, 425, 432),
        ),
    }
    (expected, first, last, reflection, normal, (spec, diffuse), weight,
     outputs, scale, normal_export) = layouts[key]
    if digest(text) != expected:
        raise ValueError(f"Unexpected ultra global environment layout for {key}")
    begin = text.index(f"    temp_{first} =")
    end = text.index("\n", text.index(f"    temp_{last} =", begin)) + 1
    block = []
    for dest, direction, lod in ((spec, reflection[:3], f"temp_{reflection[3]} * 3.0"),
                                 (diffuse, normal, "0.0")):
        # Extract the original bindless handle and result swizzle.
        sample = re.search(rf"temp_{dest} = (textureLod\(samplerCube\(uvec2\(.*?\)\), )"
                           r"vec3\(.*\), .*?(\)\.xyz;)", text[begin:end])
        x, y, z = direction
        block.append(f"    temp_{dest} = {sample[1]}vec3(temp_{x}, temp_{y}, -temp_{z}), {lod}{sample[2]}")
    block.append(f"    temp_{weight} = 1.0;")
    for dest, src, axis in zip(outputs, (diffuse,) * 3 + (spec,) * 3, "xyzxyz"):
        block.append(f"    temp_{dest} = log2(max(temp_{src}.{axis}, 0.00100000005));")
    if last != outputs[-1]:
        block.append(f"    temp_{last} = temp_{outputs[2]};")
    text = text[:begin] + "\n".join(block) + "\n" + text[end:]
    text = re.sub(rf"(temp_{scale} = )1\.0 / max\(.*;", r"\g<1>1.0;", text)

    # The normal MRT transform is independent of the color lighting. Sink
    # its single-use calculations beside the export to free live registers.
    lines = text.splitlines()
    names = {f"temp_{n}" for n in normal_export}
    moved = [line for line in lines if line.startswith("    temp_") and line.split()[0] in names]
    if len(moved) != len(names):
        raise ValueError("Unexpected forward normal export layout")
    lines = [line for line in lines if line not in moved]
    end = next(i for i, line in enumerate(lines) if line.startswith("    out_attr1.x ="))
    if any(names.intersection(re.findall(r"\btemp_\d+\b", line))
           for line in lines[:end] if not re.fullmatch(r"    (?:precise )?\w+ temp_\d+;", line)):
        raise ValueError("Forward normal export has an earlier use")
    lines[end:end] = moved
    text = clean("\n".join(lines))
    if key == "57293ab4de10f6a9":
        text = schedule_forward(text, 349, 552, 0)
    return clean(text)


def hot_material(text):
    # Material flags are 0 or 2. Bit 4 and emissive scale share one predicate.
    text, count = re.subn(r"    temp_64 = temp_62;.*?    temp_69 = temp_65;",
                  "    temp_66 = temp_62 | (temp_59 ? 0u : 16u);\n"
                  "    temp_69 = temp_59 ? temp_61 : exp2(fp_c8.data[3].y);", text, flags=re.S)
    if count != 1:
        raise ValueError("Expected material scale branches")
    text = clean(text)
    if digest(text) != "a1df52c602174864":
        raise ValueError("Unexpected hot material layout")
    # The two signed octahedral folds can select the subtraction order.
    # All four material flag combinations are exactly representable in FP32.
    text, count = re.subn(
        r"\((temp_\d+) >= 0.0 \? 1.0 : -1.0\) \* \(1.0 - abs\((temp_\d+)\)\)",
        r"(\1 >= 0.0 ? 1.0 - abs(\2) : abs(\2) - 1.0)", text)
    if count != 2:
        raise ValueError("Unexpected hot material fold")
    text, count = re.subn(r"temp_62 = uint\((.*?) \? 0 : 2\);",
                         r"precise float flags = \1 ? 0.0 : 2.0;", text)
    if count != 1:
        raise ValueError("Unexpected hot material flags")
    text = text.replace("temp_66 = temp_62 | (temp_59 ? 0u : 16u);",
                        "precise float bits = flags + (temp_59 ? 0.0 : 16.0);")
    text = clean(text.replace("float(temp_66)", "bits"))
    if digest(text) != "24a47cea3aefaffc":
        raise ValueError("Unexpected hot geometric normal layout")

    # Both folded coordinates use the same hemisphere predicate. Group
    # their selects so UAM needs only one conditional region.
    text, count = re.subn(
        r"^    (temp_55) = temp_38 \? (temp_41) : \((.*)\);\n"
        r"    (temp_58) = temp_38 \? (temp_42) : \((.*)\);$",
        r"    \1 = \2;\n    \4 = \5;\n    if (!temp_38)\n    {\n"
        r"        \1 = \3;\n        \4 = \6;\n    }", text, flags=re.M)
    if count != 1:
        raise ValueError("Unexpected hot normal fold")

    # The two flag bits' UNORM contributions sum to exactly the old
    # FP32 values for 0, 2, 16 and 18, including their combined value.
    text = text.replace("0.0 : 2.0;", "0.0 : 0.00784313772;")
    text = text.replace("0.0 : 16.0);", "0.0 : 0.06274510176);")
    text = text.replace("bits * 0.00392156886", "bits")
    # Write the independent albedo export before the geometric normal.
    lines = text.splitlines()
    albedo = [line for line in lines if line.startswith("    out_attr0.")]
    lines = [line for line in lines if line not in albedo]
    pos = next(i for i, line in enumerate(lines) if line.startswith("    temp_28 ="))
    lines[pos:pos] = albedo
    return "\n".join(lines) + "\n"


def compact_cutout_normal(text):
    # Preserve both the distance-based dither and texture alpha cutout.
    # Their duplicated undefined exports cannot execute after discard.
    text, count = re.subn(
        r"    if \((temp_9|!temp_13)\)\n    \{\n"
        r"(?:        out_attr\d\.\w = intBitsToFloat\(undef\);\n)+"
        r"        return;\n    \}\n", "", text)
    if count != 2:
        raise ValueError("Unexpected G-buffer cutout exports")

    # Retain the L1 projection and the <= 0 hemisphere boundary. The
    # same branch handles both coordinates, with the original zero sign.
    text, count = re.subn(
        r"^    temp_46 = .*?\n    temp_49 = .*?;\n",
        "    temp_48 = temp_45;\n"
        "    temp_49 = temp_44;\n"
        "    if (temp_42 <= 0.0)\n    {\n"
        "        temp_48 = temp_45 >= 0.0 ? 1.0 - abs(temp_44) : abs(temp_44) - 1.0;\n"
        "        temp_49 = temp_44 >= 0.0 ? 1.0 - abs(temp_45) : abs(temp_45) - 1.0;\n"
        "    }\n", text, flags=re.M | re.S)
    if count != 1:
        raise ValueError("Unexpected G-buffer cutout fold")

    # The 4x4 matrix takes coordinate bits 1..2 in each dimension.
    # Extract those bits directly, keeping the same dither comparison.
    return clean(text.replace("fp_c1.data[int(temp_4 >> 2)][int(temp_4) & 3]",
                              "fp_c1.data[(int(gl_FragCoord.y) >> 1) & 3]"
                              "[(int(gl_FragCoord.x) >> 1) & 3]"))


def schedule_gbuffer_vertex(text, key):
    # Keep all output expressions, including the normal and tangent
    # transforms. Their values are also consumed by full-material PSs.
    lines = text.splitlines()
    basis = [line for line in lines if re.match(r"^    out_attr[12]\.[xyz] = fma", line)]
    if len(basis) != 6:
        raise ValueError("Unexpected vertex tangent basis")
    lines = [line for line in lines if line not in basis]
    if key == "442fa9b224505bfb":
        # Finish loading the instance's basis before its transforms.
        pos = next(i for i, line in enumerate(lines) if line.startswith("    temp_19 = fma"))
        row = next(line for line in lines if line.startswith("    temp_20 ="))
        lines.remove(row)
        lines.insert(pos, row)
        pos += 1
    else:
        pos = next(i for i, line in enumerate(lines) if line.startswith("    temp_13 = fma"))
    lines[pos:pos] = basis
    text = "\n".join(lines) + "\n"
    if key == "442fa9b224505bfb":
        # (48 * index mod 2^32) >> 4 equals (3 * index mod 2^28).
        # This retains the original wrap and unsigned shift even at
        # the ends of the 32-bit instance-index range.
        text = text.replace("(gl_InstanceID + floatBitsToInt(vp_c0.data[100].y)) * 48",
                            "int(((uint(gl_InstanceID) + floatBitsToUint(vp_c0.data[100].y))"
                            " * 3u) & 0x0fffffffu)")
        text = text.replace("int(uint(temp_7) >> 4)", "temp_7")
    return text


def skinning_selectors(text):
    # The two influence loops select the same bone and weight component.
    # An index outside 0..3 selects X in the translated dispatch. Preserve
    # that fallback, the bitcast, and the exact matrix/FMA calculations.
    lines = text.splitlines()
    starts = [i for i, line in enumerate(lines)
              if re.fullmatch(r" +temp_\d+ = temp_\d+ >= 2;", line)
              and lines[i + 1].strip().startswith("if (!(!temp_")]
    if len(starts) != 2:
        raise ValueError("Unexpected skinning selectors")
    for start in reversed(starts):
        pad = lines[start][:len(lines[start]) - len(lines[start].lstrip())]
        index = re.search(r"= (temp_\d+) >=", lines[start])[1]
        end = next(i for i in range(start, len(lines))
                   if re.fullmatch(r" +temp_\d+ = temp_\d+ \* 48;", lines[i]))
        body = lines[start:end]
        split = body.index(body[1], 2)
        bone_block, weight_block = body[:split], body[split:]
        bone = re.search(r"= (temp_\d+) \* 48;", lines[end])[1]
        if (not bone_block[-1].strip().startswith(bone + " = ") or
                re.findall(r"\bin_attr4\.([xyzw])\b", "\n".join(bone_block)) != list("wzxy") or
                re.findall(r"\bin_attr5\.([xyzw])\b", "\n".join(weight_block)) != list("wzxy")):
            raise ValueError("Unexpected bone or weight selection")
        reset = max(i for i, line in enumerate(weight_block) if line.endswith(" = false;"))
        weights = [re.fullmatch(r" +(temp_\d+) = temp_\d+;", line)[1]
                   for line in weight_block[reset + 1:]]
        if len(weights) not in (1, 2):
            raise ValueError("Unexpected weight outputs")
        component = f"({index} >= 0 && {index} < 4) ? {index} : 0"
        lines[start:end] = [
            f"{pad}{bone} = floatBitsToInt(in_attr4[{component}]);",
            *(f"{pad}{weight} = in_attr5[{component}];" for weight in weights),
        ]
    return clean(prune_cycles("\n".join(lines)))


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


def compact_layered_material(text):
    # The normal fold no longer needs its translated TBN branch defaults.
    text = clean(text)
    if digest(text) != "470f956d33ea88fc":
        raise ValueError("Unexpected three-layer G-buffer layout")
    text = re.sub(
        r"\((temp_\d+) >= 0.0 \? 1.0 : -1.0\) \* \(1.0 - abs\((temp_\d+)\)\)",
        r"(\1 >= 0.0 ? 1.0 - abs(\2) : abs(\2) - 1.0)", text)
    # Share the reciprocal above a unit total. Carry through the exact
    # base layer weight and the original unscaled weights on the other path.
    text = re.sub(r"^    temp_26 = .*?(^    temp_31 = [^\n]+;).*?^    temp_34 = [^\n]+;$",
                  r"\1" "\n    precise float layerScale = temp_25 ? 1.0 / temp_24 : 1.0;\n"
                  "    temp_33 = temp_25 ? temp_18 * layerScale : temp_18;\n"
                  "    temp_34 = temp_25 ? temp_19 * layerScale : temp_19;", text, flags=re.M | re.S)
    # Keep the emissive modes and material bits. All four flag values are
    # exactly representable as floats before the UNORM scale.
    text = re.sub(r"^    temp_93 = (.*?);\n.*?^        temp_94 = (.*?);\n"
                  r".*?^    temp_97 = uint\((.*?) \? 0 : 2\);\n.*?^    temp_100 = [^\n]+;$",
                  r"    precise float flags = \3 ? 0.0 : 2.0;" "\n"
                  "    precise float bits = flags + (temp_90 ? 0.0 : 16.0);\n"
                  r"    temp_100 = temp_90 ? \1 : \2;", text, flags=re.M | re.S)
    return text.replace("float(temp_99)", "bits")


def compact_normal(text, key):
    # The original fold spreads the two selects across several branches.
    # Keep the precise L1 projection, zero sign, quantization and motion.
    layouts = {
        "2e75e61bd7b85342": (283, 288, 287, 303, 300),
        "31716a816784c897": (234, 238, 237, 253, 252),
        "cfab9b4d4164ed12": (66, 68, 69, 83, 87),
        "c8e34c6099b71072": (46, 48, 49, 56, 55),
        "4667d1ae128f4173": (38, 42, 41, 58, 55),
        # Terrain folds reuse TBN temporaries as branch defaults. Replacing
        # the fold also removes those dependencies on the normal-map path.
        "6125d3ebdbf8ca8b": (60, 62, 63, 81, 78),
        "205fa2418b443bb4": (68, 70, 71, 89, 86),
        "517a48c05d196125": (67, 70, 69, 87, 84),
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


def compact_two_sided_normal(text, key):
    # The geometric normal is already face-corrected. Both materials pack
    # Y then X; preserve the <= 0 fold, quantization and motion reciprocals.
    layouts = {
        "41b4df634989248b": (41, 57, 48, 37, 48, 40, 57, 56),
        "52843aad17b9608c": (39, 55, 54, 35, 38, 37, 55, 51),
    }
    first, last, keep, flag, x, y, px, py = layouts[key]
    start = text.index(f"    temp_{first} = ")
    end = text.index("\n", text.index(f"    temp_{last} = ", start))
    assignment, = re.findall(rf"^    temp_{keep} = .*;$", text[start:end], re.M)
    fold = [assignment]
    for dest, a, b in ((px, x, y), (py, y, x)):
        fold.append(f"    temp_{dest} = temp_{flag} ? temp_{a} : "
                    f"(temp_{a} >= 0.0 ? 1.0 : -1.0) * (1.0 - abs(temp_{b}));")
    text = text[:start] + "\n".join(fold) + text[end:]
    if key == "52843aad17b9608c":
        # The same alpha predicate already discards before any export.
        text, count = re.subn(r"    if \(!temp_3\)\n    \{\n(?:        out_attr\d\.\w = intBitsToFloat\(undef\);\n)+"
                              r"        return;\n    \}\n", "", text)
        if count != 1:
            raise ValueError("Unexpected cutout export guard")
    return text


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


def forward_global_environment(text):
    # Select the game's empty local lists. The remaining probe weight
    # selects the global diffuse/specular environment at full weight.
    # Keep the main light, material evaluation and all fragment exports.
    lines = text.splitlines()
    probes, lights = lighting_lists(text)
    for body, count, anchor in ((lights, 3, "fp_s2.data"), (probes, 7, "samplerCube")):
        loop = next(i for i, line in enumerate(lines) if line == body[0]
                    and lines[i:i + len(body)] == body)
        start = max(i for i in range(loop) if lines[i].startswith("    if ("))
        end = loop + len(body)
        block = "\n".join(lines[start:end])
        if anchor not in block or re.search(r"imageStore|atomic\w*\(|discard|out_attr", block):
            raise ValueError("Unexpected forward lighting side effect")
        zeros = lines[end + 3:end + 3 + count]
        tail = end + 3 + count
        if anchor == "samplerCube" and re.fullmatch(r"        temp_\d+ = undef;", lines[tail]):
            tail += 1
        if (lines[end:end + 3] != ["    }", "    else", "    {"] or
                lines[tail] != "    }" or
                not all(re.fullmatch(r"        temp_\d+ = 0\.0;", line) for line in zeros)):
            raise ValueError("Expected empty forward lighting list")
        # Some probe lists also initialize a translator temporary.
        # Preserve that assignment along with the seven zero weights.
        lines[start:tail + 1] = [line[4:] for line in lines[end + 3:tail]]
    return clean(prune_cycles("\n".join(lines)))


def shared_forward_cascade(text):
    # All four cascades use the same projection and centered depth test.
    # Retain the translated selector table and choose the matching matrix,
    # bias and bindless handle before doing the projection once.
    lines = text.splitlines()
    taps = [i for i, line in enumerate(lines)
            if re.search(r"= texture\(sampler2D.*fp_c6.data\[[12]\]\.[xz]", line)]
    if len(taps) != 4:
        raise ValueError("Expected four forward cascades")
    start = max(i for i in range(taps[0]) if lines[i].startswith("    if ("))
    end = lines.index("    }", taps[-1])
    selector = re.fullmatch(r"    if \(!\((temp_\d+) != 0\)\)", lines[start])
    if selector is None:
        raise ValueError("Unexpected cascade selector")
    index = selector[1]
    dispatch = "\n".join(lines[start:end])
    tags = re.search(r"(temp_\d+) = fp_c1.data.*;\n *if \(!\(floatBitsToInt\(\1\) == "
                     r"(0x\w+)\)\)\n *\{\n *temp_\d+ = floatBitsToInt\(\1\) == (0x\w+);",
                     dispatch)
    if tags is None:
        raise ValueError("Unexpected cascade dispatch")
    selected, first_tag, second_tag = tags.groups()
    select = [line.strip() for line in lines[start:taps[-1]]
              if " = fp_c1.data" in line or f"int(min(uint({index}" in line]
    if len(select) != 2:
        raise ValueError("Unexpected cascade table read")

    projections = []
    comparisons = []
    for i, tap in enumerate(taps):
        block = [line.strip() for line in lines[tap - 6:tap + 3]]
        if (not all(re.fullmatch(r"temp_\d+ = .*;", line) for line in block) or
                sum(f"fp_c5.data[23].{'xyzw'[i]}" in line for line in block) != 3 or
                f"fp_c5.data[22].{'xyzw'[i]}" not in block[-2] or
                not block[-1].endswith(" ? 5 : 0;") or
                f"fp_c6.data[{1 + i // 2}].{'xz'[i % 2]}" not in block[6]):
            raise ValueError("Unexpected centered cascade projection")
        projections.append(block)
        # Normalize each matrix and bias back to cascade zero, then expand
        # the single-assignment temporaries. This also checks the actual
        # arithmetic and coordinate order across the four projections.
        expressions = {}
        for line in block:
            name, expr = line[:-1].split(" = ")
            expr = re.sub(r"fp_c5.data\[(\d+)\]",
                          lambda m: f"fp_c5.data[{int(m[1]) - 4 * i}]"
                          if int(m[1]) < 16 else m[0], expr)
            expr = re.sub(r"(fp_c5.data\[2[23]\])\." + "xyzw"[i], r"\1.x", expr)
            expr = expr.replace(f"fp_c6.data[{1 + i // 2}].{'xz'[i % 2]}", "fp_c6.data[1].x")
            expr = re.sub(r"\btemp_\d+\b", lambda m: expressions.get(m[0], m[0]), expr)
            expressions[name] = f"({expr})"
        comparisons.append(expressions[name])
    if len({block[-1].split()[0] for block in projections}) != 1:
        raise ValueError("Expected shared cascade visibility")
    if len(set(comparisons)) != 1:
        raise ValueError("Forward cascade projections differ")

    body = [
        "    int cascadeIndex = 0;",
        f"    if ({index} != 0)",
        "    {",
        *("        " + line for line in select),
        f"        cascadeIndex = floatBitsToInt({selected}) == {first_tag} ? 1 : "
        f"(floatBitsToInt({selected}) == {second_tag} ? 2 : 3);",
        "    }",
        "    int cascadeRow = cascadeIndex * 4;",
        "    precise float cascadeHandle = cascadeIndex < 2 ? "
        "(cascadeIndex == 0 ? fp_c6.data[1].x : fp_c6.data[1].z) : "
        "(cascadeIndex == 2 ? fp_c6.data[2].x : fp_c6.data[2].z);",
    ]
    for line in projections[0]:
        line = re.sub(r"fp_c5.data\[([0-3])\]", r"fp_c5.data[cascadeRow + \1]", line)
        line = re.sub(r"(fp_c5.data\[2[23]\])\.x", r"\1[cascadeIndex]", line)
        line = line.replace("floatBitsToUint(fp_c6.data[1].x)", "floatBitsToUint(cascadeHandle)")
        body.append("    " + line)
    return clean(prune_cycles("\n".join(lines[:start] + body + lines[end + 1:])))


def broad_forward_specular(text, count):
    # Approximate the capped GGX lobes with a broad F0/pi response.
    # Keep RGB material tint, the diffuse term and illumination weights.
    definitions = dict(re.findall(r"(temp_\d+) = (.*);", text))

    def lobe(match):
        factor = match[1]
        fresnel = definitions.get(factor, factor)
        tint = re.fullmatch(r"fma\([^,]+, temp_\d+, (temp_\d+)\)", fresnel)
        if tint is None:
            raise ValueError("Unexpected forward Fresnel term")
        return f"({tint[1]} * 0.318309963)"

    result, changed = re.subn(
        r"min\((fma\([^,]+, temp_\d+, temp_\d+\)|temp_\d+) \* temp_\d+, 16\.0\)",
        lobe, text)
    # The scalar lobe uses dielectric F0 and inlines the GGX factors.
    result, dielectric = re.subn(
        r"min\(fma\([^,\n]+, 0\.959999979, (0\.0399999991)\) \* [^;\n]+?, 16\.0\)",
        r"(\1 * 0.318309963)", result)
    if changed + dielectric != count:
        raise ValueError("Unexpected forward specular lobe count")
    return clean(prune_cycles(result))


def slim_forward(text, key):
    result = forward_global_environment(text)
    if key in THREE_MRT:
        result = clean(collapse_cascades(result))
    result = shared_forward_cascade(result)
    if key in FORWARD_SPECULAR_LOBES:
        result = broad_forward_specular(result, FORWARD_SPECULAR_LOBES[key])
    return result


def ao_off(text):
    # With uniform visibility the AO filter has no depth discontinuities
    # to preserve. Supply a finite uniform depth in G and keep the image
    # coordinates, including the primitive-selected layer.
    end = text.index("\n", text.index("    temp_2 = gl_FragCoord.y;"))
    store = text[text.index("    imageStore("):]
    return text[:end] + "\n" + store.replace("vec4(temp_104, temp_9,", "vec4(1.0, 1.0,")


def deinterleave_off(text):
    # AO Off never reads the four deinterleaved depth layers.
    if text.count("textureGather(") != 1 or text.count("imageStore(") != 4:
        raise ValueError("Unexpected depth deinterleave")
    return text[:text.index("void main()")] + "void main()\n{\n    discard;\n}\n"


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


def schedule_pure_runs(text, gap=0):
    # Sink single-write arithmetic toward its first use in a straight-line
    # run. A repeated destination, control flow, memory operation or output
    # write ends the run. Never move a read across a write to its source.
    lines = text.splitlines()
    assignment = re.compile(r"^( +)(temp_\d+) = (.*);$")
    names = re.compile(r"\btemp_\d+\b")
    memory = re.compile(r"\b(?:atomic\w*|image\w*|texture\w*|barrier|memoryBarrier\w*)\(")
    i = 0
    while i < len(lines):
        match = assignment.fullmatch(lines[i])
        if not match:
            i += 1
            continue
        pad, start = match[1], i
        definitions = set()
        while i < len(lines) and (match := assignment.fullmatch(lines[i])):
            if match[1] != pad or match[2] in definitions or memory.search(match[3]):
                break
            definitions.add(match[2])
            i += 1
        if i == start:
            i += 1
            continue
        block = lines[start:i]
        if len(block) < 4:
            continue
        for n in reversed(range(len(block))):
            match = assignment.fullmatch(block[n])
            if set(names.findall(match[3])) & {assignment.fullmatch(line)[2] for line in block[n + 1:]}:
                continue
            use = next((j for j in range(n + 1, len(block))
                        if match[2] in names.findall(assignment.fullmatch(block[j])[3])), n + 1)
            if use > n + gap + 1:
                block.insert(use - gap - 1, block.pop(n))
        lines[start:i] = block
    return "\n".join(lines) + "\n"


def tune_perf2_lighting(text, key):
    if key in (DEFERRED, "57293ab4de10f6a9", "d6b987ec001943e0",
               "5743b0078253f3ed", "4d34eaf797fbaa40", "a84dfa51840e36a2"):
        text = clean(prune_cycles(clean(text)))
        if key == "a84dfa51840e36a2":
            text = schedule_pure_runs(text)
    return text


def diffuse_ibl(text, samples):
    # Scale the azimuth across a full turn. Reversing consecutive indices
    # covers the whole radial distribution even with 64 samples. Keep the
    # stock mip footprint so changing quality only changes quadrature.
    angle = "0.0490873754" if samples == 128 else "0.0981747508"
    start = text.index("    temp_20 = 0;")
    # The face normal and its tangent frame are orthonormal. The cosine
    # used by the PDF is the sampled hemisphere Z. Cube coordinates are
    # already divided by their maximum component, so normalizing the
    # rotated direction by its length first cancels out.
    direction = text[text.index("        temp_34 ="):text.index("        temp_41 =")]
    direction = direction.replace("sqrt(temp_33)", "sampleCos")
    return text[:start] + f"""    precise vec3 total = vec3(0.0);
    for (uint i = 0u; i < {samples}u; ++i)
    {{
        temp_29 = float(i) * {angle} * 0.159154937;
        temp_33 = fma(float(bitfieldReverse(i)), -2.32830644E-10, 1.0);
        precise float sampleCos = sqrt(temp_33);
{direction}        if (sampleCos > 0.0)
        {{
            precise float scale = 1.0 / max(abs(temp_40), max(abs(temp_39), abs(temp_38)));
            precise vec3 coord = vec3(temp_39, temp_38, -temp_40) * scale;
            precise float area = (1.0 / (cp_c3.data[1].w * cp_c3.data[1].w)) * 2.09439468;
            precise float pdf = fma(sampleCos, 40.7436752, 9.99999975E-05);
            precise float lod = fma(log2(1.0 / (pdf * area)), 0.5, 1.0);
            total = textureLod(cp_t_tcb_8, coord, lod).xyz + total;
        }}
    }}
    imageStore(cp_i_tcb_48_rgba8, ivec2(temp_0, temp_1), vec4(total * (1.0 / {samples}.0), 0.0));
}}
"""


def specular_ibl(text, samples=128):
    # Keep the same radical inverse and zero-roughness lookup. The azimuth
    # step is 2*pi/N and the PDF factor is N/4 for the sampled solid angle.
    if samples not in (32, 128):
        raise ValueError("Unsupported GGX sample count")
    start = text.index("        temp_21 = 0;")
    direction = text[text.index("            temp_37 ="):text.index("            temp_21 = temp_36;")]
    direction = direction.replace("uint(temp_26)", "i")
    sample = re.search(r"^ +temp_67 = (.*);$", text, re.M)[1]
    if samples == 32:
        direction = direction.replace("0.0490873754", "0.1963495016")
        sample = sample.replace(", 32.0,", ", 8.0,")
    end = text.index("    else\n", text.index("        temp_75 = temp_70;"))
    return text[:start] + f"""        precise float weight = 0.0;
        precise vec3 total = vec3(0.0);
        for (uint i = 0u; i < {samples}u; ++i)
        {{
            temp_35 = float(bitfieldReverse(i)) * 2.32830644E-10;
{direction}            if ((abs(temp_60) < 1.17549435E-38 ? 0.0 : temp_60) > 0.0)
            {{
                temp_65 = temp_7 * temp_7;
                temp_66 = 1.0 / max(abs(temp_59), max(abs(temp_58), abs(temp_57)));
                temp_67 = {sample};
                weight += temp_60;
                total = fma(vec3(temp_60), temp_67, total);
            }}
        }}
        temp_72 = weight;
        temp_74 = total.x;
        temp_75 = total.y;
        temp_73 = total.z;
    }}
""" + text[end:]


def spherical_mask(text):
    # Four directional samples of a spherical 2D mask. Preserve the
    # original atan polynomial, quadrant, channel weights and recurrence.
    # The normalized direction has finite components in [-1,1], so the
    # translated large/infinite-argument library paths are redundant.
    start = text.index("void fun1(")
    text = text[:start] + text[text.index("void main()", start):]
    start = text.index("        temp_65 =")
    end = text.index("        temp_96 =", start)
    polynomial = re.search(r"^ +temp_90 = (.*);$", text, re.M)[1]
    text = text[:start] + f"""        temp_76 = sqrt(max(0.0, temp_61));
        precise float ax = abs(temp_63);
        precise float ay = abs(temp_64);
        precise float hi = max(ax, ay);
        temp_87 = hi > 0.0 ? min(ax, ay) / hi : 0.0;
        temp_89 = temp_87 * temp_87;
        temp_90 = {polynomial};
        precise float azimuth = ay > ax ? 1.57079637 - temp_90 : temp_90;
        azimuth = floatBitsToInt(temp_63) < 0 ? 3.14159274 - azimuth : azimuth;
        temp_95 = intBitsToFloat(floatBitsToInt(azimuth) | (floatBitsToInt(temp_64) & 0x80000000));
""" + text[end:]
    start = text.index("    temp_51 = 1;")
    text = text[:start] + """    precise float distance = sqrt(temp_47);
    precise vec3 delta = vec3(temp_39, temp_44, temp_45) * inversesqrt(temp_47);
""" + text[start:]
    text = text.replace("min(sqrt(temp_47),", "min(distance,")
    for index, axis in zip((39, 44, 45), "xyz"):
        text = text.replace(f"temp_{index} * inversesqrt(temp_47)", f"delta.{axis}")
    return text


def schedule_environment(text):
    # Delay the second material color and packed material flags until
    # their first use. All six cubemap samples and arithmetic stay intact.
    for first, last, consumer in ((27, 30, 60), (31, 31, 64)):
        start = text.index(f"    temp_{first} =")
        end = text.index("\n", text.index(f"    temp_{last} =", start)) + 1
        block = text[start:end]
        text = text[:start] + text[end:]
        start = text.index(f"    temp_{consumer} =")
        text = text[:start] + block + text[start:]
    return text


def exposure_histogram(text):
    # The first group barrier has initialized the shared count and bin
    # bounds. Bin zero is excluded, as in the stock reduction. Broadcast
    # from fully participating lanes with zero as the sum identity.
    # On the 32-lane Maxwell subgroup, consecutive local X IDs are bins
    # in increasing order. First/last set bits give the extrema.
    start = text.index("    if (!(!temp_89))")
    end = text.index("    barrier();", start)
    reduction = """    uint index = gl_LocalInvocationID.x;
    uint count = index != 0u ? cp_s0.data[index] : 0u;
    uint valid = unpackUint2x32(ballotARB(count != 0u)).x;
    if (valid != 0u)
    {
        uint low = readInvocationARB(index, uint(findLSB(valid)));
        uint high = readInvocationARB(index, uint(findMSB(valid)));
        uint total = 0u;
"""
    # Constant, subgroup-uniform broadcast indices. Only a single lane
    # publishes the three integer reductions; the next group barrier and
    # the percentile scan, adaptation and image stores remain unchanged.
    for lane in range(32):
        reduction += f"        total += readInvocationARB(count, {lane}u);\n"
    return text[:start] + reduction + """        if (gl_SubGroupInvocationARB == 0u)
        {
            atomicMin(shared_memory[2], low);
            atomicMax(shared_memory[1], high);
            atomicAdd(shared_memory[0], total);
        }
    }
""" + text[end:]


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


def projected_mask(text):
    # The first discard terminates the invocation. The following translated
    # guard cannot write any surviving fragment, so remove its dead export.
    pattern = (r"(    if \(temp_12\)\n    \{\n        discard;\n    \}\n)"
               r"    if \(temp_12\)\n    \{\n"
               r"(?:        out_attr0\.\w = intBitsToFloat\(undef\);\n){4}"
               r"        return;\n    \}\n")
    text, count = re.subn(pattern, r"\1", text)
    if count != 1:
        raise ValueError("Unexpected projected mask discard")
    return text


def compact_post_mask(text):
    # Both do-while loops enter with a nonzero bitset and repeat only
    # while bits remain. findLSB can never return -1, so its break and
    # the translated merge for that exit are unreachable in both loops.
    if digest(text) != "3165e19fc33b2ee8":
        raise ValueError("Unexpected clustered mask layout")
    for first, last in (("temp_106 = !", "temp_110 = int"),
                        ("temp_132 = !", "temp_145 = int")):
        start = text.index(first)
        text = text[:start] + text[text.index(last, start):]
    for flag, indent in ((132, 16), (106, 8)):
        start = text.index(f"\n{' ' * indent}if (!temp_{flag})")
        end = text.index("\n" + " " * (indent - 4) + "}", start)
        text = text[:start] + text[end:]

    # Decode the packed normal only for occupied cells. Leave both
    # implicit-derivative texture reads above the divergent branch.
    start = text.index("    temp_21 = uint")
    end = text.index("    temp_44 =")
    body = text[start:end]
    text = text[:start] + text[end:]
    pos = text.index("        temp_56 = 1.0;")
    return clean(text[:pos] + "".join("    " + line for line in body.splitlines(True)) + text[pos:])


def tune_post_mask(text):
    base = schedule_pure_runs(clean(prune_cycles(post_mask_loop(text))))
    return compact_post_mask(base)


def focused_blur(text):
    # At zero radius all 22 explicit LOD samples coincide at mip zero.
    # Keep the clamped alpha and the complete kernel everywhere else.
    start = text.index("    temp_4 =")
    return text[:start] + (
        "    if (temp_3 == 0.0)\n"
        "    {\n"
        "        out_attr0 = vec4(temp_2.xyz, temp_3);\n"
        "        return;\n"
        "    }\n"
    ) + text[start:]


def stock_overrides(folder, selected=None):
    for key, expected, transform in (
        ("e722a85d4fba8e3b", "9367b3c4372088f1", focused_blur),
        ("b379732fd2d58b51", "91bb130598b42f7d", tune_post_mask),
        ("56298d779c82cf9f", "3609e598f6c3834d", post_neighbor_minimum),
        ("e8c6740ddc1bbd9e", "be7cc71045bcfa17", post_accumulator_inputs),
        ("ab3eb3a6cadd4881", "387e0f8e94ee88fe", projected_mask),
    ):
        if selected is not None and key not in selected:
            continue
        text = source(folder, key, expected)
        if text is not None:
            yield key, transform(text)


def collapse_deferred_taps(text):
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
    return "\n".join(lines)


def centered_deferred(text):
    return unshadowed_lights(shadow_bias(collapse_deferred_taps(text), "fp_c7.data[3].z"))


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


def temporal_motion(text):
    lines = text.splitlines()
    fetch = re.compile(r'    temp_(\d+) = texture\(fp_t_tcb_([E8]), (vec2\(.*\))\)\.x;')
    samples = {int(m[1]): (i, m[2], m[3]) for i, line in enumerate(lines) if (m := fetch.fullmatch(line))}
    if list(samples) != [5, 8, 10, 11, 12, 20, 21, 22, 23, 24]:
        raise ValueError('Unexpected temporal footprint')
    motion = next(i for i, line in enumerate(lines) if 'temp_17 = texture(fp_t_tcb_C,' in line)
    lines[motion] = f'    temp_17 = texture(fp_t_tcb_C, {samples[5][2]}).xy;'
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
            yield 'spcf:fast', key, fast
            if deferred:
                # Preserve indoor reflection probes and local lights on secondary
                # deferred shaders instead of folding both lists to global sky IBL.
                perf = (performance_two(collapse_deferred_taps(text)) if key == DEFERRED
                        else local_specular(clean(centered_deferred(text)), key))
            else:
                perf = sharp
            yield 'spcf:perf2', key, tune_perf2_lighting(perf, key)
    for key, expected in (('50461cd65da128e6', 'd583ead0d86ec259'), ('1488323d7dc360f7', '25d39c3cd530fa05')):
        text = source(folder, key, expected)
        if text is not None:
            output = re.findall(r'^layout \(location = 0\) out vec4 out_attr0;$', text, re.M)
            if len(output) != 1:
                raise ValueError('Unexpected contact shadow mask output')
            yield 'cshadow:off', key, '#version 450\n\n' + output[0] + '\n\nvoid main()\n{\n    out_attr0 = vec4(1.0);\n}\n'
    text = source(folder, TEMPORAL, 'f1fedb0fd2e15baf')
    if text is not None:
        yield 'temporal:fast', TEMPORAL, temporal_motion(text)
    key = 'b6726be4afc44691'
    text = source(folder, key, 'f5559948917c5d2f')
    if text is not None:
        yield 'ao:3tap', key, three_tap_ao(text)


def base_variants(folder):
    yield from observed_variants(folder)
    yield from centered_variants(folder)
    yield from extra_variants(folder)
    yield from compute_variants(folder)
    for option, key, text in standard_variants(folder):
        if option == "spcf:ultra":
            text = local_specular(clean(text), key)
            if key == DEFERRED:
                text = shared_deferred_cascades(compact_hot_deferred(clean(text)))
            elif key in ("5743b0078253f3ed", "57293ab4de10f6a9"):
                text = compact_hot_forward(clean(text), key)
            if key in GLOBAL_FORWARD_KEYS:
                text = slim_forward(clean(text), key)
            if key in ("5743b0078253f3ed", "57293ab4de10f6a9"):
                text = compact_global_forward(clean(text), key)
        elif option == "gbuf:fast":
            text = compact_normal(text, key)
            if key == "4667d1ae128f4173":
                text = hot_material(text)
            elif key == "445a848a654aa02a":
                text = compact_cutout_normal(text)
            elif key == "205fa2418b443bb4":
                text = compact_layered_material(text)
            elif key in ("41b4df634989248b", "52843aad17b9608c"):
                text = compact_two_sided_normal(text, key)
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


# Ultra already removed the translucent local shadows. Neither compute
# kernel samples shadow maps. Reuse their exact compiled replacements.
SHARED_ULTRA = frozenset({
    "35d12d6f98fa05e2", "40c4254d76fd350e", "a0c632d8b5fa925b",
})
OBSERVED_FORWARD = {
    "0c336e6a777b8ed1": "64fb2c49e1094e54",
    "0f1ec9b811fad0e7": "fbd1e9920bd3d061",
    "314e0925c3cc02b3": "38cd6913b4474633",
    "3e4143402a7f7b67": "591ffe7c52370644",
    "42b4229ff5849ba5": "ff7c0ffa01d196de",
    "4c8a48999b6c0ddf": "ce8cf408ae59c5ca",
    "7b4fa7aed40bd440": "05779beeabeec7f0",
    "7ee300c949d65743": "736d6ba1e87934c9",
    "8d5ad99eaf2ef8c7": "793c521b621cf636",
    "8fe0b75908257156": "a32dc4d6cbdc43aa",
    "995d0ce83e0ce507": "4797a75beb77800d",
    "a6d9e5bc40231f6d": "ff3221743892d1a2",
    "e836fe8897353491": "ed07cc55ed0d8a73",
    "eb03c921e6de88b4": "0bf15070a2646bc9",
}
FIXED_SHADOW = "8e4f802ce709c347"
NOSHADOW_KEYS = SHARED_ULTRA | OBSERVED_FORWARD.keys() | {FIXED_SHADOW} | frozenset("""
02b3b55f6d9e741d 0487607fe4e245fd 0596a4eec56156bf 05aee3738d12f9a6
0a08da44b6e9c1d1 0c9e789a31b5806d 0d8d04152be13d23 0ec8a0fa5e184525
10f9da812b46b192 121ce9f3bf808680 173d95cb07426281 1ae0f907dbcbb074
1cf7314948c01920 1e9532f71674cc6f 1eb211a364c3cb36 21b8e88a14f3cddd
21d81e8364887eab 24699b66de138d7d 26c052f6c13954c6 2a22cc163c50de12
2be9b9ae18c61df3 2c199db912000007 2da2960aa8af49a5 2e6bb6f98130db22
30bb9ff1239165c3 324e9b3f2aa198d5 3612630a4b8c8340 3cedf437611e5166
400a2fe80bff7dbd 41038ea4412f7874 448eb75023bcdd64 449b25bb9b00124a
483e0c58e2da6484 4d34eaf797fbaa40 4de012592b396928 4ec5340bf6475aa3
520058c892824bfe 5223fb843ffc10f6 5225a44bf0f0940d 52e82d702676a142
57293ab4de10f6a9 5743b0078253f3ed 57c57b3bcfb86dc6 5a58439ca7b47135
5d2e3e3ccfabc61b 6172203ad9ef33ed 627575edc3053dea 64b2e105893f7957
67b0c9f35cc41cef 6f77f88c9d78a858 6f81a3c385b06385 6fda10a420a7d387
72daafc48311f12e 7301444e097ecb43 752aa77310a55d24 7710736df3c818ae
78407ac43f84f138 785f7f20590192e9 79c48e9271e0d021 7b5d430024781f8b
7e652bbcf81700c5 7fa48d78680a43df 8869d05d79897d9b 88d7f48d93663021
89e147e3d5c1c7b6 8ada3de5228949d5 8b75b73df44e43ab 8bc7ee14379a00bf
8c9dac3ec6fac2e6 8ccdb928dc490123 8d5ae7dde91e8ef1 8e8b24cd2c3adc36
8eeb9185e1ab1c3d 91cfdc8ca04ef7a6 91f03b4327cd56e9 92930bf0c7b1e435
92be47cdff27073d 938f32241e72ff47 9910617e18de306c 996c04eebfc2b76d
999561bfaa6fb7a9 9ceda86357e4e889 9d2140939b90f96c 9d2b8bfb5e508dea
a2b5a2a920de8ca2 a308a42aefb1f89a a61f7fb79108e0f5 a659d64c3f806c82
a84dfa51840e36a2 aa26247dcf763fa1 ad9be1ba9046ebf7 aeece719945fa076
b09de2867532bb4c b5e78c44aefa26bc bba93839bca5544e bd87892a84b93a85
c461c40d210cca38 c681b47869222f43 c695d8b6435d5e8f c94416280842b49d
c953d0fdf174c780 ca7d120d3d11bacc d3ed7186284839cb d5437dda17e458c8
d553fb5218b7ef65 d65c7ba41be4484e d6b987ec001943e0 d6d03328e7bf4099
d9add3f9997d9133 dabffe664b0422b2 db904c5028896338 ddc25bcb67fbe487
e11d687b5044e60a e24582bb52a83e04 e3969752136117b4 e4428231ce43e616
e496014da6497fad e6e1eac0e6e196fb ebfea7314ef872c8 edb80487bd3ffafc
ee8dbf76da432296 f0b62b263d02fc24 f1e07186714124c0 f531eeb22a10de0c
f67768000f2763b2 f68b999ed97265f5 f987d7c120c7cab5 fb29ebca76e7d905
fb8341f479d09c0a fbd426582a7325d6 fcff55dc68ca74ce
""".split())


SHADOW_SAMPLE = re.compile(
    r"^\s*(temp_\d+) = texture\(sampler2D\(uvec2\(floatBitsToUint\((.*?)\), 0u\)\), .*\)\.x;$",
    re.M,
)


def unshadowed_environment(text):
    # Work on the known cleaned Ultra derivative. The cascade selection and
    # shadow bias are dead. Drop the two scrolling projected shadow masks,
    # retaining exposure (also used by local lights) and screen visibility.
    if digest(text) != "0dbe791598fd3704":
        raise ValueError("Unexpected deferred lighting layout")
    lines = text.splitlines(True)

    def at(prefix):
        return next(i for i, line in enumerate(lines) if line.lstrip().startswith(prefix))

    # Use the original global diffuse and glossy samples at full weight.
    # With no local probes the log-space blend is just max(sample, floor).
    # Keep the original reflection vector, roughness LOD and AO lookup.
    probes = [lines[at(f"temp_{n} = textureLod")][4:] for n in (1618, 1619)]
    lines[at("temp_1602 ="):at("temp_1631 =")] = [
        "    temp_1616 = 1.0;\n", "    temp_1617 = 1.0;\n", *probes]
    del lines[at("temp_1517 ="):at("temp_1600 =")]
    lines[at("temp_772 =")] = "    temp_772 = min(1.0, temp_722.z);\n"
    lines[at("if (!(0.0 != fp_c4"):at("temp_719 =")] = [lines[at("temp_711 =")]]
    del lines[at("if (temp_82 <"):at("temp_674 =")]
    del lines[at("int width ="):at("precise float temp_30;")]
    text = "".join(lines)
    for n, sample in enumerate(("1618.z", "1618.x", "1618.y", "1619.x", "1619.y", "1619.z"), 1621):
        text = text.replace(f"exp2(temp_1627 * temp_{n})", f"max(temp_{sample}, 0.001)")
    return clean(text)


def unshadowed_cascades(text, key, original):
    # The Ultra variant already removes the local point and spot shadows.
    # Its main deferred shader uses one shared directional projection loop.
    if key == FIXED_SHADOW:
        return fixed_filter(original, True)
    if key == DEFERRED:
        begin = text.index("    temp_569 = 0.0;\n    for (int shadowPass")
        end = text.index("    temp_672 =", begin)
        base = schedule_pure_runs(clean(prune_cycles(
            text[:begin] + "    temp_569 = 1.0;\n" + text[end:])), 1)
        return schedule_pure_runs(unshadowed_environment(clean(base)), 3)

    # Restrict changes to known directional handles. The original forward
    # Poisson footprint identifies the character shadow handle, even when
    # it is read from a temporary rather than a constant buffer directly.
    handles = (r"fp_c7\.data\[(?:3\]\.z|[45]\]\.[xz])" if key in CENTERED_DEFERRED else
               r"fp_c6\.data\[[12]\]\.[xz]|cascadeHandle|fp_c14\.data\[7[23]\]\.[xz]")
    character = {match[2] for line in original.splitlines()
                 if "fp_c16.data[4].x" in line and (match := SHADOW_SAMPLE.fullmatch(line))}
    samples = {name for name, handle in SHADOW_SAMPLE.findall(text)
               if re.fullmatch(handles, handle) or handle in character}
    definitions = {}
    for name, value in re.findall(r"^\s*(temp_\d+) = (.*);$", text, re.M):
        definitions.setdefault(name, []).append(value)
    if not samples or any(len(definitions[name]) != 1 for name in samples):
        raise ValueError(f"Unexpected shadow samples for {key}")

    if key in ("e3969752136117b4", "400a2fe80bff7dbd"):
        # These layouts merge depth with a zero sentinel. Preserve the merge
        # and its other inputs, while providing fully distant shadow depth
        # and full visibility for the direct shadow comparisons.
        lines = text.splitlines()
        for i, line in enumerate(lines):
            if (match := SHADOW_SAMPLE.fullmatch(line)) and match[1] in samples:
                lines[i] = line.split(" = ")[0] + " = 1.0;"
                continue
            for name in sorted(samples.intersection(re.findall(r"\btemp_\d+\b", line))):
                line = re.sub(rf"\b{name} >= temp_\d+\b", "true", line)
            lines[i] = line
        return clean(prune_cycles("\n".join(lines)))

    # Propagate pure depth copies, including joins whose every input is
    # sampled shadow depth. Only the full-visibility comparison may consume
    # these values. Other samplers, materials, and outputs remain intact.
    aliases = samples.copy()
    while True:
        copies = {name for name, values in definitions.items() if set(values) <= aliases}
        if copies <= aliases:
            break
        aliases.update(copies)
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if (match := re.match(r"^\s*(temp_\d+) = ", line)) and match[1] in aliases:
            continue
        if re.fullmatch(r" +(?:precise )?\w+ (temp_\d+);", line):
            continue
        for name in sorted(aliases.intersection(re.findall(r"\btemp_\d+\b", line))):
            line, count = re.subn(rf"\b{name} >= temp_\d+\b", "true", line)
            if not count or re.search(rf"\b{name}\b", line):
                raise ValueError(f"Unexpected shadow depth use for {key}")
        lines[i] = line
    result = clean(prune_cycles("\n".join(lines)))
    if samples.intersection(name for name, _ in SHADOW_SAMPLE.findall(result)):
        raise ValueError(f"Remaining shadow samples for {key}")
    if key == "e496014da6497fad":
        # Drop the now unused shadow size query and cascade selector.
        start = result.index("    int width = textureSize")
        end = result.index("\n", result.index("    float extraBias =", start))
        result = result[:start] + result[end + 1:]
        start = result.index("    int cascadeIndex =")
        result = result[:start] + result[result.index("    temp_103 =", start):]
    return result


def half_gaussian(text, pairs):
    # Keep odd offsets on both sides. Scale to the full kernel's gain even
    # when the runtime weights are unnormalized. Preserve the final mask.
    weights = [f"fp_c3.data[{10 + i // 4}].{'xyzw'[i % 4]}" for i in range(pairs)]
    center = "fp_c3.data[1].y"
    lines = [f"    float blur = temp_2 * {center};"]
    for i in range(0, pairs, 2):
        lines.append(f"    blur = fma(temp_{3 + 2*i} + temp_{4 + 2*i}, {weights[i]}, blur);")
    lines.extend([
        f"    float kept = {center} + 2.0 * ({' + '.join(weights[::2])});",
        f"    float fullWeight = kept + 2.0 * ({' + '.join(weights[1::2])});",
        "    blur = kept > 0.0 ? blur * (fullWeight / kept) : temp_2 * fullWeight;",
    ])
    start = text.index("    out_attr0.w =")
    first = text.index("fma(", start)
    end = text.index(" * fp_c3.data[1].w", first)
    return text[:start] + "\n".join(lines) + "\n" + text[start:first] + "blur" + text[end:]


def post_variants(folder):
    for key, expected, left, right in (
        ("fa399bea470896c7", "45dc6dc69ebf4e5d", 13, 19),
        ("c3ff632815c1f73d", "80ee062af431accd", 14, 15),
    ):
        text = source(folder, key, expected)
        if text is None:
            continue
        # Each side includes the center once. Reuse the original depth
        # weights and let clean() discard all unreferenced fetches.
        prefix = text[:text.index("    out_attr0.x =")]
        # Only the horizontal pass forwards depth to the next pass.
        vertical = key == "fa399bea470896c7"
        green = "1.0" if vertical else "temp_4"
        visibility = "vec4(1.0)" if vertical else "vec4(1.0, temp_4, 1.0, 1.0)"
        yield "ao:3tap", key, prefix + (
            f"    float ao = (fma(temp_5.x, temp_{left}, temp_3) + fma(temp_6.x, temp_{right}, temp_3))"
            f" / ((temp_{left} + 1.0) + (temp_{right} + 1.0));\n"
            f"    out_attr0 = vec4(ao, {green}, 1.0, 1.0);\n}}\n")
        yield "ao:off", key, prefix + f"    out_attr0 = {visibility};\n}}\n"

    for key, expected, pairs in (
        ("08f389f56aefd015", "1eee782308a60d23", 16),
        ("9679185ab778b1de", "9effc8b3426dcc07", 12),
    ):
        text = source(folder, key, expected)
        if text is not None:
            yield "dof:fast", key, half_gaussian(text, pairs)

    key = "e8c6740ddc1bbd9e"
    text = source(folder, key, "be7cc71045bcfa17")
    if text is not None:
        # Use the same RGBA as the stationary branch. For moving pixels keep
        # the game's velocity limit, jitter, depth rejection and accepted count.
        yield "mblur:off", key, text[:text.index("    temp_6 =")] + (
            "    out_attr0 = temp_5;\n}\n")
        prefix = text[:text.index("    temp_43 =")].replace(
            "floatBitsToInt(fp_c3.data[0].x) + -1", "4")
        yield "mblur:fast", key, prefix + """    vec4 total = temp_5;
    float count = 1.0;
    if (floatBitsToInt(fp_c3.data[0].x) > 1)
    {
        for (int i = 1; i <= 4; ++i)
        {
            vec2 uv = fma(vec2(temp_40, temp_41), vec2(float(i) + (temp_42 - 0.5)), in_attr0.xy);
            if (texture(fp_t_tcb_C, uv).x < temp_10)
            {
                total += texture(fp_t_tcb_8, uv);
                count += 1.0;
            }
        }
    }
    out_attr0 = total * (1.0 / count);
}
"""

    key = "e722a85d4fba8e3b"
    text = source(folder, key, "9367b3c4372088f1")
    if text is not None:
        # Keep the nonnegative circle of confusion in alpha in both modes.
        yield "dof:off", key, text[:text.index("    temp_4 =")] + (
            "    out_attr0 = vec4(temp_2.xyz, temp_3);\n}\n")
        text = focused_blur(text)
        ring = " + ".join(f"temp_{i}" for i in (8, 9, 10, 13, 15, 16, 17))
        yield "dof:fast", key, text[:text.index("    temp_18 =")] + (
            f"    out_attr0 = vec4((temp_2.xyz + {ring}) * 0.125, temp_3);\n}}\n")

    key = "56298d779c82cf9f"
    text = source(folder, key, "3609e598f6c3834d")
    if text is not None:
        # Preserve the material gate, nearest surface, depth and normal
        # gradients and color blend. Estimate only the final coverage vote
        # from the four axial neighbors, doubling each vote's weight.
        text = post_neighbor_minimum(text)
        votes = " +\n            ".join(
            f"(temp_{i} * 255.0 > temp_300 ? 2.0 : 0.0)" for i in (292, 294, 296, 298))
        yield "mfilter:fast", key, (text[:text.index("        temp_301 =")] +
                                    f"        temp_315 = {votes};\n" +
                                    text[text.index("        temp_287 = (temp_315"):])

    key = "d4e84b6359bf842b"
    text = source(folder, key, "6b5e98db8fc81aeb")
    if text is not None:
        # The cube direction is divided by its largest absolute component.
        # A prior unit-length normalization cancels. Keep both HSV grades
        # and their tie predicates, using extrema instead of arithmetic selects.
        text = text[:text.index("    temp_17 =")] + (
            "    temp_18 = temp_15;\n    temp_19 = temp_14;\n    temp_20 = temp_16;\n"
        ) + text[text.index("    temp_21 ="):]
        for dest, op, a, b in (
            (28, "max", 24, 25), (30, "min", 24, 25), (31, "min", 23, 28), (32, "max", 23, 28),
            (46, "max", 42, 43), (48, "min", 42, 43), (49, "min", 45, 46), (50, "max", 45, 46),
        ):
            text = re.sub(rf"(?m)^    temp_{dest} = .*;$",
                          f"    temp_{dest} = {op}(temp_{a}, temp_{b});", text)
        yield "fog:fast", key, text



def clustered_masks(text):
    # One 256-thread group per cell. Each active lane contributes two
    # arbitrary flag words. OR is associative, so merge directly in shared
    # memory instead of gathering 32 values per word in every active lane.
    lights = """                uint block = gl_LocalInvocationID.x >> 5;
                uint lane = gl_LocalInvocationID.x & 31u;
                uint first = floatBitsToUint(temp_80);
                uint second = floatBitsToUint(temp_81);
                atomicOr(shared_memory[26], (first << block) | (second << (block + 8u)));
                dmsh_tg_fence();
                atomicOr(shared_memory[9u + block], first << lane);
                dmsh_tg_fence();
                atomicOr(shared_memory[17u + block], second << lane);
"""
    # The other two tests contribute one bit per lane. The active ballot
    # is already their OR on Maxwell (one linear 32-thread warp).
    volumes = """            uint block = gl_LocalInvocationID.x >> 5;
            uint hits = unpackUint2x32(ballotARB(true)).x;
            if (int(gl_SubGroupInvocationARB) == findMSB(hits))
            {
                atomicOr(shared_memory[25], 1u << block);
                dmsh_tg_fence();
                atomicOr(shared_memory[1u + block], hits);
            }
"""
    probes = """            uint hits = unpackUint2x32(ballotARB(true)).x;
            if (int(gl_SubGroupInvocationARB) == findMSB(hits))
            {
                atomicOr(shared_memory[0], hits);
            }
"""
    for first, last, body in ((96, 368, lights), (371, 643, lights),
                              (650, 787, volumes), (801, 869, probes)):
        start = text.rindex("\n", 0, text.index(f"temp_{first} =")) + 1
        end = text.index("\n", text.index("}", text.index(f"temp_{last} ="))) + 1
        text = text[:start] + body + text[end:]
    if text.count("atomicOr(") != 9 or "readInvocationARB(" in text:
        raise ValueError("Unexpected clustered mask reduction")
    return clean(text)


def global_deferred_probes(text):
    # As in unshadowed_environment, keep screen visibility and both local
    # light scans. Remove dead cascade selection and projected shadow masks.
    if digest(text) != "221f92dbb3e490c1":
        raise ValueError("Unexpected unshadowed deferred layout")
    lines = text.splitlines(True)

    def at(prefix):
        return next(i for i, line in enumerate(lines) if line.lstrip().startswith(prefix))

    # Retain the original glossy and diffuse directions, LOD and AO.
    # With unit global weight the log-space blend reduces to its floor.
    samples = [lines[at(f"temp_{n} = textureLod")][4:] for n in (1683, 1684)]
    lines[at("temp_1667 ="):at("temp_1693 =")] = [
        "    temp_1681 = 1.0;\n", "    temp_1682 = 1.0;\n", *samples]
    del lines[at("temp_1582 ="):at("temp_1665 =")]
    lines[at("temp_817 =")] = "    temp_817 = min(1.0, temp_767.z);\n"
    del lines[at("if (!(0.0 != fp_c4"):at("temp_760 =")]
    del lines[at("temp_131 ="):at("temp_713 =")]
    del lines[at("int width ="):at("precise float temp_30;")]
    text = "".join(lines)
    for n, sample in enumerate(("1683.z", "1683.y", "1683.x", "1684.x", "1684.y", "1684.z"), 1686):
        text = text.replace(f"exp2(temp_1692 * temp_{n})", f"max(temp_{sample}, 0.001)")
    return clean(text)


def fixed_filter(text, unshadowed):
    # Three 25-tap kernels and six 5-tap kernels, including transition bands.
    # Keep the original visibility comparisons and normalization.
    lines = text.splitlines()
    taps = {}
    for i, line in enumerate(lines):
        match = re.fullmatch(r' *(temp_\d+) = texture\((fp_t_tcb_(?:1E|20|22|24|26)), vec2\((.*)\)\)\.x;', line)
        if not match:
            continue
        name, sampler, coords = match.groups()
        axes = arguments(coords)
        if len(axes) != 2 or not all(axis.startswith('fma(') for axis in axes):
            raise ValueError("Unexpected shadow coordinates")
        x, y = (arguments(axis[4:-1])[-1] for axis in axes)
        group = taps.setdefault((sampler, x, y), [])
        value = group[0] if group else f"texture({sampler}, vec2({x}, {y})).x"
        group.append(name)
        lines[i] = line.partition(' = ')[0] + ' = ' + ('1.0' if unshadowed else value) + ';'
    if sorted(map(len, taps.values())) != [5] * 6 + [25] * 3:
        raise ValueError("Unexpected fixed shadow kernels")
    result = "\n".join(lines)
    if unshadowed:
        names = "|".join(name for group in taps.values() for name in group)
        result, count = re.subn(rf"\b(?:{names}) >= temp_\d+\b", "true", result)
        if count != 105:
            raise ValueError("Unexpected fixed shadow comparisons")
    return clean(prune_cycles(result))


def observed_variants(folder):
    for key, expected in OBSERVED_FORWARD.items():
        text = source(folder, key, expected)
        if text is not None:
            yield "spcf:ultra", key, slim_forward(clean(ultra_forward(forward(text))), key)
    text = source(folder, FIXED_SHADOW, "f61a036e25a1324a")
    if text is not None:
        yield "spcf:ultra", FIXED_SHADOW, fixed_filter(text, False)


def variants(folder):
    yield from post_variants(folder)
    for option, key, text in base_variants(folder):
        if option == "spcf:ultra":
            if key in SHARED_ULTRA:
                yield "spcf:noshadow", key, text
            elif key in NOSHADOW_KEYS:
                # The underlying translation was checked by base_variants.
                with gzip.open(folder / (key + ".glsl.gz"), "rt", encoding="utf-8") as stream:
                    original = stream.read()
                result = unshadowed_cascades(clean(text), key, original)
                if key == "1eb211a364c3cb36":
                    result = global_deferred_probes(clean(result))
                yield "spcf:noshadow", key, result
            if key == DEFERRED:
                text = schedule_pure_runs(clean(text), 2)
        yield option, key, text


def compute_variants(folder):
    key = "35d12d6f98fa05e2"
    text = source(folder, key, "a950ce7b04bb6823")
    if text is not None:
        yield "spcf:ultra", key, clustered_masks(text)

    diffuse = "c683452aca957fc6"
    diffuse_text = source(folder, diffuse, "f53748e3b6d22b10")
    specular = "8f207704e19fce85"
    specular_text = source(folder, specular, "70b1fa0201c88fd3")
    for option, samples, ggx in (("ibl:full", 128, 128), ("ibl:fast", 64, 32)):
        if specular_text is not None:
            yield option, specular, specular_ibl(specular_text, ggx)
        if diffuse_text is not None:
            yield option, diffuse, diffuse_ibl(diffuse_text, samples)
    for key, expected, transform in (
        ("201664085efbfcce", "77e840ddf0e124c9", spherical_mask),
        ("ee2444c53652b5a0", "13f081962a6080b0", schedule_environment),
    ):
        text = source(folder, key, expected)
        if text is not None:
            replacement = transform(text)
            for option in ("ibl:full", "ibl:fast"):
                yield option, key, replacement
    key = "a0c632d8b5fa925b"
    text = source(folder, key, "74d23cb4c222a15d")
    if text is not None:
        yield "spcf:ultra", key, exposure_histogram(text)


def standard_variants(folder):
    for key, (expected, components) in GBUFFER.items():
        # Two-sided cutouts flip the normal on the back face.
        sign = {"4f9a3232e4e9a83c": "temp_20 * ",
                "41b4df634989248b": "temp_15 * ",
                "52843aad17b9608c": "temp_17 * "}.get(key, "")
        text = source(folder, key, expected)
        if text is not None:
            if key == "cfab9b4d4164ed12":
                # Both octahedral fold signs are overwritten before use on
                # negative Z. Drop their dead tangent-space dependencies.
                text = text.replace("temp_73 = temp_54;", "temp_73 = 0.0;")
                text = text.replace("temp_74 = temp_61;", "temp_74 = 0.0;")
            yield "gbuf:fast", key, geometric_normal(text, components, sign)
    for key, expected in GBUFFER_VERTEX.items():
        text = source(folder, key, expected)
        if text is not None:
            yield "gbuf:fast", key, schedule_gbuffer_vertex(text, key)
    for key, expected in SKINNED_VERTEX.items():
        text = source(folder, key, expected)
        if text is not None:
            yield "gbuf:fast", key, skinning_selectors(text)
    # The remaining centered presets share the same forward taps for this shader.
    key = "d3ed7186284839cb"
    text = source(folder, key, "09723651653b3838")
    if text is not None:
        text = forward(text)
        for preset in ("fast", "perf2"):
            yield "spcf:" + preset, key, text
        yield "spcf:ultra", key, ultra_forward(text)
    for key, expected in FORWARD.items():
        text = source(folder, key, expected)
        if text is None:
            continue
        text = forward(text)
        if key != "5743b0078253f3ed":  # Already mapped in perf2.
            yield "spcf:perf2", key, tune_perf2_lighting(perf2_forward(text), key)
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
        ("ao:off", "c283b5dd97822fe2", "08a11c642dca22b1", deinterleave_off),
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
    if len(rules) > 512:  # O2N_SHADER_SWAP_MAX
        raise ValueError("Shader swap table exceeds capacity")
    perf2 = {key for option, key, _ in rules if option == "@spcf:perf2"}
    ultra = {key for option, key, _ in rules if option == "@spcf:ultra"}
    noshadow = {key for option, key, _ in rules if option == "@spcf:noshadow"}
    if perf2 - ultra:
        raise ValueError(f"Missing spcf:ultra swaps for {sorted(perf2 - ultra)}")
    if noshadow != NOSHADOW_KEYS or noshadow != ultra:
        raise ValueError("Incomplete No Shadows lighting swaps")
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
