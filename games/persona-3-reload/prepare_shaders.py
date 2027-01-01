"""Rebuild local shader replacements from hash-pinned P3R translations.

All ranges refer to zero-based source lines, with exclusive ends. The input
digest pins both that layout and the translator's temporary allocation.
"""

import argparse
import ast
import gzip
import hashlib
from pathlib import Path
import re


PROFILE = Path(__file__).resolve().parent
TEMP = r"temp_(\d+)"
BUFFER = r"fp_s(\d+)\.data\[(?:int\(uint\((.*?)\) >> 2\)|(\d+))\]"
READ = re.compile(r"(uintBitsToFloat|float|int)\(" + BUFFER + r"\)")


def digest(data):
    return hashlib.sha256(data).hexdigest()[:16]


def descriptor(slot):
    return f"floatBitsToUint(fp_c16.data[{slot}].x)"


def handle(texture, sampler):
    return f"uint handle = {descriptor(texture)} | {descriptor(sampler)};"


def native_helper():
    signature = "int LoadMultiNative(int a0, int a1)"
    return [signature + ";", "", signature, "{", "    precise float temp_0;",
            "    temp_0 = uintBitsToFloat(o2nLoad(uint(a1), uint(a0)));",
            "    return floatBitsToInt(temp_0);", "}"]


def material_helper():
    return ["// Resolve the material and lightmap addresses from the native descriptor table.",
            "uint materialWord(vec2 descriptor, int offset)", "{",
            "    uvec2 base = floatBitsToUint(descriptor);",
            "    uint address = base.x + uint(offset);",
            "    return o2nLoad(base.y + uint(address < base.x), address);", "}"]


def temp(index):
    return f"temp_{index}"


def vector(slot, first, result, offset, count=4, *, split=False, aligned=False, component=0):
    """Emit consecutive native word loads, preserving the two-word carry chain."""
    base = f"fp_c16.data[{slot}]"
    low = f"floatBitsToInt({base}.x)"
    high = f"floatBitsToInt({base}.y)"
    origin = f"floatBitsToUint({base}.x)"
    address, loads = [], []
    for lane in range(count):
        delta = component + lane * 4
        pointer = low
        compare = origin
        carry = ""
        if isinstance(offset, str):
            pointer = temp(first + len(address))
            address.append(f"{pointer} = {low} + {offset};")
            compare = f"uint({pointer})"
        else:
            delta += offset
        if compare != origin or split:
            carry = f" + ({compare} < {origin} ? 1 : 0)"
        if delta:
            part = temp(first + len(address))
            address.append(f"{part} = {pointer} + {delta};")
            if aligned:
                carry = ""
                compare = origin
            carry += f" + (uint({part}) < {compare} ? 1 : 0)"
            pointer = part
        loads.append(f"{temp(result + lane)} = LoadMultiNative({pointer}, {high}{carry});")
    return address + loads


def indirect(low, high, first, count=4):
    """Read a vector through an already computed address pair."""
    lines = []
    for lane in range(1, count):
        lines.append(f"{temp(first + lane - 1)} = {temp(low)} + {4 * lane};")
    for lane in range(count):
        pointer = temp(first + lane - 1) if lane else temp(low)
        carry = f" + (uint({pointer}) < uint({temp(low)}) ? 1 : 0)" if lane else ""
        lines.append(f"{temp(first + count - 1 + lane)} = LoadMultiNative({pointer}, {temp(high)}{carry});")
    return lines


def decals(lines):
    """Fold the three mask tests inside the nonzero decal branch."""
    flags = set()
    for i, line in enumerate(lines):
        mask = re.fullmatch(r" +(\w+) = \(temp_\d+ & [124]\) != 0;", line)
        if mask:
            flags.add(mask[1])
            lines[i] = ""
        guard = re.fullmatch(r"( +)if \((!?)(temp_\d+)\)", line)
        if guard and guard[3] in flags:
            end = lines.index(guard[1] + "}", i + 1)
            for j in range(i, end + 1):
                lines[j] = lines[j][4:] if not guard[2] and i + 2 <= j < end else ""


def fuse(lines, first, last):
    """Distribute intervening assignments across repeated tests of one predicate."""
    pad = " " * (len(lines[first]) - len(lines[first].lstrip()))
    test = lines[first].strip()
    opposite = test.replace("!", "") if "!" in test else test.replace("(", "(!", 1)
    yes, no = [], []
    i = first
    while i < last:
        if lines[i].strip() in (test, opposite):
            end = lines.index(pad + "}", i)
            branch = yes if lines[i].strip() == test else no
            branch.extend(lines[i + 2:end])
            i = end + 1
        else:
            yes.append("    " + lines[i])
            no.append("    " + lines[i])
            i += 1
    return lines[first:first + 2] + yes + [pad + "}", pad + "else", pad + "{"] + no + [pad + "}"]


def substitute(line, operands):
    """Bind storage reads to native loads in expression order."""
    values = iter(operands)

    def bind(match):
        value = temp(next(values))
        if match[0] == "%":
            return f"float(uint({value}))"
        return f"intBitsToFloat({value})" if match[0] == "@" else value

    return re.sub(r"[@%#]", bind, line)


class Patch:
    """Reassemble main from source spans and new operations.

    Each (first, delta) shifts temporary IDs starting at first to make
    room for native address calculations. Storage reads become placeholders
    for float (@), unsigned-to-float (%) or integer (#) operands. Only
    temporaries still referenced after pruning get declarations.
    """

    def __init__(self, source, shifts=(), *, material=False, mask=False, contact=False):
        self.lines = source.copy()
        self.body = []
        main = source.index("void main()")
        self.header = source[:main]
        self.types = {}
        if contact:
            self.header.pop()
        if shifts or material:
            start = next(i for i, s in enumerate(source) if "buffer _fp_s" in s)
            end = next(i for i in range(start, main) if source[i].startswith("layout (location"))
            del self.header[start:end]
            self.header[-1:] = (native_helper() if shifts else material_helper()) + [""]

        def move(index):
            return index + next((delta for first, delta in reversed(shifts) if first <= index), 0)

        def sampler(match):
            return f"samplerBuffer(uvec2({descriptor(int(match[1], 16) // 4)}, 0u))"

        def word(match):
            return f"materialWord(fp_c16.data[{2 + int(match[1])}].xy, {match[2]})"

        for i in range(main + 2, len(source)):
            line = source[i]
            declaration = re.fullmatch(r"    ((?:precise )?\w+) temp_(\d+);", line)
            if declaration:
                self.types[move(int(declaration[2]))] = declaration[1]
            if shifts:
                line = READ.sub(lambda m: {"uintBitsToFloat": "@", "int": "#", "float": "%"}[m[1]], line)
                line = re.sub(TEMP, lambda m: temp(move(int(m[1]))), line)
                line = re.sub(r"fp_t_cb16_([A-F0-9]+)", sampler, line)
            if material:
                line = re.sub(BUFFER, word, line)
            self.lines[i] = line
        if mask:
            decals(self.lines)

    def keep(self, *spans):
        """Append source slices in execution order, optionally changing nesting."""
        for span in spans:
            if isinstance(span, int):
                span = (span, span + 1)
            first, end, *shift = span
            self.add(shift[0] if shift else 0, [s for s in self.lines[first:end] if s])

    def add(self, level, *lines):
        for line in lines:
            if isinstance(line, list):
                self.add(level, *line)
            else:
                self.body.append("    " * level + line if level >= 0 else line[-4 * level:])

    def bind(self, index, level, *loads, replace=None):
        line = self.lines[index].strip()
        if replace:
            line = re.sub(TEMP, lambda m: replace.get(int(m[1]), m[0]), line)
        self.add(level, substitute(line, loads))

    def finish(self):
        used = sorted(set(map(int, re.findall(TEMP, "\n".join(self.body)))))
        declarations = [f"    {self.types.get(i, 'int')} {temp(i)};" for i in used]
        return self.header + ["void main()", "{"] + declarations + self.body


def statement(pattern, *indices):
    return pattern.format(*map(temp, indices))


def low_word(slot, result, offset):
    return f"{temp(result)} = {temp(offset)} + floatBitsToInt(fp_c16.data[{slot}].x);"


def high_word(slot, result, low, offset):
    carry = f"uint({temp(low)}) < uint({temp(offset)})"
    return f"{temp(result)} = floatBitsToInt(fp_c16.data[{slot}].y) + ({carry} ? 1 : 0);"


def sky_sample(x, y, z, lod):
    direction = statement("vec3({}, {}, {})", x, y, z)
    return f"precise vec3 other = textureLod(samplerCube(uvec2(handle, 0u)), {direction}, {temp(lod)}).xyz;"


def decal_sample(x, y):
    return f"precise vec4 decal = textureLod(sampler2D(uvec2(handle, 0u)), vec2({temp(x)}, {temp(y)}), 0.0);"


def light_flags(result, flags, factor, weight):
    def count(mask):
        return f"float(bitCount(floatBitsToUint({temp(flags)}) & {mask}u))"

    scale = f"fma({temp(factor)}, {temp(weight)}, -1.0)"
    return f"{temp(result)} = fma({count(15)}, {scale}, 1.0) * {count(240)};"


def coefficient(p, channel, captures, *loads):
    # Hoist the matching channel's irradiance from the original lighting expression.
    index = dict(R=1227, G=1230, B=1228)[channel] if captures else 1181
    expression = p.lines[index].replace("temp_458", "@")
    axis = "xyz"["RGB".index(channel)]
    end = expression.index(f" * fp_c4.data[187].{axis}")
    value = expression[expression.rindex("max(0.0,", 0, end):end]
    prefix = "precise float " if captures else ""
    return f"{prefix}capture{channel} = {substitute(value, loads)};"


def luminance(r, g, b):
    return f"fma({b}, 0.109999999, fma({r}, 0.300000012, {g} * 0.589999974))"


def stationary(result):
    tint = luminance(*(f"fp_c4.data[187].{axis}" for axis in "xyz"))
    return f"{temp(result)} = stationary ? {tint} * fp_c5.data[1].x : 0.0;"


def irradiance(p, captures):
    prefix = p.lines[1353 if captures else 1181].strip().split("sqrt(")[0]
    length = ("temp_333 + fma(temp_269, temp_269, temp_268 * temp_268)" if captures
              else "temp_473 + fma(temp_35, temp_35, temp_475)")
    tint = luminance(*(f"capture{c} * fp_c4.data[187].{a}" for c, a in zip("RGB", "xyz")))
    return f"{prefix}sqrt({length}) * {tint});"


def ao_fast(source):
    # Rotate the translated noise vector by quarter turns before applying
    # the projection's separate X/Y scales. Sample one intermediate radius.
    lines = source[:288] + [source[i] for i in (312, 313, 322, 328)]
    lines.append("    precise float visibility = 0.0001;")
    for dx, dy in ((52, 50), (49, -51), (-52, -50), (-49, 51)):
        for result, axis, origin in ((67, dx, 47), (68, dy, 48)):
            radius = "0.625" if axis > 0 else "-0.625"
            lines.append(f"    temp_{result} = fma(temp_{abs(axis)}, {radius}, temp_{origin});")
        lines.extend([source[306], *source[350:354]])
        lines.extend([
            "    temp_119 = 1.0 - clamp(fma(temp_93, temp_117, fma(temp_78, temp_118,",
            "        temp_87 * temp_116)) / fma(temp_117, temp_117, fma(temp_118, temp_118,",
            "        temp_116 * temp_116)), 0.0, 1.0);",
            "    visibility = fma(temp_119, temp_119, visibility);",
        ])
    return (lines + source[358:361] + source[385:390]
            + ["    temp_155 = visibility * 0.24999375;"] + source[391:])


def ao_off(source):
    return source[:47] + ["    // White means unoccluded in the scalar AO target.",
                          "    out_attr0 = vec4(1.0);", "}"]


def volume(source):
    return (source[:334] + source[349:354]
            + ["    // Finish independent material terms before loading the light volume."]
            + source[334:349] + source[354:])


def fog(source):
    return (source[:99] + ["    // Finish depth and opacity before the optional volumetric fog lookup."]
            + source[99:103] + source[104:107] + [source[121], source[103]] + source[107:121]
            + source[122:140] + [source[162]] + source[140:162] + source[163:])


def tile_depth(source):
    """Reduce depth bits directly into the four shared tile bounds."""
    # Unsigned min/max commute and the old atomic results are unused.
    # Keep the original active-lane predicates (including both midpoint
    # ties), empty-set sentinels, fences and workgroup barriers.
    p = Patch(source)
    p.keep((841, 874))
    p.add(2, "atomicMin(shared_memory[3], floatBitsToUint(temp_23));",
          "dmsh_tg_fence();",
          "atomicMax(shared_memory[2], floatBitsToUint(temp_23));")
    p.keep((1009, 1023))
    p.add(3, "atomicMin(shared_memory[1], floatBitsToUint(temp_23));")
    p.keep((1092, 1095))
    p.add(3, "dmsh_tg_fence();",
          "atomicMax(shared_memory[0], floatBitsToUint(temp_23));")
    p.keep((1165, len(source)))
    return p.finish()


def vector_motion_tile(source):
    """Keep each lane's four motion extrema words in one shared record."""
    lines = source.copy()
    lines[45] = "shared uvec4 tileExtrema[256];"
    shared_word = re.compile(r"shared_memory\[([^\]]+)\]")
    byte_address = re.compile(r"int\(uint\((temp_\d+)(?: \+ (\w+))?\) >> 2\)")

    def record_component(match):
        address = byte_address.fullmatch(match[1])
        if not address:
            raise ValueError("Unexpected motion tile address")
        offset = int(address[2] or "0", 0)
        peer, component = divmod(offset // 4, 4)
        record = "farRecord" if peer else "nearRecord"
        return f"{record}.{'xyzw'[component]}"

    # Each round reads its own record and one peer before updating its
    # own record. Both records were initialized in the preceding round.
    rounds = ((319, 320, 329, 128), (338, 339, 348, 64), (356, 357, 366, 32),
              (373, 375, 384, 16), (391, 393, 402, 8), (409, 411, 420, 4),
              (427, 429, 438, 2))
    for base, first, store, stride in rounds:
        address = re.search(TEMP, lines[base])[0]
        for i in range(first, store):
            lines[i] = shared_word.sub(record_component, lines[i])
        index = f"uint({address}) >> 4"
        lines[first] = (f"        uvec4 nearRecord = tileExtrema[{index}];\n"
                        f"        uvec4 farRecord = tileExtrema[({index}) + {stride}u];\n"
                        + lines[first])

    for first in (312, *(store for _, _, store, _ in rounds), 453):
        stores = lines[first:first + 4]
        pad = stores[0][:-len(stores[0].lstrip())]
        if first == 453:
            target = "uvec4 lastResult"
        else:
            address = re.search(TEMP, stores[0].split(" = ", 1)[0])[0]
            target = f"tileExtrema[(uint({address}) >> 4)]"
        values = [line.strip().split(" = ", 1)[1].removesuffix(";") for line in stores]
        lines[first:first + 4] = [f"{pad}{target} = uvec4({', '.join(values)});", "", "", ""]

    def final_pair_component(match):
        peer, component = divmod(int(match[1]), 4)
        record = "lastFar" if peer else "lastNear"
        return f"{record}.{'xyzw'[component]}"

    for i in range(446, 453):
        lines[i] = shared_word.sub(final_pair_component, lines[i])
    lines[446] = ("        uvec4 lastNear = tileExtrema[0];\n"
                  "        uvec4 lastFar = tileExtrema[1];\n" + lines[446])
    # Lane zero consumes the final record directly. Keep the fences and
    # the reduction's comparison, tie and floating-point evaluation order.
    for i in range(464, 468):
        lines[i] = shared_word.sub(lambda match: f"lastResult.{'xyzw'[int(match[1])]}", lines[i])
    lines[457:462] = [""] * 5
    lines[469] = "    }\n" + lines[469]
    return lines


def bounded_histogram(source):
    """Drop watchdog counters from the histogram's four fixed-trip loops."""
    # The pinned loops start at zero and increment by one. The two pixel
    # loops and the inner bin sum each take eight iterations, and the
    # outer bin sum takes four. Preserve the accumulation and fences.
    lines = source.copy()
    for init, end in ((227, 310), (243, 306), (320, 362), (333, 356)):
        match = re.fullmatch(r" +uint (o2n_rounds\d+) = 0u;", lines[init])
        if not match:
            raise ValueError("Missing histogram watchdog counter")
        guard = f" && ++{match[1]} < 1048576u"
        if guard not in lines[end]:
            raise ValueError("Missing histogram watchdog condition")
        lines[init] = ""
        lines[end] = lines[end].replace(guard, "")
    return lines


def radial(source):
    """Build a bounded box filter with the translated interface and radial falloff."""
    lines = source[:50]

    def emit(level, line):
        lines.append("    " * level + line)

    def precise(kind, name, value):
        emit(1, f"precise {kind} {name} = {value};")

    def sample(uv):
        return f"texture(sampler2D(uvec2(uint(handle), 0u)), {uv}).xyz"

    params = "fp_c5.data[0]"
    origin, viewport = "fp_c3.data[0]", "fp_c3.data[1]"
    emit(1, handle(2, 3).replace("uint ", "int ").replace("ToUint", "ToInt"))
    precise("vec2", "center", "gl_FragCoord.xy * fp_c4.data[132].zw")
    emit(1, f"int radius = max(0, int({params}.x));")
    emit(1, "// Keep small kernels intact. Sample larger boxes at equal-area cell centers.")
    emit(1, "int width = radius * 2 + 1;")
    emit(1, "int side = radius < 2 ? width : min(radius + 1, 7);")
    precise("float", "stepSize", "float(width) / float(side)")
    precise("vec2", "delta", "stepSize * fp_c4.data[130].zw")
    precise("vec2", "start", "fma(vec2(-0.5 * float(side - 1)), delta, center)")
    precise("vec3", "sum", "vec3(0.0)")
    emit(1, "int count = 0;")
    for level, axis, coord in ((1, "y", "v"), (2, "x", "u")):
        emit(level, f"for (int {axis} = 0; {axis} < side; ++{axis})")
        emit(level, "{")
        emit(level + 1, f"precise float {coord} = fma(float({axis}), delta.{axis}, start.{axis});")
        if axis == "y":
            emit(2, "if (v < 0.0 || v > 1.0)")
            emit(3, "continue;")
    emit(3, "if (u >= 0.0 && u <= 1.0)")
    emit(3, "{")
    emit(4, "sum += " + sample("vec2(u, v)") + ";")
    emit(4, "++count;")
    for level in (3, 2, 1):
        emit(level, "}")
    lines.append("")
    precise("vec2", "pixel", f"gl_FragCoord.xy - vec2(floatBitsToUint({viewport}.xy))")
    precise("vec2", "uv", f"fma(pixel * {viewport}.zw, {origin}.zw, {origin}.xy)")
    precise("vec3", "sharp", sample("uv"))
    precise("vec3", "blur", "count > 0 ? sum / float(count) : sharp")
    precise("vec2", "offset", f"fma(pixel, {viewport}.zw, vec2(-0.5))")
    distance = "sqrt(fma(offset.x, offset.x, offset.y * offset.y))"
    precise("float", "falloff", f"fma(-{distance}, 1.0 / {params}.y, 1.0)")
    precise("float", "scale", f"falloff * {params}.z")
    precise("float", "weight", "falloff > 9.99999975E-06 ? 1.0 - exp2(-scale * scale * 1.44269514) : 0.0")
    emit(1, "out_attr0 = vec4(max(vec3(0.0), fma(vec3(weight), sharp - blur, blur)), 1.0);")
    return lines + ["}"]


def sample_decals(p, texture, sampler, x, y, normals, alpha):
    """Sample all three enabled decals, unpacking the normal before reuse."""
    for i, slot in enumerate((texture + 1, texture, texture + 2)):
        p.add(3, "{")
        p.add(4, handle(slot, sampler), decal_sample(x, y))
        outputs = (*normals, alpha) if not i else range(alpha + 4 * i - 3, alpha + 4 * i + 1)
        for axis, result in zip("xyzw", outputs):
            value = f"decal.{axis}"
            if not i and axis != "w":
                value = f"fma({value}, 2.0, -1.00392163)"
            p.add(4, f"{temp(result)} = {value};")
        p.add(3, "}")


def indirect_channel(p, channel, linear, quadratic):
    """Share the sky coefficients between diffuse lighting and captures."""
    i = "RGB".index(channel)
    loads = (325 + i, linear + 3, linear + 2, linear, linear + 1,
             quadratic + 3, quadratic + 2, quadratic, quadratic + 1)
    p.add(1, coefficient(p, channel, True, *loads[:5 if i == 1 else 9]))
    p.add(1, "if (temp_25 == 6)", "{")
    remap = {210: 337, 35: 270, 33: 269, 34: 268, 180: 334, 179: 333, 178: 331, 177: 330}
    p.bind(1097 + i, 2, *loads, replace={k: temp(v) for k, v in remap.items()})
    p.add(1, "}")
    axis = "xyz"[i]
    light = f"fma(temp_144, capture{channel} * fp_c4.data[187].{axis}, temp_347 * fp_c3.data[0].{axis})"
    value = f"fma({light}, {temp(346 + 2 * i)}, {temp(145 + i)})"
    if i == 1:
        value += " * fp_c4.data[135].y"
    p.add(1, f"{temp((351, 354, 352)[i])} = {value};")


def subsurface(p):
    p.add(1, statement('bool applySubsurface = {} == 9 || {} == 5;', 25, 25))
    p.add(1, 'if (applySubsurface)')
    p.add(1, '{')
    p.keep((932, 934), (938, 940))
    for values in ((67, 57, 11), (68, 57, 12), (69, 57, 13)):
        p.add(3, statement('{} = !{} ? {} : 1.0;', *values))
    p.keep((977, 979, 1), (971, 973, 1), (956, 964), (965, 968), (969, 973), (974, 979))
    p.keep((980, 984), (985, 989), (990, 994), (995, 998), (1000, 1032), (1034, 1041))
    p.keep((1043, 1046), (1048, 1051))
    p.add(1, '// Compute the capture grid index before the lighting coefficient reads.')
    p.keep((1311, 1315, -2), (1064, 1065, -1))
    p.add(1, statement('{} = min({}, 1.0);', 144, 15))


def diffuse_weights(p):
    for values in ((346, 271), (348, 272), (350, 273)):
        p.add(1, statement('{} = {};', *values))
    p.keep((1211, 1214, -1))
    for values in ((346, 86, 41, 41, 271), (348, 86, 42, 42, 272), (350, 86, 43, 43, 273)):
        p.add(2, statement('{} = fma({}, {} * {}, {});', *values))
    p.add(1, '}')


def subsurface_alpha(p):
    p.add(1, statement('{} = 0;', 140))
    p.add(1, 'if (applySubsurface && !(0.0 != fp_c4.data[207].z))')
    p.add(1, '{')
    gray = luminance(temp(353), temp(354), temp(355))
    p.add(2, f"temp_140 = floatBitsToInt({gray});")
    p.add(1, '}')


def finish_diffuse(p, *, skip_black=False):
    # Non-coat BRDF has zero bias as well when the specular RGB is black.
    guard = "temp_25 == 7"
    if skip_black:
        guard += " || (temp_84 && temp_128 == 0.0 && temp_129 == 0.0 && temp_130 == 0.0)"
    p.add(1, f"if ({guard})", "{")
    p.add(2, statement('out_attr0 = vec4({}, {}, {}, intBitsToFloat({}));', 371, 372, 373, 374))
    p.keep((2240, 2242, 1))
    p.add(1, '{')
    p.keep((1315, 1320, -1))
    p.add(0, '')


def capture_offset(p):
    p.add(2, '// A tile without captures never reads the list offset.')
    p.add(2, statement('{} = 0.0;', 395))
    p.add(2, statement('if ({} != 0u)', 477), '{')
    p.keep(1320)
    p.add(2, '}')


def sky_defaults(p):
    p.add(2, '// Disabled sky contributes zero. Only clear coat uses the second BRDF lookup.')
    p.keep((1660, 1661, -1), (1668, 1669, -1))
    p.add(2, statement('{} = 0.0;', 648))
    p.add(2, statement('{} = 0.0;', 652))
    p.keep((1676, 1679, -1))
    p.add(2, statement('{} = 0.0;', 657))


def base_sky(p):
    p.keep((1692, 1696, -1), (1701, 1704, -1), (1710, 1712, -1))
    p.add(3, '// Blend the optional second sky only when enabled.')
    p.add(3, statement('precise vec3 sky = {};', 671))
    p.keep((1696, 1698, -1))
    p.add(4, handle(6, 18))
    p.add(4, sky_sample(670, 666, 667, 665))
    p.add(4, 'sky = fma(-sky + other, vec3(fp_c5.data[0].w), sky);')
    p.add(3, '}')
    p.add(3, statement('{} = sky.x * fp_c4.data[187].x;', 702))
    p.add(3, statement('{} = sky.y * fp_c4.data[187].y;', 704))
    p.add(3, statement('{} = sky.z * fp_c4.data[187].z;', 708))


def coat_sky(p):
    p.add(4, statement('{} = {};', 839, 763))
    p.add(4, statement('{} = {};', 840, 765))
    p.keep((2039, 2048, -1), (2049, 2055, -1), (2058, 2062, -1), (2066, 2074, -1))
    for values in ((870,), (871,), (872,)):
        p.add(3, statement('{} = 0.0;', *values))
    p.keep((2086, 2091, -1), (2096, 2100, -1))
    p.add(4, '// Blend the optional second sky only when enabled.')
    p.add(4, statement('precise vec3 sky = {};', 880))
    p.keep((2091, 2093, -1))
    p.add(5, handle(6, 18))
    p.add(5, sky_sample(877, 878, 879, 875))
    p.add(5, 'sky = fma(-sky + other, vec3(fp_c5.data[0].w), sky);')
    p.add(4, '}')
    p.add(4, statement('{} = sky.x * fp_c4.data[187].x;', 914))
    p.add(4, statement('{} = sky.y * fp_c4.data[187].y;', 918))
    p.add(4, statement('{} = sky.z * fp_c4.data[187].z;', 919))


def forward_lights(p, shift):
    p.keep((1208, 1236), (1241, 1262))
    p.add(0, fuse(p.lines, 1262, 1294))
    p.keep((1294, 1347), (1350, 1384), (1387, 1392), (1401, 1447))
    p.add(2, statement('{} = (int(floatBitsToUint(fp_c4.data[6].x) >> 8) & {}) != 0;', 373 + shift, 217 + shift))
    p.keep((1448, 1460), (1462, 1464), 1470, (1472, 1477), 1484, (1488, 1508), (1514, 1544))
    p.keep((1559, 1565), (1998, 2000), 2006, 2008)
    p.add(3, '// Reject lights outside the material channels before BRDF evaluation.')
    p.add(3, statement('if ((int({}) & {}) != 0)', 702 + shift, 217 + shift))
    p.add(3, '{')
    p.keep((1565, 1605, 1), (1611, 1612, 1))
    p.add(6, '// Each nibble sums four independent zero or one flags.')
    p.add(5, light_flags(494 + shift, 444 + shift, 501 + shift, 389 + shift))
    p.add(5, '}')
    p.keep((1626, 1627, 1), (1633, 1795, 1), (1796, 1798, 1), (1799, 1832, 1), (1833, 1846, 1))
    p.keep((1847, 1853, 1), (1854, 1871, 1))
    p.add(1, fuse(p.lines, 1871, 1900))
    p.keep((1900, 1901, 1))
    p.add(1, fuse(p.lines, 1901, 1927))
    p.keep((1927, 1932, 1), (1933, 1960, 1), (1961, 1963, 1), (1964, 1965, 1))
    p.add(6, statement('{} = (!{} ? {} : 1.0) * {};', 679 + shift, 450 + shift, 536 + shift, 639 + shift))
    p.keep((1966, 1977, 1), (1979, 1987, 1), (1995, 1997, 1), (2013, 2032), (2035, 2058), 2060)
    p.keep((2065, 2080), 2082, (2087, 2102), 2104, (2109, 2114), 2119, 2122, (2127, 2234))
    p.keep((2239, 2245), (2250, 2260), 2262, (2267, 2274), 2276, (2281, 2290), 2292)
    p.keep((2297, 2555))
    return p.finish()


def environment_fast(source):
    p = Patch(source, ((0, 1), (173, 17), (176, 25), (178, 54),
                       (245, 93), (255, 107), (310, 131), (311, 146), (313, 159)))
    p.types[458] = 'int'
    p.keep(655, (658, 932))
    p.add(3, vector(4, 174, 178, 48))
    p.add(3, vector(4, 182, 186, 64))
    p.keep((932, 935))
    p.add(3, vector(4, 193, 197, 80))
    p.keep(935)
    p.bind(936, 3, 198)
    for address, result, offset in ((203, 206, 0), (210, 214, 16), (218, 222, 32)):
        p.add(3, vector(4, address, result, offset))
    p.add(3, vector(4, 226, 229, 96, 3))
    p.keep((937, 939))
    p.bind(939, 3, 229, 209, 208, 206, 207, 181, 180, 178, 179)
    p.bind(940, 3, 230, 217, 216, 214, 215, 189, 188, 186, 187)
    p.bind(941, 3, 231, 225, 224, 222, 223, 200, 199, 197)
    p.keep((942, 1032))
    for address, result, offset in ((299, 302, 0), (306, 310, 16), (314, 318, 32), (322, 326, 48), (330, 334, 64)):
        p.add(2, vector(4, address, result, offset))
    p.keep((1032, 1046))
    p.bind(1046, 2, 336, 334, 335)
    p.add(2, vector(4, 348, 352, 80))
    p.add(2, vector(4, 356, 359, 96, 3))
    p.keep((1047, 1069))
    p.bind(1069, 2, 359, 305, 304, 302, 303, 329, 328, 326, 327)
    p.bind(1070, 2, 361, 321, 320, 318, 319, 355, 354, 352, 353)
    p.keep(1071)
    p.bind(1072, 2, 360, 313, 312, 310, 311, 337)
    p.keep((1073, 1171))
    p.add(4, vector(4, 417, 421, 48, split=True))
    p.add(4, vector(4, 425, 429, 64, split=True))
    p.add(4, vector(4, 433, 437, 80, split=True))
    p.keep(1171)
    p.add(4, vector(4, 442, 445, 0, split=True))
    p.add(4, vector(4, 449, 453, 16, split=True))
    p.keep(1172)
    p.add(4, vector(4, 458, 462, 32, split=True))
    p.add(4, vector(4, 466, 469, 96, 3, split=True))
    p.bind(1174, 4, 445, 446)
    p.keep((1175, 1178))
    p.bind(1178, 4, 448, 447)
    p.keep(1179)
    p.add(4, statement('{} = intBitsToFloat({});', 395, 469))
    p.bind(1181, 4, 471, 440, 439, 437, 438, 465, 464, 462, 463, 469, 424, 423,
           421, 422, 470, 432, 431, 429, 430, 456, 455, 453, 454,
           replace={458: '@'})
    p.keep((1182, 1190), (1193, 1213))
    p.add(3, '// The capture count fed only two empty loops. Keep both sky cube blends.')
    p.keep((1214, 1233), (1234, 1268), (1285, 1519), (1536, 1743))
    return p.finish()


def capture_fast(source):
    p = Patch(source, ((0, 1), (152, 25), (156, 54), (220, 109), (298, 133), (304, 160)))
    p.types.update(dict.fromkeys((433, 434, 435, 436), 'int'))
    p.keep(852, 854, (861, 887), (889, 897))
    p.add(1, statement('{} = {} >= 2 && {} <= 9;', 37, 25, 25))
    p.keep((898, 904), (905, 908), (910, 913))
    p.add(1, statement('if ({} == 0)', 25), '{')
    p.add(2, 'out_attr0 = vec4(0.0);')
    p.keep((2240, 2242, 1))
    subsurface(p)
    p.keep((1071, 1075, -1))
    p.add(1, statement('{} = {};', 149, 33))
    p.keep((1081, 1092, -1))
    for address, result, offset in ((153, 157, 48), (161, 165, 64), (169, 173, 80)):
        p.add(2, vector(4, address, result, offset))
    p.keep((1092, 1096, -1))
    for address, result, offset in ((181, 184, 0), (188, 192, 16), (196, 200, 32)):
        p.add(2, vector(4, address, result, offset))
    p.add(2, vector(4, 204, 207, 96, 3))
    p.keep((1096, 1097, -1))
    p.bind(1097, 2, 207, 187, 186, 184, 185, 160, 159, 157, 158)
    p.bind(1098, 2, 208, 195, 194, 192, 193, 168, 167, 165, 166)
    p.bind(1099, 2, 209, 203, 202, 200, 201, 176, 175, 173, 174)
    p.keep((1100, 1181, -1))
    for address, result, offset in ((274, 277, 0), (281, 285, 32), (289, 293, 16), (297, 301, 48), (305, 309, 64), (313, 317, 80)):
        p.add(1, vector(4, address, result, offset))
    p.add(1, vector(4, 321, 325, 96, 3))
    p.keep((1181, 1184, -1))
    p.bind(1184, 1, 309, 310)
    p.keep((1185, 1187, -1))
    p.bind(1187, 1, 311)
    p.bind(1188, 1, 312)
    p.keep((1189, 1190, -1))
    diffuse_weights(p)
    p.bind(1227, 1, 325, 280, 279, 277, 278, 304, 303, 301, 302)
    p.bind(1228, 1, 327, 288, 287, 285, 286, 320, 319, 317, 318)
    p.keep((1229, 1230, -1))
    p.bind(1230, 1, 326, 296, 295, 293, 294)
    p.keep((1231, 1232, -1), (1234, 1237, -1))
    subsurface_alpha(p)
    p.keep((1281, 1288), (1291, 1294))
    p.add(1, '// Both capture loops remain active for every eligible shading model.')
    finish_diffuse(p)
    p.keep((1321, 1338, -1))
    p.add(3, vector(4, 407, 411, 48, split=True))
    p.add(3, vector(4, 415, 419, 64, split=True))
    p.add(3, vector(4, 423, 427, 80, split=True))
    p.keep((1338, 1340, -1))
    p.add(3, vector(4, 433, 436, 0, split=True))
    p.add(3, vector(4, 440, 444, 32, split=True))
    p.add(3, vector(4, 448, 452, 16, split=True))
    p.add(3, vector(4, 456, 460, 96, split=True))
    p.keep((1344, 1345, -1))
    p.bind(1345, 3, 439, 438, 436, 437, replace={433: '@'})
    p.keep((1346, 1349, -1))
    p.add(3, statement('{} = intBitsToFloat({});', 376, 460))
    p.bind(1350, 3, 463)
    p.add(3, statement('{} = intBitsToFloat({});', 52, 462))
    p.bind(1353, 3, 462, 430, 429, 427, 428, 447, 446, 444, 445, 460, 414, 413,
           411, 412, 461, 422, 421, 419, 420, 455, 454, 452, 453,
           replace={436: '@', 434: '@', 435: '@'})
    p.keep((1356, 1360, -1), (1361, 1362, -1), (1364, 1366, -1))
    capture_offset(p)
    p.keep((1368, 1371, -1))
    p.add(2, '// Select the four reflection weights together.')
    p.keep((1379, 1380, -1))
    p.add(2, statement('{} = {} ? {} : fma({}, (-({})), {});', 489, 84, 392, 41, 392, 392))
    p.add(2, statement('{} = {} ? {} : fma({}, (-({})), {});', 492, 84, 393, 41, 393, 393))
    p.keep((1397, 1416, -1), (1418, 1420, -1))
    p.add(2, statement('{} = {} ? {} : fma({}, (-({})), {});', 521, 84, 391, 41, 391, 391))
    p.keep((1434, 1436, -1))
    p.add(2, statement('{} = {} ? {} : fma({}, {}, {});', 526, 84, 510, 41, 394, 510))
    p.keep((1447, 1470, -1), (1472, 1487, -1), (1489, 1491, -1), (1492, 1505, -1))
    p.keep((1507, 1554, -1), (1556, 1566, -1), (1568, 1579, -1), (1581, 1584, -1))
    p.keep((1586, 1588, -1), (1589, 1591, -1))
    p.add(3, '// The loop state holds the last completed iteration, including on break.')
    for values in ((607, 533), (608, 534), (609, 535)):
        p.add(3, statement('{} = {};', *values))
    p.keep((1606, 1615, -1), (1616, 1622, -1), (1624, 1626, -1), (1627, 1633, -1))
    p.keep((1638, 1655, -1))
    sky_defaults(p)
    p.add(2, statement('{} = {};', 658, 634))
    p.add(2, statement('{} = {};', 659, 635))
    base_sky(p)
    p.keep((1731, 1738, -1), (1789, 1797, -1), (1802, 1824, -1), (1825, 1830, -1))
    p.keep((1831, 1832, -1), (1837, 1838, -1))
    p.add(2, statement('{} = {} * clamp({} * 50.0, 0.0, 1.0);', 728, 625, 128))
    p.keep((1844, 1882, -1), (1884, 1885, -1), (1887, 1899, -1), (1902, 1922, -1))
    p.keep((1925, 1938, -1), (1939, 1941, -1), (1944, 1986, -1), (1988, 1997, -1))
    p.keep((1999, 2009, -1), (2011, 2022, -1), (2024, 2026, -1))
    coat_sky(p)
    p.keep((2120, 2126, -1), (2127, 2128, -1), (2173, 2174, -1), (2187, 2231, -1), (2233, 2242))
    return p.finish()


def optimize_sky(lines, captures):
    # Cube lookup uses component ratios at explicit LOD. Avoid a second
    # normalization of the same direction for both sky probes.
    scales = (663, 874) if captures else (541, 670)
    for scale in scales:
        lines = [line.replace(f" * temp_{scale};", ";") for line in lines
                 if not line.strip().startswith(f"temp_{scale} = 1.0 / max(abs(")]
    return lines


def directional_filter(source):
    # Luma is linear. Project the two RGB differences, retaining all six
    # samples, the epsilon, UV clamps and the original sharpening weights.
    lines = source.copy()
    for index, high, low in ((23, 16, 12), (24, 20, 8)):
        lines[index + 74] = statement(
            "    {} = fma({} - {}, 0.0722, fma({} - {}, 0.2126, ({} - {}) * 0.7152));",
            index, high + 2, low + 2, high, low, high + 1, low + 1)
    return lines


def material_filter(source, index=117):
    # The integer material ID differs from 20 by at least one on a mismatch.
    lines = source.copy()
    lines[index] = lines[index].replace("abs(float(floatBitsToUint(temp_6)) + -20.0) > 9.99999975E-06",
                                        "floatBitsToUint(temp_6) != 20u")
    return lines


def split_contact(source):
    # Two taps defer the quarter-width bias to the next instruction.
    lines = source.copy()
    for setup, start, end, length in ((2635, 2637, 2826, 486), (2047, 2053, 2238, 187)):
        if (sum("textureLod(" in line for line in lines[start:end]) != 10
                or lines[end] != "            }"):
            raise ValueError("Expected eight contact taps and two hit tests")
        lines[setup] = f"            temp_{length} = 0;"
        del lines[start:end + 1]
    return merge_deferred_lighting(fold_contact_tests(lines))


def reflection_patch(source, shifts, captures):
    # Native translations already contain shifted IDs and the load helper.
    # Map their arithmetic back to the spans used by the storage-buffer version.
    if "int LoadMultiNative(int a0, int a1);" not in source:
        return Patch(source, shifts)
    p = Patch(source)
    if captures:
        spans = ((852, 1092, 160), (1092, 1096, 184), (1097, 1181, 213),
                 (1181, 1338, 268), (1353, 2242, 319))
        loads = (1097, 1098, 1099, 1184, 1187, 1188, 1227, 1228, 1230)
    else:
        spans = ((655, 932, 160), (932, 935, 176), (935, 937, 184),
                 (937, 1032, 213), (1032, 1047, 252), (1047, 1171, 266),
                 (1171, 1172, 290), (1172, 1173, 305), (1174, 1743, 318))
        loads = (936, 939, 940, 941, 1046, 1069, 1070, 1072, 1174, 1178, 1181)
    for first, end, delta in spans:
        p.lines[first:end] = source[first + delta:end + delta]
    # Restore operands for the per-channel coefficient scheduler.
    for index in loads:
        p.lines[index] = re.sub(r"intBitsToFloat\(temp_\d+\)", "@", p.lines[index])
    return p


def environment_lite(source):
    p = reflection_patch(source, ((0, 1), (173, 17), (176, 25), (178, 54),
                       (245, 93), (255, 107), (310, 131), (311, 146), (313, 159)), False)
    # Unlit writes zero to all channels, including the subsurface mask.
    p.keep((659, 692))
    p.add(1, 'if (temp_28 == 0)', '{')
    p.add(2, 'out_attr0 = vec4(0.0);', 'return;')
    p.add(1, '}')
    p.keep((692, 718), (720, 788))
    p.add(1, 'temp_83 = true;')
    p.keep((789, 797), (799, 885))
    p.add(1, 'precise float captureR = 0.0;')
    p.add(1, 'precise float captureG = 0.0;')
    p.add(1, 'precise float captureB = 0.0;')
    p.keep((885, 936), 937)
    p.add(3, vector(4, 174, 178, 48))
    p.add(3, vector(4, 203, 206, 0))
    p.add(3, vector(4, 226, 229, 96, 1))
    p.bind(939, 3, 229, 209, 208, 206, 207, 181, 180, 178, 179)
    p.add(3, vector(4, 182, 186, 64))
    p.add(3, vector(4, 210, 214, 16))
    p.add(3, vector(4, 227, 230, 100, 1))
    p.bind(940, 3, 230, 217, 216, 214, 215, 189, 188, 186, 187)
    p.add(3, vector(4, 193, 197, 80))
    p.add(3, vector(4, 218, 222, 32))
    p.add(3, vector(4, 228, 231, 104, 1))
    p.bind(936, 3, 198)
    p.keep(938)
    p.bind(941, 3, 231, 225, 224, 222, 223, 200, 199, 197)
    p.keep((942, 1023), (1024, 1031), (1032, 1038), (1039, 1046), 1047, 1054, (1062, 1066))
    p.bind(1041, 3, replace={341: 'temp_342', 40: 'temp_43', 295: 'temp_296'})
    p.bind(1041, 3, replace={341: 'temp_343', 40: 'temp_44', 295: 'temp_297'})
    p.add(2, '}')
    p.keep(1061, 1068)
    p.add(2, '// Evaluate diffuse and reflection irradiance together per channel.')
    p.keep((1171, 1173, -2), (1175, 1178, -2), (1179, 1180, -2))
    p.add(2, vector(4, 299, 302, 0))
    p.add(2, vector(4, 322, 326, 48))
    p.add(2, vector(4, 356, 359, 96, 1))
    p.bind(1069, 2, 359, 305, 304, 302, 303, 329, 328, 326, 327)
    p.keep(1071)
    p.bind(1174, 2, 302, 303)
    p.bind(1178, 2, 305, 304)
    p.add(2, coefficient(p, 'R', False, 359, 329, 328, 326, 327))
    p.add(2, vector(4, 306, 310, 16))
    p.add(2, vector(4, 330, 334, 64))
    p.add(2, vector(4, 357, 360, 100, 1))
    p.bind(1046, 2, 336, 334, 335)
    p.bind(1072, 2, 360, 313, 312, 310, 311, 337)
    p.add(2, coefficient(p, 'G', False, 360, 337, 336, 334, 335, 313, 312, 310, 311))
    p.add(2, vector(4, 314, 318, 32))
    p.add(2, vector(4, 348, 352, 80))
    p.add(2, vector(4, 358, 361, 104, 1))
    p.bind(1070, 2, 361, 321, 320, 318, 319, 355, 354, 352, 353)
    p.keep(1073)
    p.add(2, coefficient(p, 'B', False, 361, 355, 354, 352, 353, 321, 320, 318, 319))
    p.keep((1074, 1084), (1087, 1121), (1122, 1129), (1131, 1134))
    p.add(1, 'if (temp_28 != 7)', '{')
    p.keep(1149, (1151, 1158), (1159, 1171))
    p.add(4, irradiance(p, False))
    p.add(3, '}')
    p.keep(1186, 1189, (1193, 1213))
    p.add(3, '// The capture count fed only two empty loops. Keep both sky cube blends.')
    p.keep(1214)
    p.add(3, '// Clear coat attenuates the screen reflection before the sky contribution.')
    for values in ((517, 487), (521, 507), (524, 488), (527, 489)):
        p.add(3, statement('{} = {};', *values))
    p.keep((812, 814, 2))
    p.add(4, statement('{} = fma({}, -{}, {});', 517, 40, 487, 487))
    p.bind(1242, 4, replace={520: 'temp_521'})
    p.add(4, statement('{} = fma({}, -{}, {});', 524, 40, 488, 488))
    p.add(4, statement('{} = fma({}, -{}, {});', 527, 40, 489, 489))
    p.add(3, '}')
    p.keep(1267, (1285, 1297), (1298, 1301), (1307, 1310), 1317)
    p.add(4, 'if (fp_c5.data[0].w > 0.0)')
    p.add(4, '{')
    p.add(5, handle(6, 17))
    p.add(5, sky_sample(547, 546, 548, 543))
    p.add(5, statement('{} = fma(other - {}, vec3(fp_c5.data[0].w), {});', 551, 551, 551))
    p.add(4, '}')
    p.add(4, statement('precise vec3 sky = {} * fp_c4.data[187].xyz;', 551))
    p.add(4, 'bool stationary = fp_c5.data[0].z < 1.0;')
    p.add(4, stationary(533))
    p.add(4, statement('{} = stationary ? 0.0 : sky.x;', 534))
    p.add(4, statement('{} = stationary ? 0.0 : sky.y;', 535))
    p.add(4, statement('{} = stationary ? 0.0 : sky.z;', 536))
    p.add(4, statement('{} = stationary ? {} * sky.x : 0.0;', 537, 528))
    p.add(4, statement('{} = stationary ? {} * sky.y : 0.0;', 538, 528))
    p.add(4, statement('{} = stationary ? {} * sky.z : 0.0;', 539, 528))
    p.add(3, '}')
    p.keep((1448, 1459))
    p.add(3, statement('{} = 0.0;', 622))
    p.add(3, statement('{} = 0.0;', 623))
    p.keep(1461)
    p.add(3, statement('{} = 0.0;', 625))
    p.add(3, statement('{} = 0.0;', 626))
    p.keep((1464, 1506), (1507, 1518), (1536, 1548), (1549, 1551), 1557, (1563, 1567))
    p.add(5, 'if (fp_c5.data[0].w > 0.0)')
    p.add(5, '{')
    p.add(6, handle(6, 17))
    p.add(6, sky_sample(675, 676, 677, 673))
    p.add(6, statement('{} = fma(other - {}, vec3(fp_c5.data[0].w), {});', 678, 678, 678))
    p.add(5, '}')
    p.add(5, statement('precise vec3 sky = {} * fp_c4.data[187].xyz;', 678))
    p.add(5, 'bool stationary = fp_c5.data[0].z < 1.0;')
    p.add(5, stationary(661))
    p.add(5, statement('{} = stationary ? 0.0 : sky.y;', 662))
    p.add(5, statement('{} = stationary ? 0.0 : sky.z;', 663))
    p.add(5, statement('{} = stationary ? 0.0 : sky.x;', 664))
    p.add(5, statement('{} = stationary ? {} * sky.x : 0.0;', 665, 655))
    p.add(5, statement('{} = stationary ? {} * sky.y : 0.0;', 666, 655))
    p.add(5, statement('{} = stationary ? {} * sky.z : 0.0;', 667, 655))
    p.keep((1711, 1733), (1734, 1743))
    return optimize_sky(p.finish(), False)


def capture_lite(source):
    p = reflection_patch(source, ((0, 1), (152, 25), (156, 54), (220, 109), (298, 133), (304, 160)), True)
    p.keep(852, 854, (861, 866), (884, 886))
    p.add(1, statement('if ({} == 0)', 25), '{')
    p.add(2, 'out_attr0 = vec4(0.0);')
    p.keep((2240, 2242, 1), (866, 884), 886, (889, 897))
    p.add(1, statement('{} = {} >= 2 && {} <= 9;', 37, 25, 25))
    p.keep((898, 904), (905, 908), 911)
    subsurface(p)
    p.keep((1072, 1075, -1))
    p.add(1, statement('{} = {};', 149, 33))
    p.keep((1081, 1090, -1), (1104, 1184, -1), (1185, 1187, -1), (1189, 1190, -1))
    diffuse_weights(p)
    p.add(1, '// Model 7 changes the diffuse normal but returns before reflections.')
    p.add(1, '// All other models share the same irradiance for diffuse and captures.')
    p.add(1, '// Evaluate indirect lighting one channel at a time.')
    p.add(1, vector(4, 274, 277, 0))
    p.add(1, vector(4, 297, 301, 48))
    p.add(1, vector(4, 321, 325, 96, 1))
    indirect_channel(p, 'R', 277, 301)
    p.add(1, vector(4, 289, 293, 16))
    p.add(1, vector(4, 305, 309, 64))
    p.add(1, vector(4, 322, 326, 100, 1))
    p.bind(1184, 1, 309, 310)
    p.bind(1187, 1, 311)
    p.bind(1188, 1, 312)
    indirect_channel(p, 'G', 293, 309)
    p.add(1, vector(4, 281, 285, 32))
    p.add(1, vector(4, 313, 317, 80))
    p.add(1, vector(4, 323, 327, 104, 1))
    indirect_channel(p, 'B', 285, 317)
    p.keep((1229, 1230, -1), (1231, 1232, -1), (1234, 1237, -1))
    subsurface_alpha(p)
    p.keep((1282, 1287), (1291, 1294))
    finish_diffuse(p, skip_black=True)
    p.keep((1321, 1326, -1), (1327, 1338, -1))
    p.add(3, irradiance(p, True))
    p.add(2, '}')
    p.keep((1361, 1362, -1), (1364, 1366, -1))
    capture_offset(p)
    p.keep((1379, 1380, -1), (1397, 1398, -1))
    # Share the limit across the base and clear coat loops. Without a tinted
    # sky, only the original specular exhaustion test can end either loop early.
    p.add(2, statement('float skyTailLimit = ({} && any(greaterThan(fp_c4.data[187].xyz, '
                       'vec3(0.0)))) ? 0.6875 : 0.0;', 493))
    p.keep((1398, 1416, -1), (1434, 1435, -1))
    p.add(2, statement('{} = {} ? {} : fma({}, {}, {});', 526, 84, 510, 41, 394, 510))
    p.keep((1447, 1462, -1), (1465, 1470, -1), (1475, 1476, -1), (1479, 1484, -1))
    p.keep((1486, 1487, -1), (1489, 1491, -1))
    p.add(4, statement('{} = {} < 0.00100000005 || max({}, {}) < skyTailLimit;', 562, 536, 541, 536))
    p.keep((1493, 1504, -1), (1507, 1511, -1))
    p.add(5, statement('if ({} >= 0.0)', 574), '{')
    p.add(0, '')
    p.keep((1529, 1536, -1), (971, 973, 4))
    for values in ((580, 507), (581, 509), (582, 508)):
        p.add(6, statement('{} = {};', *values))
    p.add(6, statement('{} = 0.0;', 583))
    p.keep((1535, 1546, -1), (1549, 1554, -1), (1556, 1558, -1), (1561, 1566, -1))
    p.keep((1568, 1571, -1), (1574, 1579, -1), (1583, 1584, -1), (1586, 1588, -1))
    p.keep((1589, 1591, -1))
    p.add(3, '// The loop state holds the last completed iteration, including on break.')
    for values in ((607, 533), (608, 534), (609, 535)):
        p.add(3, statement('{} = {};', *values))
    p.keep((1606, 1615, -1), (1618, 1622, -1), (1624, 1626, -1))
    p.add(0, '')
    p.keep((1646, 1649, -1), (1652, 1655, -1))
    sky_defaults(p)
    base_sky(p)
    p.add(3, 'if (1.0 > fp_c5.data[0].z)')
    p.keep((1733, 1735, -1))
    p.bind(1793, 4, replace={639: 'temp_642'})
    p.bind(1808, 4, replace={640: 'temp_643'})
    p.bind(1809, 4, replace={641: 'temp_644'})
    p.add(4, statement('{} = {};', 656, 655))
    p.keep((970, 973, 2))
    for values in ((657, 702), (648, 704), (652, 708)):
        p.add(4, statement('{} = {};', *values))
    p.add(3, '}')
    p.add(0, '')
    p.keep((1821, 1824, -1), (1825, 1830, -1), (1627, 1631, -1), (1837, 1838, -1))
    p.add(2, statement('{} = {} * clamp({} * 50.0, 0.0, 1.0);', 728, 625, 128))
    p.keep((1844, 1846, -1))
    p.add(2, '// Attenuate the screen reflection only for clear coat.')
    p.add(2, statement('{} = {} ? {} : fma({}, -{}, {});', 521, 84, 391, 41, 391, 391))
    p.keep((1855, 1856, -1))
    p.add(2, statement('{} = {} ? {} : fma({}, -{}, {});', 489, 84, 392, 41, 392, 392))
    p.bind(1855, 2, replace={736: 'temp_737', 720: 'temp_721', 716: 'temp_718', 521: 'temp_489'})
    p.add(2, statement('{} = {} ? {} : fma({}, -{}, {});', 492, 84, 393, 41, 393, 393))
    p.keep((1857, 1858, -1))
    p.add(2, 'if (temp_84 || temp_41 == 0.0)', '{')
    p.bind(1861, 3, replace={523: 'temp_743'})
    p.bind(1861, 3, replace={523: 'temp_744', 736: 'temp_737', 129: 'temp_128'})
    p.bind(1863, 3, replace={733: 'temp_745'})
    p.keep((970, 973, 1), (1640, 1641, -1))
    p.add(3, statement('{} = fma({}.x, 0.0399999991, {}.y);', 746, 633, 633))
    p.keep((1874, 1879, -1))
    p.add(3, '// Finish each base channel before traversing the clear coat captures.')
    p.add(3, statement('precise float baseR = fma({} * fma({}, {}, {}), {}, {} * {});',
                       736, 129, 624, 750, 749, 391, 748))
    p.add(3, statement('precise float baseG = fma({} * fma({}, {}, {}), {}, {} * {});',
                       737, 128, 624, 750, 749, 392, 748))
    p.add(3, statement('precise float baseB = fma({} * fma({}, {}, {}), {}, {});',
                       738, 130, 624, 750, 749, 751))
    p.keep((1879, 1882, -1), (1884, 1885, -1), (1887, 1899, -1), (1904, 1909, -1))
    p.keep((1910, 1911, -1), (1913, 1922, -1))
    p.add(5, statement('{} = {} < 0.00100000005 || max({}, {}) < skyTailLimit;', 790, 766, 773, 766))
    p.keep((1926, 1938, -1), (1944, 1949, -1))
    p.add(6, statement('if ({} >= 0.0)', 805), '{')
    p.add(0, '')
    p.keep((1968, 1975, -1), (971, 973, 5))
    for values in ((812, 502), (813, 504), (814, 503)):
        p.add(7, statement('{} = {};', *values))
    p.add(7, statement('{} = 0.0;', 815))
    p.keep((1974, 1986, -1), (1990, 1997, -1), (2001, 2009, -1), (2013, 2022, -1))
    p.keep((2024, 2026, -1))
    coat_sky(p)
    p.keep((2120, 2126, -1), (2127, 2128, -1), (2173, 2174, -1), (2187, 2220, -1))
    p.add(3, statement('{} = fma(fma({}, {}, {} * {}), fp_c4.data[135].y, baseR);', 743, 936, 932, 847, 929))
    p.add(3, statement('{} = fma(fma({}, {}, {} * {}), fp_c4.data[135].y, baseG);', 744, 936, 933, 847, 930))
    p.add(3, statement('{} = fma(fma({}, {}, {} * {}), fp_c4.data[135].y, baseB);', 745, 936, 934, 847, 931))
    p.keep((2223, 2231, -1), (2233, 2242))
    return optimize_sky(p.finish(), True)


def constant_irradiance_words(lines):
    """Express constant SH coefficient addresses through the descriptor helper."""
    lines = lines.copy()
    for i, line in enumerate(lines):
        match = re.fullmatch(r"( +)(temp_\d+) = floatBitsToInt\(fp_c16\.data\[4\]\.x\) \+ (\d+);", line)
        if match:
            pad, addr, offset = match.groups()
            for j in range(i + 1, len(lines)):
                if re.fullmatch(pad + rf"temp_\d+ = LoadMultiNative\({addr}, .*\);", lines[j]):
                    if any(re.search(rf"\b{addr}\b", other) for other in lines[j + 1:]):
                        raise ValueError(f"Unexpected reuse of irradiance address {addr}")
                    lines[j] = lines[j].split(" = ")[0] + f" = int(materialWord(fp_c16.data[4].xy, {offset}));"
                    lines[i] = ""
                    break
        elif re.fullmatch(r" +temp_\d+ = LoadMultiNative\(floatBitsToInt\(fp_c16.data\[4\].x\), floatBitsToInt\(fp_c16.data\[4\].y\)\);", line):
            lines[i] = line.split(" = ")[0] + " = int(materialWord(fp_c16.data[4].xy, 0));"
    main = lines.index("void main()")
    return lines[:main] + material_helper() + [""] + lines[main:]


def share_capture_quadratic(lines):
    """The quadratic SH terms are even under reversal of the diffuse normal."""
    # The forward and reversed normal use identical quadratic FMA trees,
    # with the operands of each multiplication commuted. Keep the linear
    # terms separate and preserve the original addition and clamp order.
    word = r"intBitsToFloat\(temp_\d+\)"
    forward = rf"fma\({word}, temp_334, fma\({word}, temp_333, fma\({word}, temp_331, {word} \* temp_330\)\)\)"
    reverse = rf"fma\(temp_334, {word}, fma\(temp_333, {word}, fma\(temp_331, {word}, temp_330 \* {word}\)\)\)"
    result = []
    for i, line in enumerate(lines):
        match = re.match(r"    precise float (capture[RGB]) = ", line)
        if match:
            quad = re.search(forward + r"|\btemp_336\b", line)
            if not quad:
                raise ValueError("Missing capture quadratic")
            name = match[1] + "Quad"
            result.append(f"    precise float {name} = {quad[0]};")
            line = line.replace(quad[0], name)
            # The model-6 branch immediately follows the forward evaluation.
            j = next(j for j in range(i + 1, i + 5) if re.search(reverse, lines[j]))
            forward_quad = quad[0]
            if forward_quad == "temp_336":
                # The green channel was already materialized as three FMAs.
                forward_quad = " ".join(lines[i - 3:i])
                coefficients = re.findall(word, forward_quad)[::-1]
                coefficients[-2:] = coefficients[-2:][::-1]
            else:
                coefficients = re.findall(word, forward_quad)
            if coefficients != re.findall(word, re.search(reverse, lines[j])[0]):
                raise ValueError("Different forward and reversed irradiance coefficients")
            lines[j] = re.sub(reverse, name, lines[j])
        result.append(line)
    return result


def diffuse_only(lines, first):
    """Keep indirect RGB and subsurface alpha before the additive specular path."""
    alpha = temp(first + 3)
    end = next(i for i, line in enumerate(lines) if line.startswith(f"    {alpha} = "))
    rgb = ", ".join(temp(first + i) for i in range(3))
    return lines[:end + 1] + [f"    out_attr0 = vec4({rgb}, intBitsToFloat({alpha}));", "}"]


def environment_diffuse(source):
    return diffuse_only(environment_hot(source), 388)


def capture_diffuse(source):
    return diffuse_only(capture_hot(source), 371)


def environment_hot(source):
    return constant_irradiance_words(environment_lite(source))


def capture_hot(source):
    lines = constant_irradiance_words(capture_lite(source))
    for i, line in enumerate(lines):
        # Explicit cube-array LOD uses direction ratios, just like the sky
        # samples. The extra max-component normalization is redundant.
        if "textureLod(samplerCubeArray" in line:
            line = re.sub(r"temp_(?:590|822) \* ", "", line)
        # The grid shift is already masked to 0..31.
        if re.match(r"    temp_(387|388) = ", line):
            line = line.replace("min(uint(temp_386), 32u)", "uint(temp_386)")
        if line.startswith("    temp_389 = "):
            line = re.sub(r"temp_(387|388) < 32u \? (int\(uint\(max\(trunc\(temp_\d+\), 0\.0\)\) >> int\(temp_\1\)\)) : 0", r"\2", line)
        if line.strip().startswith("temp_665 = "):
            line = re.sub(r"fma\(log2\(max\(temp_7, 0\.00100000005\)\), -1\.20000005, 1\.0\)", "temp_511", line)
        lines[i] = line
    lines = share_capture_quadratic(lines)
    # Only models 2..9 consume the custom G-buffer sample. Keep all of its
    # original channel selects and the explicit LOD on the eligible path.
    i = next(i for i, line in enumerate(lines) if line.startswith("    temp_14 = textureLod("))
    lines[i:i + 1] = ["    temp_14 = vec4(0.0);", "    if (temp_25 >= 2 && temp_25 <= 9)",
                      "    {", "    " + lines[i], "    }"]
    return lines


# Half-open body ranges in shading model order (1 through 9, then default).
# Models 10 and 11 take model 1. The digest pins the pre-optimization layout.
LIGHT_DISPATCH = {
    "94442ffbcf17b62e": (2292, 4273, 27,
                         ((2294, 2485), (2488, 2674), (2677, 2854), (2857, 3254), (3257, 3583),
                          (3586, 3771), (3774, 3842), (3845, 4052), (4055, 4260), (4263, 4272))),
    "fedad35817d034f1": (2679, 4653, 27,
                         ((4296, 4472), (4477, 4650), (4092, 4258), (3699, 4087), (3386, 3695),
                          (3184, 3368), (3113, 3179), (2904, 3109), (2695, 2897), (4282, 4291))),
    "1c8b7633fa0004ca": (2681, 4655, 28,
                         ((4298, 4474), (4479, 4652), (4094, 4260), (3701, 4089), (3388, 3697),
                          (3186, 3370), (3115, 3181), (2906, 3111), (2697, 2899), (4284, 4293))),
    "a43cd305c3018c54": (2658, 4671, 30,
                         ((4303, 4475), (4480, 4668), (4095, 4265), (3694, 4090), (3374, 3690),
                          (3168, 3356), (3095, 3163), (2884, 3091), (2674, 2877), (4289, 4298))),
    "8eaf9f4633695e7d": (2756, 4752, 28,
                         ((4391, 4569), (4574, 4749), (4182, 4350), (3788, 4177), (3474, 3784),
                          (3270, 3456), (3197, 3265), (2986, 3193), (2773, 2979), (4375, 4386))),
    "66ba10573a573eaf": (2881, 4863, 59,
                         ((4499, 4675), (4680, 4860), (4295, 4461), (3908, 4290), (3592, 3904),
                          (3391, 3574), (3320, 3386), (3113, 3316), (2897, 3106), (4485, 4494))),
    "6f14266aa60f2176": (2902, 4871, 58,
                         ((4512, 4688), (4693, 4868), (4305, 4474), (3928, 4300), (3613, 3924),
                          (3416, 3595), (3345, 3411), (3136, 3341), (2918, 3129), (4498, 4507))),
    "7651b096a750a688": (2651, 4647, 32,
                         ((4276, 4452), (4457, 4644), (4074, 4238), (3682, 4069), (3370, 3678),
                          (3162, 3352), (3091, 3157), (2879, 3087), (2667, 2872), (4262, 4271))),
    "027c12102746aa5d": (2622, 4631, 30,
                         ((4249, 4435), (4440, 4628), (4042, 4211), (3660, 4037), (3337, 3656),
                          (3129, 3319), (3058, 3124), (2848, 3054), (2638, 2841), (4235, 4244))),
    "4698bb69bc02d856": (2676, 4689, 29,
                         ((4321, 4493), (4498, 4686), (4113, 4283), (3712, 4108), (3392, 3708),
                          (3186, 3374), (3113, 3181), (2902, 3109), (2692, 2895), (4307, 4316))),
    "2006cc871a6b3341": (2655, 4651, 29,
                         ((4280, 4456), (4461, 4648), (4078, 4242), (3686, 4073), (3374, 3682),
                          (3166, 3356), (3095, 3161), (2883, 3091), (2671, 2876), (4266, 4275))),
    "5fbb3af543503413": (2766, 4762, 28,
                         ((4401, 4579), (4584, 4759), (4192, 4360), (3798, 4187), (3484, 3794),
                          (3280, 3466), (3207, 3275), (2996, 3203), (2783, 2989), (4385, 4396))),
    "066660ae26d956a7": (2732, 4706, 27,
                         ((4349, 4525), (4530, 4703), (4145, 4311), (3752, 4140), (3439, 3748),
                          (3237, 3421), (3166, 3232), (2957, 3162), (2748, 2950), (4335, 4344))),
    "6b7e133a21e254e2": (2649, 4638, 26,
                         ((4252, 4439), (4444, 4635), (4040, 4214), (3671, 4035), (3360, 3667),
                          (3151, 3342), (3078, 3146), (2870, 3074), (2665, 2863), (4238, 4247))),
    "954dcfb4ef931eb7": (2647, 4659, 29,
                         ((4279, 4460), (4465, 4656), (4072, 4241), (3682, 4067), (3356, 3678),
                          (3154, 3338), (3083, 3149), (2872, 3079), (2663, 2865), (4265, 4274))),
    "6d03015d326fbe2d": (2742, 4716, 27,
                         ((4359, 4535), (4540, 4713), (4155, 4321), (3762, 4150), (3449, 3758),
                          (3247, 3431), (3176, 3242), (2967, 3172), (2758, 2960), (4345, 4354))),
    "8d4396593ae9eeaa": (2648, 4645, 26,
                         ((4267, 4452), (4457, 4642), (4055, 4229), (3678, 4050), (3355, 3674),
                          (3153, 3337), (3080, 3148), (2874, 3076), (2664, 2867), (4253, 4262))),
}


def light_geometry(lines, first, last):
    """Split the common sphere-light calculation into its four straight-line runs."""
    pad = lines[first][:-len(lines[first].lstrip())]
    outer = next(i for i in range(first, last) if lines[i].startswith(pad + "if ("))
    end = lines.index(pad + "}", outer)
    inner_pad = pad + "    "
    inner = next(i for i in range(outer + 2, end) if lines[i].startswith(inner_pad + "if ("))
    yes_end = lines.index(inner_pad + "}", inner)
    if (lines[outer + 1] != pad + "{" or lines[inner + 1] != inner_pad + "{"
            or lines[yes_end + 1:yes_end + 3] != [inner_pad + "else", inner_pad + "{"]
            or lines[end - 1] != inner_pad + "}"):
        raise ValueError("Unexpected sphere-light geometry scope")
    stages = (lines[first:outer], lines[outer + 2:inner],
              lines[inner + 2:yes_end], lines[yes_end + 3:end - 1])
    # The two predicates must have identical dataflow in all grouped models.
    # Expand only the assignments that precede each predicate.
    values = {}
    tests = []
    writes = set()
    pure_functions = {"sqrt", "clamp", "fma", "inversesqrt", "abs"}
    for i, stage in enumerate(stages):
        for line in stage:
            match = re.fullmatch(r" *(temp_\d+) = (.*);", line)
            if not match or set(re.findall(r"\b([A-Za-z_]\w*)\(", match[2])) - pure_functions:
                raise ValueError("Unexpected sphere-light geometry operation")
            writes.add(match[1])
            if i < 2:
                expression = re.sub(r"temp_\d+", lambda m: values.get(m[0], m[0]), match[2])
                values[match[1]] = "(" + expression + ")"
        if i < 2:
            test = lines[outer if i == 0 else inner].strip()
            expanded = re.sub(r"temp_\d+", lambda m: values.get(m[0], m[0]), test[3:])
            tests.append(ast.dump(ast.parse(re.sub(r"!(?!=)", "not ", expanded), mode="eval")))
    return stages, (lines[outer].strip(), lines[inner].strip()), tests, writes, end + 1


def merge_deferred_lighting(lines):
    # Each shared model computes the same sphere-light geometry with disjoint
    # temporary names. Merge the two control levels so uam can CSE the math
    # across the material cases. Keep the original precise expressions.
    baseline = digest(("\n".join(lines) + "\n").encode("utf-8"))
    if baseline not in LIGHT_DISPATCH:
        raise ValueError(f"Unexpected deferred lighting layout {baseline}")
    first, last, model, bodies = LIGHT_DISPATCH[baseline]
    # The two layouts with extra light data retain more warps when model 2
    # keeps its own geometry computation.
    shared = (1, 2, 3, 5, 6, 8)
    if baseline in ("66ba10573a573eaf", "6f14266aa60f2176"):
        shared = (1, 3, 5, 6, 8)
    pad = len(lines[first]) - len(lines[first].lstrip())
    geometry = {i: light_geometry(lines, *bodies[i - 1]) for i in shared}
    tests = geometry[shared[0]][2]
    for i, (_, _, signature, writes, _) in geometry.items():
        others = [lines[a:b] for j, (a, b) in enumerate(bodies, 1) if j in shared and i != j]
        others.append(lines[last:])
        if signature != tests or any(writes.intersection(re.findall(r"temp_\d+", "\n".join(body)))
                                     for body in others):
            raise ValueError("Incompatible sphere-light geometry")

    def indent(block, spaces):
        if not block:
            return []
        width = len(block[0]) - len(block[0].lstrip())
        return [" " * spaces + line[width:] if line else "" for line in block]

    def test(i):
        return (f"temp_{model} == 1 || temp_{model} == 10 || temp_{model} == 11" if i == 1
                else f"temp_{model} == {i}")

    def branch(condition, body, spaces, first_branch):
        prefix = " " * spaces
        head = "if" if first_branch else "else if"
        guard = f"{head} ({condition})" if condition else "else"
        return [prefix + guard, prefix + "{"] + indent(body, spaces + 4) + [prefix + "}"]

    mask = sum(1 << i for i in (*shared, 10, 11))
    replacement = [" " * pad + f"if (({mask:#x} & (1 << temp_{model})) != 0)", " " * pad + "{"]
    predicates = geometry[shared[0]][1]
    for i, spaces in enumerate((pad + 4, pad + 8, pad + 12, pad + 12)):
        if i in (1, 2):
            replacement.extend([" " * (spaces - 4) + predicates[i - 1], " " * (spaces - 4) + "{"])
        if i == 3:
            replacement.extend(" " * (spaces - 4) + line for line in ("}", "else", "{"))
        for j in shared:
            replacement.extend(indent(geometry[j][0][i], spaces))
    replacement.extend([" " * (pad + 8) + "}", " " * (pad + 4) + "}"])
    for i, j in enumerate(shared):
        a = geometry[j][4]
        b = bodies[j - 1][1]
        replacement.extend(branch(test(j) if i != len(shared) - 1 else None, lines[a:b], pad + 4, i == 0))
    replacement.append(" " * pad + "}")
    for j, (a, b) in enumerate(bodies, 1):
        if j not in shared:
            replacement.extend(branch(test(j) if j <= 9 else None, lines[a:b], pad, False))
    before, after = lines[:first], lines[last:]
    if baseline == "4698bb69bc02d856":
        # Decode the material first. The constant shadow factor bypasses its
        # texture, and only models 2-9 and 12 read the custom G-buffer data.
        before[1860:1876] = ["    if (temp_29 == 5 || temp_29 == 9)"]
        before[1828:1828] = ["    temp_19 = vec4(0.0);", "    if (temp_47 || temp_29 == 12)",
                             "    {", "    " + before[1799], "    }"] + before[1800:1804]
        for i in (1818, 1820, 1822, 1823):
            before[i] = before[i].replace("!temp_31 ? ", "").replace(" : intBitsToFloat(temp_36);", ";")
        before[1817:1817] = ["    temp_14 = vec4(intBitsToFloat(temp_36));", "    if (!temp_31)",
                             "    {", "    " + before[1794], "    }"]
        del before[1799:1804]
        del before[1794]
        # The two alpha terms are enabled for exactly models 5 and 9.
        after[4750 - last:4774 - last] = [" " * 20 + "if (temp_29 == 5 || temp_29 == 9)", " " * 20 + "{"] + [
            line[8:] for line in lines[4767:4772]] + [" " * 20 + "}"]
        after[4707 - last:4723 - last] = [" " * 20 + "if (temp_29 == 5 || temp_29 == 9)"]
    return before + replacement + after


def fold_contact_tests(lines):
    """Fuse runs of six or more tests while their predicate stays constant."""
    i = 0
    result = []
    while i < len(lines):
        m = re.fullmatch(r"( +)if \(!?(temp_\d+)\)", lines[i])
        if not m:
            result.append(lines[i])
            i += 1
            continue
        pad, flag = m.groups()
        j = end = i
        count = 0
        while j < len(lines):
            if lines[j] in (pad + f"if ({flag})", pad + f"if (!{flag})"):
                j = lines.index(pad + "}", j) + 1
                end = j
                count += 1
            elif lines[j].startswith(pad + "temp_") and " = " in lines[j]:
                j += 1
            else:
                break
        if count >= 6 and not any(line.strip().startswith(flag + " = ") for line in lines[i:end]):
            result.extend(fuse(lines, i, end))
            i = end
        else:
            result.append(lines[i])
            i += 1
    return result


def contact_variant(source):
    """Take both zero-length paths, including their projected-mask setup."""
    lines = source.copy()
    taps = [i for i, line in enumerate(lines)
            if "textureLod(" in line and "vec2(fma(" in line and "0.25" in line]
    if len(taps) != 16:
        raise ValueError("Expected two eight-tap contact rays")
    for first in (8, 0):
        start = next(i for i in range(taps[first], -1, -1)
                     if lines[i].lstrip().startswith("if "))
        indent = lines[start].split("if ")[0]
        end = lines.index(indent + "}", start)
        if lines[start + 1] != indent + "{" or taps[first + 7] >= end:
            raise ValueError("Unexpected contact ray scope")

        # Some variants materialize the predicate before a complementary
        # no-hit block. Zero its input so that block still runs.
        for index in range(start - 1, start - 24, -1):
            match = re.fullmatch(indent + r"(temp_\d+) = temp_\d+ \? .+ : (0x3F000000|0\.5);",
                                 lines[index])
            if match:
                break
        else:
            raise ValueError("Unexpected contact length")
        zero = "0" if match[2] == "0x3F000000" else "0.0"
        lines[index] = f"{indent}{match[1]} = {zero};"
        del lines[start:end + 1]

    # The xzw fetch already contains zw in its last two lanes.
    for i, line in enumerate(lines[:-2]):
        if "textureLod(" in line and line.endswith(".xzw;"):
            result, sample = line.split(" = ")
            if lines[i + 2].endswith(" = " + sample[:-5] + ".zw;"):
                lines[i + 2] = lines[i + 2].split(" = ")[0] + " = " + result.strip() + ".yz;"
    return merge_deferred_lighting(fold_contact_tests(lines))


def contact_off(source):
    p = Patch(source, contact=True)
    p.keep(1736, 1742, (1745, 1754), (1755, 1759), (1763, 1775), (1777, 1780))
    p.add(1, '// Bit 5 supplies constant precomputed shadow factors.')
    p.add(1, statement('{} = vec4(intBitsToFloat({}));', 9, 33))
    p.add(1, statement('if (!{})', 28), '{')
    p.keep((1754, 1755, 1))
    p.add(1, '}')
    p.add(1, statement('{} = {}.x;', 35, 9))
    p.add(1, statement('{} = {}.y;', 36, 9))
    p.keep(1782)
    p.add(1, statement('{} = {}.z;', 38, 9))
    p.keep(1784)
    p.add(1, statement('{} = {}.w;', 40, 9))
    p.keep((1786, 1788))
    p.add(1, statement('{} = {} >= 2 && {} <= 9;', 43, 27, 27))
    p.keep((1789, 1792))
    p.add(1, '// Models 2 through 9 consume custom data. Model 12 also reads raw X.')
    p.add(1, statement('{} = vec4(0.0);', 14))
    p.add(1, statement('if ({} || {} == 12)', 43, 27), '{')
    p.keep((1759, 1760, 1))
    p.add(1, '}')
    p.keep((1760, 1763), (1792, 1815))
    p.add(1, '// The nested model dispatch selects exactly 5 and 9 here and in both alpha terms.')
    p.add(1, statement('if ({} == 5 || {} == 9)', 27, 27), '{')
    p.keep((1833, 1875), (1876, 1896), (1897, 1926))
    p.add(2, '// Both paths use the same projected shadow mask at LOD zero.')
    p.add(2, statement('if (!{} || {})', 121, 123))
    p.keep((1931, 1933))
    p.add(2, '}')
    p.keep(1963, (1965, 1969), (1970, 1979))
    p.add(3, statement('{} = {}.x;', 113, 130))
    p.add(3, statement('{} = {}.y;', 114, 130))
    p.add(3, statement('{} = {}.z;', 115, 130))
    p.add(3, statement('{} = {}.w;', 116, 130))
    p.keep((1980, 1982), 1986)
    p.add(2, statement('{} = {};', 165, 114))
    p.keep(1992, 1998)
    p.add(2, statement('{} = {};', 169, 116))
    p.keep((1946, 1948))
    p.add(3, statement('{} = {}.x;', 60, 130))
    p.add(3, statement('{} = {}.y;', 61, 130))
    p.add(3, statement('{} = {}.z;', 62, 130))
    p.add(3, statement('{} = {}.w;', 63, 130))
    p.keep((2003, 2005), 2009, 2014, (2019, 2028), (2029, 2031), 2032, (2034, 2041))
    p.keep((2042, 2046))
    p.add(3, '// Use the zero-length contact ray path. Keep the projected shadow terms.')
    p.add(3, statement('{} = {};', 285, 159))
    p.add(3, statement('{} = {} > (-({}));', 288, 159, 181))
    p.add(3, statement('{} = {} ? {} : 0.0;', 295, 288, 169))
    p.add(3, statement('{} = {} ? {} : 0.0;', 296, 288, 181))
    p.add(3, statement('{} = 0.0;', 297))
    p.keep((2261, 2324), (2345, 2347), (2329, 2334, 1), (2338, 2339, 1), (2343, 2345, 1), 2347)
    p.keep((2349, 2351, 1), (2355, 2356, 1), (2360, 2361, 1), (1872, 1875, 4), (2326, 2328))
    p.keep((2329, 2334, 1), 2336, (2338, 2339, 1), 2341, (2343, 2345, 1), (2349, 2351, 1), 2353)
    p.keep((2355, 2356, 1), 2358, (2360, 2361, 1), (2363, 2461))
    p.add(0, fuse(p.lines, 2461, 2473))
    p.keep(2473)
    p.add(0, fuse(p.lines, 2474, 2503))
    p.keep((2503, 2506))
    p.add(0, fuse(p.lines, 2506, 2558))
    p.keep(2558)
    p.add(0, fuse(p.lines, 2559, 2570))
    p.keep((2570, 2594), 2595)
    p.add(3, statement('if ({})', 122), '{')
    p.keep((2600, 2602, 1), (1872, 1875, 2), 2598, (2600, 2602, 1), (2605, 2607), 2608)
    p.keep((2610, 2618), (2619, 2622), (2623, 2625), (2626, 2630))
    p.add(3, '}')
    p.add(3, '// Zero contact length for the alternate shading path as well.')
    p.keep((2824, 2920), (2941, 2943), (2925, 2930, 1), (2934, 2935, 1), (2939, 2941, 1), 2943)
    p.keep((2945, 2947, 1), (2951, 2952, 1), (2956, 2957, 1), (1872, 1875, 4), (2922, 2924))
    p.keep((2925, 2930, 1), 2932, (2934, 2935, 1), 2937, (2939, 2941, 1), (2945, 2947, 1), 2949)
    p.keep((2951, 2952, 1), 2954, (2956, 2957, 1), (2959, 3032))
    p.add(4, '// Dispatch the four-bit shading model directly. Models 10 and 11 use model 1 lighting.')
    p.add(4, statement('if ({} == 1 || {} == 10 || {} == 11)', 27, 27, 27), '{')
    p.keep((4677, 4740, -3))
    p.add(-3, fuse(p.lines, 4740, 4752))
    p.keep((4752, 4753, -3))
    p.add(-3, fuse(p.lines, 4753, 4783))
    p.keep((4783, 4786, -3))
    p.add(-3, fuse(p.lines, 4786, 4840))
    p.keep((4840, 4843, -3))
    p.add(-3, fuse(p.lines, 4843, 4854))
    p.keep((4854, 4865, -3))
    p.add(4, '}', statement('else if ({} == 2)', 27))
    p.keep((4869, 4934, -2))
    p.add(-2, fuse(p.lines, 4934, 4944))
    p.keep((4944, 4951, -2))
    p.add(-2, fuse(p.lines, 4951, 4979))
    p.keep((4979, 4982, -2))
    p.add(-2, fuse(p.lines, 4982, 5038))
    p.keep((5038, 5057, -2))
    p.add(4, statement('else if ({} == 3)', 27))
    p.keep((4463, 4522, -2))
    p.add(-2, fuse(p.lines, 4522, 4533))
    p.keep((4533, 4534, -2))
    p.add(-2, fuse(p.lines, 4534, 4564))
    p.keep((4564, 4565, -2))
    p.add(-2, fuse(p.lines, 4565, 4621))
    p.keep((4621, 4639, -2))
    p.add(4, '}', statement('else if ({} == 4)', 27))
    p.keep((4078, 4166, -3))
    p.add(-3, fuse(p.lines, 4166, 4180))
    p.keep((4180, 4214, -3))
    p.add(-3, fuse(p.lines, 4214, 4270))
    p.keep((4270, 4315, -3), (4279, 4281, -3), (4319, 4321, -2), (4323, 4325, -3))
    p.keep((1873, 1875, 4), (4317, 4318, -3), (4319, 4321, -2), (4324, 4327, -3))
    p.keep((4191, 4193, -3), (4331, 4335, -2), (4337, 4339, -3), (1873, 1875, 4))
    p.keep((4329, 4330, -3), (4331, 4335, -2), (4338, 4345, -3), (4279, 4281, -3))
    p.keep((4349, 4354, -2), (4356, 4358, -3), (1873, 1875, 4), (4347, 4348, -3))
    p.keep((4349, 4354, -2), (4357, 4366, -3))
    p.add(-3, fuse(p.lines, 4366, 4375))
    p.keep((4375, 4393, -3), (4191, 4193, -3), (4397, 4401, -2), (4403, 4405, -3))
    p.keep((1873, 1875, 4), (4395, 4396, -3), (4397, 4401, -2), (4404, 4407, -3))
    p.add(5, statement('if ({})', 1345), '{')
    p.keep((4411, 4414, -2), (1872, 1875, 4), (4409, 4410, -3), (4411, 4414, -2))
    p.keep((4416, 4459, -3))
    p.add(4, '}', statement('else if ({} == 5)', 27))
    p.keep((3745, 3815, -3))
    p.add(-3, fuse(p.lines, 3815, 3865))
    p.keep((3865, 3876, -3))
    p.add(-3, fuse(p.lines, 3876, 3886))
    p.keep((3886, 3889, -3))
    p.add(-3, fuse(p.lines, 3889, 3899))
    p.keep((3899, 3909, -3), (3915, 3917, -3), (3913, 3915, -2), (3917, 3918, -3))
    p.keep((3919, 3922, -2), (3924, 3926, -3), (1873, 1875, 4), (3911, 3912, -3))
    p.keep((3913, 3915, -2), (3919, 3922, -2), (3925, 3927, -3))
    p.add(-3, fuse(p.lines, 3927, 4041))
    p.keep((4041, 4043, -3))
    p.add(-3, fuse(p.lines, 4043, 4061))
    p.keep((4061, 4075, -3))
    p.add(4, '}', statement('else if ({} == 6)', 27))
    p.keep((3539, 3604, -1))
    p.add(-1, fuse(p.lines, 3604, 3635))
    p.keep((3635, 3636, -1))
    p.add(-1, fuse(p.lines, 3636, 3710))
    p.keep((3710, 3728, -1))
    p.add(4, '}', statement('else if ({} == 7)', 27))
    p.keep((3466, 3535, -2))
    p.add(4, '}', statement('else if ({} == 8)', 27))
    p.keep((3259, 3325, -2))
    p.add(-2, fuse(p.lines, 3325, 3338))
    p.keep((3338, 3339, -2))
    p.add(-2, fuse(p.lines, 3339, 3380))
    p.keep((3380, 3381, -2))
    p.add(-2, fuse(p.lines, 3381, 3440))
    p.keep((3440, 3463, -2))
    p.add(4, '}', statement('else if ({} == 9)', 27))
    p.keep((3047, 3079, -2), (3163, 3164, -2))
    p.add(5, '{')
    p.keep((3083, 3085, -1), (1872, 1875, 4), (3081, 3082, -2), (3083, 3085, -1))
    p.keep((3087, 3119, -2))
    p.add(-2, fuse(p.lines, 3119, 3162))
    p.keep((3162, 3163, -2))
    p.add(-2, fuse(p.lines, 3163, 3233))
    p.keep((3233, 3253, -2), (1872, 1875, 3), (4663, 4672, -3))
    p.add(4, '}')
    p.keep((5060, 5074))
    p.add(4, statement('if ({} == 5 || {} == 9)', 27, 27), '{')
    p.keep((5092, 5108), (5109, 5117))
    p.add(4, statement('if ({} == 5 || {} == 9)', 27, 27), '{')
    p.keep((5134, 5140, -1), (5142, 5174))
    return merge_deferred_lighting(p.finish())


def decal_normal(source):
    p = Patch(source, ((0, 1), (14, 9), (15, 14), (214, 15), (215, 34), (219, 56), (222, 58)))
    p.keep((316, 330))
    p.add(1, vector(2, 15, 20, 'temp_14', 3))
    p.keep(330)
    p.add(1, vector(2, 24, 27, 'temp_23', 2))
    p.keep((331, 346))
    p.bind(346, 1, 21)
    p.bind(347, 1, 20)
    p.bind(348, 1, 22)
    p.keep((349, 374))
    p.bind(374, 1, 27)
    p.keep((375, 390), (398, 425), (426, 437), (440, 446), (449, 451))
    p.add(3, '// The nonzero branch always uses mask 7, enabling all three decal textures.')
    p.keep(474, 481, 599)
    sample_decals(p, 4, 12, 137, 140, (207, 210, 213), 198)
    p.keep((689, 714))
    p.add(1, low_word(3, 228, 227))
    p.keep(714)
    p.add(1, high_word(3, 230, 228, 227))
    p.add(1, vector(3, 231, 238, 'temp_229'))
    p.add(1, indirect(228, 230, 242, 4))
    p.keep((715, 719))
    p.add(1, vector(3, 253, 260, 'temp_249'))
    p.add(1, vector(3, 264, 271, 'temp_252'))
    p.keep((719, 722))
    p.add(1, vector(2, 278, 279, 'floatBitsToInt(temp_12) * 0x250 + 0x1B0', 1))
    p.keep((722, 726))
    p.bind(726, 1, 241, 248, 263, 274, 262, 273, 260, 271, 261, 272)
    p.keep(727)
    p.bind(728, 1, 239, 246)
    p.bind(729, 1, 238, 245)
    p.bind(730, 1, 240, 247)
    p.keep((731, 756))
    p.bind(756, 1, 28)
    p.keep((757, 765))
    p.bind(765, 1, 279)
    p.keep((766, 775))
    return p.finish()


def decal_volume(source):
    p = Patch(source, ((0, 1), (19, 9), (26, 36), (44, 44), (47, 52), (48, 60), (83, 62), (84, 67), (332, 69)))
    p.types.update(dict.fromkeys((30, 31, 32, 33, 34), 'int'))
    p.keep((423, 437), (438, 442))
    p.add(1, '// The 0x250-byte material stride and vector offsets are 16-byte multiples.')
    p.add(1, '// Component offsets fit in the low word. Test carry once at the final address.')
    p.keep((442, 446))
    p.add(1, vector(2, 20, 25, 'temp_17', 3, aligned=True))
    p.keep((446, 448))
    p.add(1, vector(2, 30, 35, 'temp_18', 3, aligned=True))
    p.add(1, vector(2, 38, 43, 'temp_19', 3, aligned=True))
    p.add(1, vector(2, 46, 51, 'temp_28', 3, aligned=True))
    p.add(1, vector(2, 54, 59, 'temp_29', 3, aligned=True))
    p.keep((453, 468))
    p.bind(468, 1, 53, 51, 52, replace={34: '@', 32: '@', 33: '@'})
    p.keep(469)
    p.bind(470, 1, 45)
    p.add(1, vector(2, 80, 85, 'temp_78', 3, aligned=True))
    p.bind(471, 1, 25, 35, 59)
    p.keep(472)
    p.bind(473, 1, 26, 36, 60)
    p.add(1, vector(2, 91, 96, 'temp_89', 3, aligned=True))
    p.bind(474, 1, 27, 37, 61)
    p.add(1, vector(2, 100, 105, 'temp_16', 3, aligned=True))
    p.keep((475, 477))
    p.bind(477, 1, 52, 52, 44, 44, replace={33: '@', 31: '@'})
    p.keep((478, 485))
    p.bind(485, 1, 51, 51, 43, 43, replace={32: '@', 30: '@'})
    p.bind(486, 1, 53, 53, replace={34: '@'})
    p.keep((487, 510))
    p.add(1, low_word(2, 143, 142))
    p.add(1, high_word(2, 144, 143, 142))
    p.keep(510)
    p.add(1, indirect(143, 144, 146, 3))
    p.keep((511, 519))
    p.bind(519, 1, 86, 106, 97)
    p.bind(520, 1, 85, 105, 96)
    p.keep(521)
    p.bind(522, 1, 87, 107, 98)
    p.keep((523, 566))
    p.bind(566, 1, 148)
    p.keep((567, 587), (596, 626), (627, 640), (645, 652), (655, 659))
    p.add(3, '// The nonzero branch always uses mask 7, enabling all three decal textures.')
    sample_decals(p, 12, 19, 272, 273, (352, 351, 353), 342)
    p.keep(853, (873, 900))
    p.bind(900, 1, 150)
    p.keep((901, 929), (931, 935), (939, 944))
    p.add(1, vector(2, 399, 400, 'temp_16 + 0x1B0', 1))
    p.keep((944, 960), (935, 937), 960, (929, 931), 961, (937, 939), (962, 970))
    p.bind(970, 1, 149)
    p.keep((971, 979))
    p.bind(979, 1, 400)
    p.keep((980, 989))
    return p.finish()


def lightmap(source):
    p = Patch(source, material=True, mask=True)
    p.keep((321, 454))
    p.add(2, '// A nonzero decal mask enables all three samples.')
    p.add(2, statement('if ({})', 107), '{')
    p.keep((459, 772))
    return p.finish()


def unsigned_fraction(lines):
    """Drop the sign selection only when every use immediately takes abs."""
    for i, line in enumerate(lines):
        match = re.fullmatch(r"    (temp_\d+) = !\(!\((temp_\d+) < 0\.0\)\) \? \(-\((temp_\d+)\)\) : \3;", line)
        if not match:
            continue
        result, _, fraction = match.groups()
        symbol = re.compile(rf"\b{result}\b")
        users = [j for j in range(i + 1, len(lines)) if symbol.search(lines[j])]
        if all(not symbol.search(lines[j].replace(f"abs({result})", "")) for j in users):
            for j in users:
                lines[j] = lines[j].replace(f"abs({result})", fraction)
            lines[i] = ""
    return lines


def native_lightmap(source):
    """Schedule native lightmap and material words at their sole consumers.

    The pinned layouts use aligned row offsets (0x250-byte material records
    and 16-byte lightmap rows). Lane offsets are at most 12 bytes, so their
    unsigned sum cannot wrap before addition to the descriptor base. One
    carry against that base is sufficient, including across a 4 GiB boundary.
    """
    layout = digest(("\n".join(source) + "\n").encode("utf-8"))
    if layout == "5862d636dc572afb":
        first, last = 523, 762
        groups = ((2, 40, 3, 34, 0), (2, 52, 2, 43, 0),
                  (3, 236, 4, 229, 0), (3, 247, 4, 232, 0),
                  (3, 262, 4, 254, 0), (3, 273, 4, 253, 0))
        final, material = 297, 21
    elif layout == "ffd83f312dae477d":
        first, last = 557, 810
        groups = ((2, 22, 1, 19, 76), (2, 29, 3, 23, 0), (2, 36, 2, 32, 0),
                  (3, 253, 4, 241, 0), (3, 260, 4, 239, 0),
                  (3, 273, 4, 264, 0), (3, 284, 4, 265, 0))
        final, material = 289, 18
    else:
        raise ValueError(f"Unexpected native lightmap layout {layout}")

    lines = source.copy()
    block = lines[first:last]
    decals(block)
    lines[first:last] = block
    loads = {}
    for slot, start, count, offset, lane in groups:
        for i in range(count):
            extra = lane + i * 4
            address = temp(offset) + (f" + {extra}" if extra else "")
            loads[temp(start + i)] = f"materialWord(fp_c16.data[{slot}].xy, {address})"
    loads[temp(final)] = f"materialWord(fp_c16.data[2].xy, floatBitsToInt({temp(material)}) * 0x250 + 0x1B0)"
    for result, expression in loads.items():
        start = next(i for i, line in enumerate(lines) if line.startswith(f"    {result} = LoadMultiNative("))
        symbol = re.compile(rf"\b{result}\b")
        users = [i for i in range(start + 1, len(lines)) if symbol.search(lines[i])]
        if len(users) != 1 or len(symbol.findall(lines[users[0]])) != 1:
            raise ValueError(f"Expected one lightmap word consumer for {result}")
        i = users[0]
        lines[i] = lines[i].replace(f"intBitsToFloat({result})", f"uintBitsToFloat({expression})")
        lines[i] = symbol.sub(f"int({expression})", lines[i])
        lines[start] = ""
    unsigned_fraction(lines)
    for i, line in enumerate(lines):
        # The shifted index minus itself is the original 15-row stride.
        lines[i] = re.sub(r"\((floatBitsToInt\(temp_\d+\)) << 4\) \+ ~\1 \+ 1", r"\1 * 15", line)
    main = lines.index("void main()")
    return lines[:main] + material_helper() + [""] + lines[main:]


def lightmap_variant(source):
    p = Patch(source, ((0, 1), (10, 4), (11, 12), (12, 17), (217, 18),
                       (218, 37), (222, 59), (241, 61)), mask=True)
    p.keep((321, 331))
    p.add(1, vector(2, 11, 13, 'temp_10 + 64', 1, component=12))
    p.keep(331)
    p.add(1, vector(2, 15, 20, 'temp_14', 3))
    p.keep(332)
    p.add(1, vector(2, 24, 27, 'temp_23', 2))
    p.keep((333, 344))
    p.bind(344, 1, 13)
    p.keep(345)
    p.bind(346, 1, 20)
    p.bind(347, 1, 21)
    p.keep(348)
    p.bind(349, 1, 22)
    p.keep((350, 377))
    p.bind(377, 1, 27)
    p.keep((378, 457))
    p.add(3, '// A nonzero decal mask selects all three textures (mask 7).')
    p.keep((460, 716))
    p.add(1, low_word(3, 234, 233))
    p.keep(716)
    p.add(1, high_word(3, 236, 234, 233))
    p.add(1, vector(3, 237, 244, 'temp_235'))
    p.add(1, indirect(234, 236, 248, 4))
    p.keep((717, 721))
    p.add(1, vector(3, 259, 266, 'temp_256'))
    p.add(1, vector(3, 270, 277, 'temp_255'))
    p.keep((721, 752))
    p.add(1, vector(2, 300, 301, 'floatBitsToInt(in_attr4.x) * 0x250 + 0x1B0', 1))
    p.bind(752, 1, 247, 254, 280, 269, 279, 268, 277, 266, 278, 267)
    p.bind(753, 1, 245, 252)
    p.bind(754, 1, 244, 251)
    p.bind(755, 1, 246, 253)
    p.keep((756, 763))
    p.bind(763, 1, 28)
    p.keep((764, 772))
    p.bind(772, 1, 301)
    p.keep((773, 782))
    return p.finish()


def lightmap_a(source):
    p = Patch(source, ((0, 1), (3, 9), (13, 14), (208, 16), (209, 34), (213, 56), (232, 58)), mask=True)
    p.keep((312, 315))
    p.add(1, vector(2, 4, 9, 'temp_3', 3))
    p.keep((315, 325))
    p.add(1, vector(2, 22, 25, 'temp_21', 2))
    p.keep((325, 340))
    p.bind(340, 1, 10)
    p.keep(341)
    p.bind(342, 1, 9)
    p.bind(343, 1, 11)
    p.keep((344, 370))
    p.bind(370, 1, 25)
    p.keep((371, 440))
    p.add(3, '// This branch has decal mask 7. All three decal reads are enabled.')
    p.keep((443, 693))
    p.add(1, low_word(3, 222, 221))
    p.add(1, high_word(3, 223, 222, 221))
    p.keep(693)
    p.add(1, indirect(222, 223, 225, 4))
    p.add(1, vector(3, 232, 239, 'temp_224'))
    p.keep((694, 698))
    p.add(1, vector(3, 247, 254, 'temp_246'))
    p.add(1, vector(3, 258, 265, 'temp_245'))
    p.keep((698, 729))
    p.add(1, vector(2, 288, 289, 'floatBitsToInt(temp_1) * 0x250 + 0x1B0', 1))
    p.bind(729, 1, 242, 231, 268, 257, 267, 256, 265, 254, 266, 255)
    p.bind(730, 1, 240, 229)
    p.bind(731, 1, 239, 228)
    p.bind(732, 1, 241, 230)
    p.keep((733, 740))
    p.bind(740, 1, 26)
    p.keep((741, 749))
    p.bind(749, 1, 289)
    p.keep((750, 759))
    return p.finish()


def lightmap_b(source):
    p = Patch(source, ((0, 1), (3, 9), (13, 14), (216, 16), (217, 34), (221, 56), (240, 58)), mask=True)
    p.keep((320, 323))
    p.add(1, vector(2, 4, 9, 'temp_3', 3))
    p.keep((323, 333))
    p.add(1, vector(2, 22, 25, 'temp_21', 2))
    p.keep((333, 345))
    p.bind(345, 1, 9)
    p.bind(346, 1, 10)
    p.bind(347, 1, 11)
    p.keep((348, 383))
    p.bind(383, 1, 25)
    p.keep((384, 463))
    p.add(3, '// This branch has decal mask 7. All three decal reads are enabled.')
    p.keep((466, 711))
    p.add(1, low_word(3, 230, 229))
    p.add(1, high_word(3, 231, 230, 229))
    p.keep(711)
    p.add(1, indirect(230, 231, 233, 4))
    p.add(1, vector(3, 240, 247, 'temp_232'))
    p.keep((712, 716))
    p.add(1, vector(3, 255, 262, 'temp_254'))
    p.add(1, vector(3, 266, 273, 'temp_253'))
    p.keep((716, 747))
    p.add(1, vector(2, 296, 297, 'floatBitsToInt(temp_1) * 0x250 + 0x1B0', 1))
    p.bind(747, 1, 250, 239, 276, 265, 275, 264, 273, 262, 274, 263)
    p.bind(748, 1, 248, 237)
    p.bind(749, 1, 247, 236)
    p.bind(750, 1, 249, 238)
    p.keep((751, 758))
    p.bind(758, 1, 26)
    p.keep((759, 767))
    p.bind(767, 1, 297)
    p.keep((768, 777))
    return p.finish()


def volume_pairs(source):
    p = Patch(source, mask=True)
    p.keep((339, 498))
    p.add(3, '// This branch has decal mask 7. All three decal reads are enabled.')
    p.keep((501, 764), (766, 772), (774, 796))
    p.add(1, '// Read the remaining coefficient pairs just before evaluating each channel.')
    p.keep((764, 766), 796, (772, 774), (797, 824))
    return p.finish()


def volume_mask(source):
    p = Patch(source, ((0, 1), (13, 12), (18, 29), (26, 31), (27, 36), (317, 38)), mask=True)
    p.types.update(dict.fromkeys((9, 10, 11, 12, 13, 29), 'int'))
    p.keep((396, 408))
    p.add(1, vector(2, 9, 14, 'temp_7', 3))
    p.add(1, vector(2, 17, 22, 'temp_8', 3))
    p.keep((413, 417))
    p.add(1, vector(2, 29, 31, 'temp_7 + 32', 1, component=8))
    p.add(1, vector(2, 32, 34, 'temp_7 + 16', 1, component=8))
    p.add(1, vector(2, 35, 37, 'temp_7 + 0x120', 1, component=8))
    p.add(1, vector(2, 38, 40, 'temp_7 + 0x130', 1, component=8))
    p.add(1, vector(2, 41, 43, 'temp_7 + 48', 1, component=8))
    p.add(1, vector(2, 44, 46, 'temp_7 + 64', 1, component=8))
    p.keep((418, 420))
    p.bind(420, 1, 24, 22, 23, replace={13: '@', 11: '@', 12: '@'})
    p.keep((421, 426))
    p.add(1, low_word(2, 55, 54))
    p.add(1, high_word(2, 56, 55, 54))
    p.keep(426)
    p.add(1, indirect(55, 56, 58, 3))
    p.bind(427, 1, 16)
    p.keep((428, 431))
    p.bind(431, 1, 23, 23, 15, 15, replace={12: '@', 10: '@'})
    p.bind(432, 1, 22, 22, 14, 14, replace={11: '@', 9: '@'})
    p.keep(433)
    p.bind(434, 1, 24, 24, replace={13: '@'})
    p.keep((435, 497))
    p.bind(497, 1, 46, 43, 34, 31, 37, 37, 40, 46, 43, 34, 31, 37, 37, 40, replace={29: '@'})
    p.keep((498, 514))
    p.bind(514, 1, 60)
    p.keep((515, 573), (574, 599))
    p.add(2, '// Nonzero decal coverage selects mask 7 and all three samples.')
    p.add(2, statement('if ({})', 195), '{')
    p.keep((604, 863))
    p.bind(865, 1, 62)
    p.keep((866, 897), (899, 911))
    p.add(1, vector(2, 353, 354, 'floatBitsToInt(temp_6) * 0x250 + 0x1B0', 1))
    p.keep((911, 914))
    p.add(1, '// Fetch the remaining two coefficient pairs as each channel is evaluated.')
    p.keep((863, 865), 914, (897, 899), (915, 923))
    p.bind(923, 1, 61)
    p.keep((924, 932))
    p.bind(932, 1, 354)
    p.keep((933, 942))
    return p.finish()


def volume_mask_variant(source):
    p = Patch(source, ((0, 1), (17, 17), (27, 25), (61, 30), (77, 41),
                       (86, 51), (124, 58), (368, 60)), mask=True)
    p.types.update(dict.fromkeys((83, 84, 85, 102, 103, 104, 105, 106, 121, 122, 123, 124, 125, 126, 174), 'int'))
    p.types[176] = 'precise float'
    p.keep((459, 480))
    p.add(1, vector(2, 18, 23, 'temp_16', 3))
    p.add(1, vector(2, 26, 31, 'temp_17', 3))
    p.keep((480, 490))
    p.add(1, vector(2, 44, 49, 'temp_41', 3))
    p.keep((490, 506))
    p.bind(506, 1, 50, 32, 24)
    p.bind(507, 1, 49, 31, 23)
    p.bind(508, 1, 51, 33, 25)
    p.keep((509, 521))
    p.add(1, vector(2, 83, 88, 'temp_15', 3))
    p.keep((524, 535))
    p.add(1, vector(2, 102, 107, 'temp_98', 3))
    p.add(1, vector(2, 110, 115, 'temp_101', 3))
    p.keep((540, 543))
    p.add(1, vector(2, 121, 126, 'temp_100', 3))
    p.add(1, vector(2, 129, 134, 'temp_118', 3))
    p.bind(549, 1, 117)
    p.keep((550, 555))
    p.bind(555, 1, 109, 107, 108, replace={104: '@', 102: '@', 103: '@'})
    p.bind(556, 1, 108, 108, 116, 116, replace={103: '@', 106: '@'})
    p.bind(557, 1, 107, 107, 115, 115, replace={102: '@', 105: '@'})
    p.bind(558, 1, 109, 109, replace={104: '@'})
    p.keep((559, 586))
    p.add(1, low_word(2, 174, 173))
    p.add(1, high_word(2, 175, 174, 173))
    p.bind(506, 1, 134, 88, 126, replace={68: 'temp_176', 35: 'temp_97', 40: 'temp_120', 34: 'temp_119'})
    p.add(1, indirect(174, 175, 177, 3))
    p.keep((587, 589))
    p.bind(589, 1, 135, 89, 127, replace={125: '@', 84: '@', 122: '@'})
    p.bind(590, 1, 136, 90, 128, replace={126: '@', 85: '@', 123: '@'})
    p.bind(591, 1, 135, 89, 127, replace={125: '@', 84: '@', 122: '@'})
    p.keep(592)
    p.bind(593, 1, 134, 88, 126, replace={174: 'temp_176', 124: '@', 83: '@', 121: '@'})
    p.bind(594, 1, 136, 90, 128, replace={126: '@', 85: '@', 123: '@'})
    p.keep((595, 640))
    p.bind(640, 1, 179)
    p.keep((641, 699), (700, 723))
    p.add(2, '// Nonzero decal coverage selects mask 7 and all three samples.')
    p.add(2, statement('if ({})', 283), '{')
    p.keep((728, 971))
    p.bind(971, 1, 181)
    p.keep((972, 1001), (1003, 1009), (1011, 1016))
    p.add(1, vector(2, 426, 427, 'temp_15 + 0x1B0', 1))
    p.keep((1016, 1033))
    p.add(1, '// Fetch the remaining two coefficient pairs as each channel is evaluated.')
    p.keep((1001, 1003), 1033, (1009, 1011), (1034, 1042))
    p.bind(1042, 1, 180)
    p.keep((1043, 1051))
    p.bind(1051, 1, 427)
    p.keep((1052, 1061))
    return p.finish()


def volume_pairs_variant(source):
    p = Patch(source, mask=True)
    p.keep((357, 489), (490, 525))
    p.add(2, '// Nonzero decal coverage selects mask 7 and all three samples.')
    p.add(2, statement('if ({})', 97), '{')
    p.keep((530, 796), (798, 804), (806, 853))
    p.add(1, '// Fetch the remaining two coefficient pairs as each channel is evaluated.')
    p.keep((796, 798), 853, (804, 806), (854, 881))
    return p.finish()


def lightmap_c(source):
    p = Patch(source, ((0, 1), (19, 9), (20, 14), (216, 15), (217, 16), (220, 34), (222, 58)), mask=True)
    p.keep((329, 352))
    p.add(1, vector(2, 20, 25, 'temp_19', 3))
    p.keep(352)
    p.add(1, vector(2, 29, 32, 'temp_28', 2))
    p.keep((353, 361))
    p.bind(361, 1, 25)
    p.bind(362, 1, 26)
    p.bind(363, 1, 27)
    p.keep((364, 372))
    p.bind(372, 1, 32)
    p.keep((373, 470))
    p.add(2, '// Nonzero decal coverage selects mask 7 and all three samples.')
    p.add(2, statement('if ({})', 114), '{')
    p.keep((475, 722))
    p.add(1, low_word(3, 230, 229))
    p.keep(722)
    p.add(1, high_word(3, 232, 230, 229))
    p.keep((723, 726))
    p.add(1, vector(3, 236, 243, 'temp_231'))
    p.add(1, indirect(230, 232, 247, 4))
    p.keep((726, 728))
    p.add(1, vector(3, 256, 263, 'temp_254'))
    p.add(1, vector(3, 267, 274, 'temp_255'))
    p.add(1, vector(2, 278, 279, 'floatBitsToInt(temp_18) * 0x250 + 0x1B0', 1))
    p.keep((728, 758))
    p.bind(758, 1, 246, 253, 277, 266, 276, 265, 274, 263, 275, 264)
    p.bind(759, 1, 244, 251)
    p.bind(760, 1, 243, 250)
    p.bind(761, 1, 245, 252)
    p.keep((762, 770))
    p.bind(770, 1, 33)
    p.keep((771, 779))
    p.bind(779, 1, 279)
    p.keep((780, 789))
    return p.finish()


def decals_a(source):
    p = Patch(source, material=True, mask=True)
    p.keep((330, 458), (459, 479))
    p.add(2, '// A nonzero decal mask enables all three samples.')
    p.add(2, statement('if ({})', 111), '{')
    p.keep((484, 805))
    return p.finish()


def decals_b(source):
    p = Patch(source, material=True, mask=True)
    p.keep((333, 468), (469, 484))
    p.add(2, '// A nonzero decal mask enables all three samples.')
    p.add(2, statement('if ({})', 115), '{')
    p.keep((489, 811))
    return p.finish()


def decals_c(source):
    p = Patch(source, material=True, mask=True)
    p.keep((348, 491), (492, 510))
    p.add(2, '// A nonzero decal mask enables all three samples.')
    p.add(2, statement('if ({})', 130), '{')
    p.keep((515, 827))
    return p.finish()


def forward(source):
    p = Patch(source, ((0, 1), (10, 4), (11, 5), (12, 20), (14, 28),
                       (41, 61), (89, 129), (90, 91), (91, 97), (119, 103), (120, 99)))
    p.types.update(dict.fromkeys((149, 215), 'int'))
    p.keep((1028, 1043))
    p.add(1, vector(5, 11, 13, 'floatBitsToInt(temp_4) * 0x250 + 64', 1, component=12))
    p.keep(1043)
    p.add(1, low_word(6, 15, 14))
    p.keep(1044)
    p.add(1, vector(7, 17, 20, 0, split=True))
    p.add(1, vector(7, 24, 28, 16, split=True))
    p.keep((1045, 1047))
    p.add(1, high_word(6, 34, 15, 14))
    p.add(1, indirect(15, 34, 35, 4))
    p.keep((1047, 1081))
    p.add(1, vector(6, 69, 76, 'temp_10'))
    p.add(1, vector(6, 80, 87, 'temp_67'))
    p.add(1, vector(6, 91, 98, 'temp_68'))
    p.keep((1081, 1104))
    p.bind(1104, 1, 13)
    p.keep((1105, 1147))
    p.add(1, vector(7, 149, 153, 48, split=True))
    p.add(1, vector(7, 157, 161, 64, split=True))
    p.add(1, vector(7, 165, 169, 80, split=True))
    p.add(1, vector(7, 173, 177, 32, split=True))
    p.keep(1149)
    p.add(1, vector(7, 182, 185, 96, 3, split=True))
    p.keep((1150, 1155))
    p.bind(1155, 1, 76, 38)
    p.keep((1156, 1177))
    p.add(1, vector(5, 215, 217, 'floatBitsToInt(temp_4) * 0x250 + 0x170', 1, component=12))
    p.bind(1178, 1, 161, 162, replace={222: 'temp_218'})
    p.keep((1179, 1182))
    p.add(1, substitute(p.lines[1182].strip().rsplit(",", 1)[0] + ", temp_218));", (164, 163)))
    p.bind(1183, 1, 90, 101, 89, 100, 87, 98, 88, 99, 79, 41)
    p.keep((1184, 1186))
    p.bind(1186, 1, 78, 40, 187, 180, 179, 177, 178, 172, 171, 169, 170)
    p.keep((1187, 1189))
    p.bind(1189, 1, 77, 39, 186, 31, 30, 28, 29)
    p.keep((1190, 1193))
    p.bind(1193, 1, 185, 23, 22, 20, 21, 156, 155, 153, 154, replace={218: '@', 149: '@'})
    p.keep((1194, 1197))
    p.add(1, statement('{} = intBitsToFloat({});', 237, 154))
    p.add(1, statement('{} = intBitsToFloat({});', 241, 154))
    return forward_lights(p, 0)


def forward_variant(source):
    p = Patch(source, ((0, 1), (8, 8), (9, 16), (10, 17), (11, 25),
                       (36, 58), (89, 126), (90, 88), (91, 94), (119, 100), (120, 96)))
    p.types.update(dict.fromkeys((146, 212), 'int'))
    p.keep((1028, 1041))
    p.add(1, vector(7, 9, 12, 0, split=True))
    p.keep(1041)
    p.add(1, vector(7, 17, 21, 16, split=True))
    p.keep(1042)
    p.add(1, low_word(6, 26, 25))
    p.keep(1043)
    p.add(1, high_word(6, 28, 26, 25))
    p.add(1, indirect(26, 28, 29, 4))
    p.keep((1044, 1076))
    p.add(1, vector(6, 61, 68, 'temp_36'))
    p.add(1, vector(6, 72, 79, 'temp_16'))
    p.add(1, vector(6, 83, 90, 'temp_60'))
    p.keep((1076, 1147))
    p.add(1, vector(7, 146, 150, 48, split=True))
    p.add(1, vector(7, 154, 158, 64, split=True))
    p.add(1, vector(7, 162, 166, 80, split=True))
    p.add(1, vector(7, 170, 174, 32, split=True))
    p.keep(1149)
    p.add(1, vector(7, 179, 182, 96, 3, split=True))
    p.keep((1150, 1155))
    p.bind(1155, 1, 79, 32)
    p.keep((1156, 1177))
    p.add(1, vector(5, 212, 214, 'floatBitsToInt(in_attr4.x) * 0x250 + 0x170', 1, component=12))
    p.bind(1178, 1, 158, 159, replace={219: 'temp_215'})
    p.keep((1179, 1182))
    p.add(1, substitute(p.lines[1182].strip().rsplit(",", 1)[0] + ", temp_215));", (161, 160)))
    p.bind(1183, 1, 71, 93, 70, 92, 68, 90, 69, 91, 82, 35)
    p.keep((1184, 1186))
    p.bind(1186, 1, 81, 34, 184, 177, 176, 174, 175, 169, 168, 166, 167)
    p.keep((1187, 1189))
    p.bind(1189, 1, 80, 33, 183, 24, 23, 21, 22)
    p.keep((1190, 1193))
    p.bind(1193, 1, 182, 15, 14, 12, 13, 153, 152, 150, 151, replace={215: '@', 146: '@'})
    p.keep((1194, 1197))
    p.add(1, statement('{} = intBitsToFloat({});', 234, 151))
    p.add(1, statement('{} = intBitsToFloat({});', 238, 151))
    return forward_lights(p, -3)


RULES = {
    ("df531fba14a47082", "@ao:fast"): ("5eba2c5a2ccf1b5c", ao_fast),
    ("df531fba14a47082", "@ao:off"): ("5eba2c5a2ccf1b5c", ao_off),
    ("da326343f500e654", "@reflect:fast"): ("93731ff1ad47f55e", environment_fast),
    ("b6e377d0c80a4e27", "@reflect:fast"): ("140eadf5fc613ac2", capture_fast),
    ("da326343f500e654", "@reflect:lite"): ("93731ff1ad47f55e", environment_hot),
    ("da326343f500e654", "@reflect:off"): ("93731ff1ad47f55e", environment_diffuse),
    ("b6e377d0c80a4e27", "@reflect:lite"): ("140eadf5fc613ac2", capture_hot),
    ("b6e377d0c80a4e27", "@reflect:off"): ("140eadf5fc613ac2", capture_diffuse),
    ("39b62a40972f6449", "@contact:off"): ("e0440485caa595cf", contact_off),
    ("0f4eb97fa18bd7f8", "@contact:off"): ("6a70f3e72d83e5a1", contact_variant),
    ("2a10b079b7993982", "@contact:off"): ("f908b2d206f40861", contact_variant),
    ("2b4a127d92916a04", "@contact:off"): ("e40645f11afd5fbb", contact_variant),
    ("2cdecf584f57de98", "@contact:off"): ("2adf069964b1e7c9", contact_variant),
    ("2d2955146babacf2", "@contact:off"): ("43fc9748d5428664", contact_variant),
    ("325664a1ad310a0e", "@contact:off"): ("a0843ea350f11a8f", contact_variant),
    ("3416631a5fddd576", "@contact:off"): ("f5e9bcd33b727886", contact_variant),
    ("35b39d32d9ca5e85", "@contact:off"): ("71621bbcf72f8fe7", contact_variant),
    ("4ebcf1b0b0518298", "@contact:off"): ("ff22b22d5067eb60", contact_variant),
    ("5b43238fdea5e91b", "@contact:off"): ("385320556238e44a", contact_variant),
    ("8c0dea6fe0babb39", "@contact:off"): ("74b26f62cb1b3198", contact_variant),
    ("c91244332ce2f3a7", "@contact:off"): ("f0b35286c5f32669", contact_variant),
    ("e81df01b15b2f040", "@contact:off"): ("9b6fc1dfa24b4ee2", contact_variant),
    ("ea242cda51c1b83d", "@contact:off"): ("6f4dc4b8e1b16035", contact_variant),
    ("f0c165f6f127606a", "@contact:off"): ("ad26a8170d4a93fa", contact_variant),
    ("6bf33af0477f3794", "@gbuffer:fast"): ("9b800a33d6a715e2", volume),
    ("afd5f7755056f439", "@gbuffer:fast"): ("c64de765036cb070", decal_normal),
    ("63a2433aa3299044", "@gbuffer:fast"): ("2e036716996c6906", decal_volume),
    ("41eca7f508872a91", "@gbuffer:fast"): ("5f4a4001858329b4", native_lightmap),
    ("d8cae68d225424eb", "@gbuffer:fast"): ("3a86beeddae55f3f", native_lightmap),
    ("1fee3621379f1074", "@gbuffer:fast"): ("b73843d6f11bb9f4", lightmap_variant),
    ("37de5f8398d4ac8d", "@gbuffer:fast"): ("d3d8b1b54afad7c4", lightmap_a),
    ("3c04dd85381b16e2", "@gbuffer:fast"): ("bb39e7f7307dc65c", lightmap_b),
    ("f245be5abd12fc53", "@gbuffer:fast"): ("5ccfaeadf08dcc71", volume_pairs),
    ("4f095a9c1b333a0e", "@gbuffer:fast"): ("8813ef4bab66b403", lightmap_a),
    ("98b0d332a52a8156", "@gbuffer:fast"): ("0d9298e52e9a34c2", volume_mask),
    ("da3524bca28f4d39", "@gbuffer:fast"): ("0ffecda64d1a5343", volume_mask_variant),
    ("ed8866aee76fc194", "@gbuffer:fast"): ("99284e617d302b4b", volume_pairs_variant),
    ("d2de59fe949baf3b", "@gbuffer:fast"): ("ed50660f743c99e2", lightmap_c),
    ("709da21456d34456", "@gbuffer:fast"): ("48e49d547723d76f", decals_a),
    ("2d765114092d72c5", "@gbuffer:fast"): ("d8853cce23616611", decals_b),
    ("da8c17ddd43b565e", "@gbuffer:fast"): ("cd451ebbd700341f", decals_c),
    ("33ee9bcf486c6486", "@post:fast"): ("3417dc8b47aa1395", radial),
    ("84791510b7baadb9", "@post:fast"): ("23d67db198f7d90a", tile_depth),
    ("dacb8f20ed83dced", "@trans:fast"): ("f51e787762c123fb", fog),
    ("15a98045e53ece7a", "@trans:fast"): ("5571ed8c66309cf2", forward),
    ("58d85cfb7568f846", "@trans:fast"): ("46225dc122fafad7", forward_variant),
}


def alpha_dither(source):
    """Keep the unsigned mod-9 pattern and the exact discard comparison."""
    lines = source.copy()
    remainder = re.compile(
        r"uint\(\(int\((Helper_MultiplyHighU32\(uint\((temp_\d+)\), \w+\) >> 1)\)\)"
        r" \* -9 \+ \2\)")
    for i, line in enumerate(lines):
        prefix = "    if (!(!("
        if line.startswith(prefix) and line.endswith(")))"):
            test, count = remainder.subn(r"uint(\2) - (\1) * 9u", line[len(prefix):-2])
            if count == 1:
                lines[i] = "    if (" + test
                return lines
    raise ValueError("Missing dither predicate")


def early_z(source):
    """Remove only literally unreachable discard blocks from a depth-only PS.

    Translator shapes with live discard, depth overrides, coverage writes,
    storage side effects or color outputs are ineligible. In particular a
    uniform or texture-driven alpha predicate is never considered redundant.
    The caller must identify a fragment shader; this only accepts the narrow
    depth-only form and retains every reachable statement.
    """
    lines = source.copy()
    text = re.sub(r"//[^\n]*|/\*.*?\*/", " ", "\n".join(lines), flags=re.S)
    if re.search(r"\b(?:gl_FragDepth|gl_SampleMask|gl_FragColor|gl_FragData|"
                 r"gl_FragStencilRefARB|image\w*|atomic\w*|buffer|o2nStore\w*|"
                 r"discardARB|demote|terminateInvocation)\b|\bout\s+\w+", text):
        raise ValueError("Early-Z requires a side-effect-free depth-only fragment shader")
    if lines.count("void main()") != 1:
        raise ValueError("Missing unique fragment entry point")
    main = lines.index("void main()")
    i = main + 2
    removed = 0
    while i + 3 < len(lines):
        guard = re.fullmatch(r"    if \((?:false|!true)\)", lines[i])
        if guard:
            following = lines[i + 4].strip()
            if (lines[i + 1:i + 4] == ["    {", "        discard;", "    }"]
                    and following and not following.startswith(("else", "//", "/*", "#"))
                    and (i == main + 2 or lines[i - 1].strip().endswith((";", "}")))):
                del lines[i:i + 4]
                removed += 1
                continue
        i += 1
    if not removed or re.search(r"\bdiscard\b", "\n".join(lines)):
        raise ValueError("No provably redundant discard or a live discard remains")
    # With no kill or depth/coverage output, normal hardware early tests are
    # legal. Let UAM select them without forcing depth/stencil side effects.
    return lines


def lean(source):
    """Short-circuit zero decal masks using the original enabled predicate.

    The integer selector is either zero or seven. Its only consumers must
    be the three bit tests immediately inside the matching nonzero arm.
    Erase the now-dead selector and its declaration. Retain the predicate,
    sample code and any alpha-test operations verbatim.
    """
    lines = fold_decal_mask(source)
    changes = [i for i, (old, new) in enumerate(zip(source, lines)) if old != new]
    if len(changes) != 3:
        raise ValueError("Expected three decal mask bit tests")
    mask = re.search(r"\((temp_\d+) & 1\)", source[changes[0]])[1]
    refs = [i for i, line in enumerate(source) if re.search(rf"\b{mask}\b", line)]
    if len(refs) != 5 or refs[2:] != changes:
        raise ValueError("Decal mask has additional consumers")
    decl, assign = refs[:2]
    if source[decl] != f"    int {mask};":
        raise ValueError("Unexpected decal mask declaration")
    selector = re.fullmatch(rf"( +){mask} = !(temp_\d+) \? 0 : 7;", source[assign])
    if not selector:
        raise ValueError("Unexpected decal mask selector")
    pad, flag = selector.groups()
    if source.count(f"    bool {flag};") != 1:
        raise ValueError("Unexpected decal mask predicate type")
    # In the intervening statements this predicate may only be tested.
    guard = changes[0] - 2
    if any(re.search(rf"\b{flag}\b", line) and line != f"{pad}if (!{flag})"
           for line in source[assign + 1:guard]):
        raise ValueError("Decal mask predicate may change before its nonzero arm")
    del lines[assign]
    del lines[decl]
    return lines


def fold_decal_mask(source):
    """Inside the enabled arm the 0/7 selector sets all three bits."""
    lines = source.copy()
    for i, line in enumerate(lines):
        selector = re.fullmatch(r"( +)(temp_\d+) = !(temp_\d+) \? 0 : 7;", line)
        if not selector:
            continue
        pad, mask, flag = selector.groups()
        guard = f"{pad}if (!(!{flag}))"
        for j in range(i + 1, len(lines) - 4):
            current = lines[j]
            if current == guard and lines[j + 1] == pad + "{":
                tests = lines[j + 2:j + 5]
                for bit, test in zip((1, 2, 4), tests):
                    if not re.fullmatch(pad + rf"    temp_\d+ = \({mask} & {bit}\) != 0;", test):
                        break
                else:
                    lines[j + 2:j + 5] = [test.split(" = ")[0] + " = true;" for test in tests]
                    return lines
                break
            if (current == pad[:-4] + "}" or
                    current.strip().startswith((mask + " = ", flag + " = "))):
                break
    raise ValueError("Missing guarded decal mask")


def shared_shadow_filter(source):
    """Reuse projected depth gathers and bilinear weights in the transmission pass.

    The first filter is skipped only for a matching model-12 object. The
    transmission filter uses models 2, 3, 5, 6, 7 and 9, so its original
    four gathers always have valid identical samples from the first filter.
    The larger layouts also have an independent model-5 path, which is kept.
    """
    layout = digest(("\n".join(source) + "\n").encode("utf-8"))
    layouts = {
        # First/second gather, second fractional weights, first weight IDs.
        "2a4e8caf8dfb7fe4": (160, 191, (212, 214, 215), (36, 38, 39), None),
        "52344f4cf4aa3763": (159, 189, (210, 213, 211), (36, 38, 39), None),
        "063c3002094acab3": (256, 314, (335, 338, 337), (44, 47, 46), 15),
        "f38ac0a838cb3da9": (257, 315, (336, 339, 338), (44, 47, 46), 20),
    }
    first, second, weights, originals, model = layouts[layout]
    lines = source.copy()
    for a, b in zip(range(first, first + 4), range(second, second + 20, 5)):
        target, sample = source[b].split(" = ")
        previous, original_sample = source[a].split(" = ")
        # Both pinned address calculations use the same descriptor, UV
        # projection and gather offsets. The depth comparisons stay intact.
        if ("textureGatherOffset(" not in sample
                or sample.split("ivec2(")[1] != original_sample.split("ivec2(")[1]):
            raise ValueError("Different projected shadow gather offsets")
        lines[b] = f"{target} = {previous.strip()};"
    for index, original in zip(weights, originals):
        lines[index] = lines[index].split(" = ")[0] + f" = {temp(original)};"
    if model is not None:
        # The nested flag dispatch is exactly the same six-model predicate.
        start, end = first + 13, second - 11
        material = temp(model)
        lines[start:end + 1] = [
            f"    if ({material} == 9 || uint({material} - 5) < 3u || uint({material} - 2) < 2u)",
            *([""] * (end - start)),
        ]
    return lines


def scheduled_volume_material(source):
    """Fold the enabled decal mask and load each SH coefficient at its RGB use."""
    layout = digest(("\n".join(source) + "\n").encode("utf-8"))
    layouts = {
        "9d7c0a7a074292f6": (970, 1027, (1034, 1035, 1036)),
        "46f6ca48f8a27e5c": (1318, 1373, (1382, 1383, 1384)),
    }
    first, last, channels = layouts[layout]
    lines = fold_decal_mask(source)
    loads = {}
    for index in range(first, last):
        match = re.match(r"    (temp_\d+) = LoadMultiNative\(", lines[index])
        if match:
            loads[match[1]] = index
    if len(loads) != 27:
        raise ValueError("Expected 27 native SH coefficients")

    for channel in channels:
        selected = [index for name, index in loads.items()
                    if re.search(rf"\b{name}\b", lines[channel])]
        if len(selected) != 9:
            raise ValueError("Expected nine SH coefficients per channel")
        lines[channel] = "\n".join([lines[index] for index in selected] + [lines[channel]])
        for index in selected:
            lines[index] = ""

    # Move only the descriptor address additions belonging to these loads.
    # Every word and its original two-word carry computation are preserved.
    for index in range(first, last):
        match = re.fullmatch(r"    (temp_\d+) = floatBitsToInt\(fp_c16.data\[2\].x\) \+ \d+;",
                             lines[index])
        if match:
            users = [channel for channel in channels
                     if re.search(rf"\b{match[1]}\b", lines[channel])]
            if len(users) != 1:
                raise ValueError("Expected one SH address consumer")
            channel = users[0]
            lines[channel] = lines[index] + "\n" + lines[channel]
            lines[index] = ""
    return [part for line in lines for part in line.split("\n")]


# Source digests for the v262144 expansion. Destinations stay in 40-gbuffer.ini.
GBUFFER_DELTA = {
    "ead9ea9fa89b940c": ("52142f25b9b6deff", alpha_dither),
    # Exact unsigned modulo and discard predicate in depth and velocity materials.
    "8f081b724f3bd510": ("c05b5180e8fb12f1", alpha_dither),
    "e2d9beabb484f203": ("412c207cf2d46013", alpha_dither),
    "831b7eb51caf5e7c": ("85732c0bcff09a22", alpha_dither),
    "f66f2bb86f259921": ("5ba338a09b476fbd", alpha_dither),
    "4bfb6e7c1f3af79d": ("d7e9490f9a3421d7", fold_decal_mask),
    "a5ee0c0b75e644d7": ("9ab4fc84032d20b9", fold_decal_mask),
    "2d1f65168f7d0ab7": ("9b685ca20be6aebb", fold_decal_mask),
    "5cb71e010fb80786": ("2c6747d1db747b04", fold_decal_mask),
    "5c15f940b5e0ebc3": ("df8614cfd33907b7", fold_decal_mask),
    "9ba2364ff85fe175": ("debb96096a3a5cef", fold_decal_mask),
    "339c2786efcde0f2": ("a480f7ed6ce9da89", fold_decal_mask),
    "8a527e18ad1a4d69": ("a0a908d287c6c28a", fold_decal_mask),
    "8c96d3c297395c08": ("619b8bd952f80e90", fold_decal_mask),
    "ab8e6d60a8963b64": ("bc2c90e9c1368d42", fold_decal_mask),
    "29c0c371638dd4bf": ("177e67e771dd7748", fold_decal_mask),
    "682359437a2008e4": ("a0e4bf4d26db5470", fold_decal_mask),
    "1ab4d6cc8d22a0f5": ("f00aae36e3750288", fold_decal_mask),
    "811c17cf30ff1b18": ("4cda6309d7abc72d", fold_decal_mask),
    "57ec50f87038c98b": ("301cb5c574986d54", fold_decal_mask),
    "f6d6a66e2593624a": ("25e02586d91d8b61", fold_decal_mask),
    "d8cc09ab4c389f3a": ("b83b2b95d2dfde27", fold_decal_mask),
    "1a24ca0ac4575afa": ("c8fd65357ac5cef3", fold_decal_mask),
    "9b5267b7250c91cc": ("39ea16cb288af8ca", fold_decal_mask),
    "b12a7662e7c7177e": ("24a48edfccf4fb1a", fold_decal_mask),
    "6b3d2e663c6c3e3c": ("73a4548bddc927e6", fold_decal_mask),
    "db7b456481167f08": ("503f8d3ebea09317", fold_decal_mask),
    "4fd824aabf1cd1d0": ("94d99606a604e61b", fold_decal_mask),
    "941e346299fc55d9": ("923ddaf9cd39402f", fold_decal_mask),
    "afe793a38a9772f0": ("99ba5557be38dc5a", fold_decal_mask),
    "b14d44f4c33446ba": ("7f052ea3fe51da07", fold_decal_mask),
    "33d6638263032fe6": ("e5d19dcae840a369", fold_decal_mask),
    "015b674df86fbbbd": ("4acbcdaf051323b0", fold_decal_mask),
    "c8b618f2a3bbe84c": ("9dce620fc0f6b9e3", fold_decal_mask),
    "6d7241fc93da8a8d": ("6c50b099a4c14b15", fold_decal_mask),
    "a544dd181229d2d7": ("0f46459c224651cd", fold_decal_mask),
    "8d5e091e541f5414": ("04f566611f0733d7", fold_decal_mask),
    "17ca266458f37e93": ("76fa4ef5839441e4", fold_decal_mask),
    "e872885a2525b864": ("2a84cc50561351a2", fold_decal_mask),
    "097ea8bc78c4534b": ("51fecc313975b64d", fold_decal_mask),
    "95b7d0b5c486ad95": ("5a36e698e1230478", fold_decal_mask),
    "a462d500bf439321": ("dc9e9602d06916c9", fold_decal_mask),
    "386b9ad1a259e656": ("7dacd0af7f48787e", fold_decal_mask),
    "55c45ad161442fbb": ("2ff4621c08e677c0", fold_decal_mask),
    "0af5f55c67523312": ("327b3663751af82d", fold_decal_mask),
    "d4faeec6bf7a9455": ("59f02d212a8bbae7", fold_decal_mask),
    "8e9f3db5288cc3ef": ("4995e98ee068c641", fold_decal_mask),
    "af14cf8145ee9216": ("45143e2284ff8004", fold_decal_mask),
    "17aed3056fa73257": ("40b73b481b0000ae", fold_decal_mask),
    "06dcaf802dc2a19b": ("7ccabf8e6b479b11", fold_decal_mask),
    "a261e5c0f3b8ab2b": ("85708376c7d5da36", fold_decal_mask),
    "381bd78b851987d4": ("8d1f157f8cce5a48", fold_decal_mask),
    "fef8e519ff280027": ("4f7e491f9d0f9a62", fold_decal_mask),
    "b2af54177feba31a": ("0a59e21df0cf3573", fold_decal_mask),
    "0f27646d16129116": ("8fb237ad2c32c510", fold_decal_mask),
    "ed4cc13342f9d2e2": ("f12cd763654bc76b", fold_decal_mask),
    "44d218e448ccf21f": ("a2176558cdd9db88", fold_decal_mask),
    "fb9d2009af4fbaa3": ("5fd08173454786b5", fold_decal_mask),
    "dc9593016fc122ea": ("3be4ff4e28c06741", fold_decal_mask),
    "7cb7a630976ffaaa": ("f3bc51b2d1f90a52", fold_decal_mask),
    "cbfb8b49ef09a194": ("47fd004020ab77f4", fold_decal_mask),
    "7e7bc26523c011ae": ("3e267c3aabe5ecaf", fold_decal_mask),
    "901c1e8bf8efd7f9": ("a6dfebef1faf7f31", fold_decal_mask),
    "1cb1290989195590": ("b8114b652301fe62", fold_decal_mask),
    "b89765d802eafa6e": ("6a79f98678399372", fold_decal_mask),
    "75f34b7b4bd8362b": ("33489edcc3cfed41", fold_decal_mask),
    "118791ae87b8a822": ("ba2f715f0edb2875", fold_decal_mask),
    "cfe7414caec62875": ("a88912275dedb7a1", fold_decal_mask),
    "47ffb359c8fb6390": ("d00d0832c3ea733e", fold_decal_mask),
    "1e93c97344861732": ("9640d3f3c43a73f6", fold_decal_mask),
    "d6da72b0c36f2bc9": ("dbd9b71ca366aa65", fold_decal_mask),
    "76ca309d38cf7972": ("efbda0cea40251af", fold_decal_mask),
    "6a62deb84b52625f": ("9ecd1e35e5f6dba3", fold_decal_mask),
    "2585526161ccec49": ("b04ab84b4aa0bd9e", fold_decal_mask),
    "11e1d12c968c18a9": ("0544ae44b709d091", fold_decal_mask),
    "43d4ae76bc21e2b5": ("e7ec20c53ded4818", fold_decal_mask),
    "9ca47ca5b55b649c": ("8361e918af5a3caa", fold_decal_mask),
    "eb1a13f1a6f7fda1": ("74883fcc7365879a", fold_decal_mask),
    "8a8abda011b3413f": ("9e9b4897fa748e2b", fold_decal_mask),
    "7e18b85e69c9560d": ("fb513edb65baed4c", fold_decal_mask),
    "4df1c951bb99e38e": ("f4580443aa1a85fd", fold_decal_mask),
    "35388e4e65277af7": ("151805e11867f404", fold_decal_mask),
    "791dc8985ead78e7": ("e3e02211dd6e203f", fold_decal_mask),
    "80e355030b5077b0": ("2ec42f16b7bdcfef", fold_decal_mask),
    "7b6664edbd45294b": ("efeb32875745845a", fold_decal_mask),
    "20a1d9a739e3fd41": ("c97064f3fcea70c2", fold_decal_mask),
    "b03bd72241fc6ffa": ("f2f8cdf2555cc884", fold_decal_mask),
    "ab8c401ab23c16a8": ("0d28bded31fe0f23", fold_decal_mask),
    "25ee25c20accea4a": ("d826fb78778c34c1", fold_decal_mask),
    "dc0785065f279dbe": ("25ea03574bad21d4", fold_decal_mask),
    "9bc5b9dc54c9f668": ("bffc0f8cf8081fb8", fold_decal_mask),
    "cf740e0f51225b0c": ("fff1d5bef4c55f84", fold_decal_mask),
    "3938c6af0f564890": ("0559503b2bb48455", fold_decal_mask),
    "2e8a12f9e61e8a66": ("1fa4413f8f781993", fold_decal_mask),
    "eb2cf83e88f764a7": ("d2b732b523e6f313", fold_decal_mask),
    "ff29b0501931b350": ("96a10049ce0bcb54", fold_decal_mask),
    "56dadd441446935b": ("bfc65837e7c00824", fold_decal_mask),
    "71b365fe77f7f41e": ("d460210e5f652d3e", fold_decal_mask),
    "ecd66d815d7fe039": ("d60249ddedb03b5c", fold_decal_mask),
    "4993d98c1065b109": ("550783142577b5ff", fold_decal_mask),
    "a056fa64f8669a6d": ("d92a71f9db04e831", fold_decal_mask),
    "953a9c566cf9047a": ("e662937f8db26393", fold_decal_mask),
    "1422c4573f7be044": ("3af13e80603cf16c", fold_decal_mask),
    "dadfe2a03ba49617": ("db4667dc7849b52a", fold_decal_mask),
    "3f6871e3541f3e60": ("df28cda00d8f6312", fold_decal_mask),
    "d668b30b59fffa7b": ("816b933d41e55c9e", fold_decal_mask),
    "0630f131e04f3c9a": ("ced9a5f36c7e08ac", fold_decal_mask),
    "79ced1d6f19c44c5": ("cb23d03e83d277c7", fold_decal_mask),
    "223c37df791bde64": ("44d4ad7a923b7319", fold_decal_mask),
    "ef04ec2593134720": ("18b2b21f1fd02cf9", fold_decal_mask),
    "447402c5c5f91831": ("22b634e96d723662", fold_decal_mask),
    "de719913f54983c3": ("157858bd1f5deea1", fold_decal_mask),
    "5d8d7ea9d9070a87": ("d045fb1cb660ff9b", fold_decal_mask),
    "2120d80036105bb3": ("9386f6678e97c30c", fold_decal_mask),
    "151bd08d4e734327": ("90b2254a5762abc7", fold_decal_mask),
    "fe5afc9817fe0d96": ("17c311115f5513fb", fold_decal_mask),
    "74b8f3f0231afa93": ("5ef56f22e4bfa2cf", fold_decal_mask),
    "ab688c0d49ca7a8f": ("064712b5c7e0695c", fold_decal_mask),
    "22a8b8016cfd9748": ("0e95330c427c1e21", fold_decal_mask),
    "ac382ae1a1d9993e": ("432ee7d5e7d7f2ce", fold_decal_mask),
    "d7fd0fd43b013265": ("aedc5a7c377a219d", fold_decal_mask),
    "6dc49372858fbc99": ("90a980ea0946f702", fold_decal_mask),
    "553a3a6cf91af18d": ("0884be15c3238ecc", fold_decal_mask),
    "9460b4e58b316a13": ("0336ad0a9fa4a667", fold_decal_mask),
    "92f6619071a3ac8c": ("bc88e9678c3e8e18", fold_decal_mask),
    "26ee326c249d727b": ("77988051e31ce160", fold_decal_mask),
    "558e2cdc1a65527b": ("db651ba6a2f69929", fold_decal_mask),
    "510bb69191ea379b": ("cdb57466a107f879", fold_decal_mask),
    "5953c47656b1d35a": ("4a90960b62074ae3", fold_decal_mask),
    "70a1b7301da0f8af": ("ffd5143ddafa18d8", fold_decal_mask),
    "5809fdbbd3fc7045": ("36a29692035cd446", fold_decal_mask),
    "3602d95fbabea535": ("8623fe045115a3f9", fold_decal_mask),
    "1397ffd3351780bf": ("97e38acabc80b62a", fold_decal_mask),
    "e1c0c23a0045a433": ("050c9c116123a87c", fold_decal_mask),
    "1e46a5c945e98a8d": ("6d34bca0e8893a2e", fold_decal_mask),
    "c0e19eb4a4c8593b": ("057a15bb809c2dd5", fold_decal_mask),
    "603d13fd2aba9b53": ("eff3dab15ce3f938", fold_decal_mask),
    "979076b65b2bf53f": ("8819d1452dbce09b", fold_decal_mask),
    "a477976afe020fc8": ("eb55e6978a5fe6bb", fold_decal_mask),
    "82fd03ec452dd7af": ("f45236628629cf61", fold_decal_mask),
    "fc3cc5f1c4396d86": ("d96a0c4c7c8341d3", fold_decal_mask),
    "660a4d72ade927ea": ("88562440ba009d59", fold_decal_mask),
    "89fc1bd4096421eb": ("c28f1fe0eb1686c0", fold_decal_mask),
    "dcb0bbc308524631": ("46ab35912c35b0ce", fold_decal_mask),
    "c2b4abc936ccffc7": ("f28e061f68c1cc7e", fold_decal_mask),
    "32f4e5f2c1df4d19": ("ce79ef3233f04df5", fold_decal_mask),
    "8e13ffe95ad8a8db": ("8aced1a0dce53cca", fold_decal_mask),
    "5a730ab3643325b3": ("6b2bd0efae9db974", fold_decal_mask),
    "0dc1222e7360a076": ("838bbfe1ddc04e11", fold_decal_mask),
    "4cdcc592f121e099": ("0f60b9b0d5af9fba", fold_decal_mask),
    "80620efc7d8506ba": ("b93bab79ef06e90e", fold_decal_mask),
    "6d5418ed3d31d5d5": ("a0bf5431f9d54617", fold_decal_mask),
    "909ddf009abb9986": ("aa8b52f5a7409fed", fold_decal_mask),
    "e16d951124b7a6e4": ("00a1176101599056", fold_decal_mask),
    "f430ec5299ec2af4": ("f5c5235c6baf6d1a", fold_decal_mask),
    "dc647acceacedee1": ("008e958148d6a894", fold_decal_mask),
    "5120e789284993b3": ("1401fcb14a85b3b2", fold_decal_mask),
    "fe6dba7d0dc8c89b": ("eb7fb8a2dc74f5f4", fold_decal_mask),
    "915f2771e6ec9760": ("0a6cfde0339427e4", fold_decal_mask),
    "5810d64c1c3cdec0": ("906219d8c9a35fdb", fold_decal_mask),
    "53e6fa4c78573ece": ("b849360a6916112b", fold_decal_mask),
    "5eea4c6b20f0ae7c": ("139f57b22b82b7fc", fold_decal_mask),
    "17aac19724f14d7d": ("6145df406c9d9b93", fold_decal_mask),
    "cf1cd19dabe77053": ("11efabc925833a3e", fold_decal_mask),
    "b891020976f28d7c": ("16e8c114d6b1cae6", fold_decal_mask),
    "752acfe888cc2bf2": ("abdbabc5a720c1b9", fold_decal_mask),
    "04b9aa6c8422a553": ("accabf042b5e891e", fold_decal_mask),
    "faf8dd4d5bd1f328": ("bead57e93fd2490a", fold_decal_mask),
    "93fd3e9583c6626e": ("6dfda33694206783", fold_decal_mask),
    "6bb67f993b7eb228": ("61b9753d6d7b919c", fold_decal_mask),
    "9fff61c7f9363f12": ("321bc1468bafdc6e", fold_decal_mask),
    "f7f1977c324f08bd": ("236d841e40eb6dc7", fold_decal_mask),
    "5d7f6191e33bf3b5": ("92b85a914dfe2acb", fold_decal_mask),
    "c43e78f23e218e67": ("0f6ae5a0da154a7f", fold_decal_mask),
    "d7b5f784bcba000f": ("2e005e6aa2111d1e", fold_decal_mask),
    "ac0aada5ab0be5b9": ("c92d9fdc03e3f70d", fold_decal_mask),
    "4e38695672fbb706": ("8f6d1bba561eb344", fold_decal_mask),
    "0017e04af36b5959": ("d3d11e1afedbeafa", fold_decal_mask),
    "1f472505414e6a54": ("8cedc79e04a3de6b", fold_decal_mask),
    "7b0265bb16a8c3ff": ("24afa7ba2e4847c1", fold_decal_mask),
    "795ba7c871cfe9ca": ("ea3a3da543fe8bb1", fold_decal_mask),
    "0df95ac845b2a896": ("b106f87a178e8663", fold_decal_mask),
    "e1a2fdbacf3c9f2a": ("1de0939bd85b8ac7", fold_decal_mask),
    "17460e9eda142215": ("217ab2c7cf980f34", fold_decal_mask),
    "673a141fe4894677": ("0b884c8520b8127f", fold_decal_mask),
    "3a0211310f53fcd2": ("4f87c30a30e4242a", fold_decal_mask),
    "310c97033cbaa599": ("56bb4a8636163e62", fold_decal_mask),
    "0a95fef9b8009082": ("75c1b2f9d8b56b9e", fold_decal_mask),
    "84bd5061b29b37e5": ("8f3dddbeb54a5f64", fold_decal_mask),
    "7aa8ba6f9a04e6f9": ("1ec122cc07d36ec3", fold_decal_mask),
    "01b83f4af6e0b885": ("ae3f4110ed9b030f", fold_decal_mask),
    "c606e5fc4f3093fb": ("32c2ca48a200fb3f", fold_decal_mask),
    "c062200deac251ca": ("9532f43a7d28b8a0", fold_decal_mask),
    "0b4e0569b6845563": ("02b6ce98969ddcb2", fold_decal_mask),
    "ecedd51fa25ef4a6": ("9a65db5bdc9acff0", fold_decal_mask),
    "eeac5e8b75829247": ("5319f24887ea870a", fold_decal_mask),
    "5e62340db1b5c580": ("00c28f54323ed2f5", fold_decal_mask),
    "1141695b3f32f235": ("c1706ee5fe72fcbb", fold_decal_mask),
    "31f506a290639800": ("bdf74a437d7233a5", fold_decal_mask),
    "1b9816ec883bb54d": ("de29addb82eec192", fold_decal_mask),
    "3b51aa2e2c639f44": ("8575c2c35708d50f", fold_decal_mask),
    "0495d5b1e0cc1dc1": ("f78829ec860742d5", fold_decal_mask),
    "e412d3c07429f282": ("cd1f9d5370a321ca", fold_decal_mask),
    "e3675d8ef589292d": ("764ff4dc3750a335", fold_decal_mask),
    "3d85639aa83c9b39": ("224b6d65e2e595c0", fold_decal_mask),
    "12f5e26a874a60ee": ("031350bdc2d863dd", fold_decal_mask),
    "2937c97d9bd02282": ("059c2f9cbb63ed8d", fold_decal_mask),
    "fc216c28b612065a": ("1a2f58a2ef0f833b", fold_decal_mask),
    "e321dc1299837723": ("6c842eb79e2d26a4", fold_decal_mask),
    "b7d9d69b54ffb730": ("3c1708c25727a398", fold_decal_mask),
    "1dab27f8d8c47e4d": ("682bafaf61384a02", fold_decal_mask),
    "820a6cc6afa8909c": ("840b3e78c0ae0af2", fold_decal_mask),
    "7094fcf1d155cbde": ("d9e6fdccc7f1f324", fold_decal_mask),
    "c3b76babe1cbf0c3": ("2bda8a0198341a1a", fold_decal_mask),
    "674c6becfb88805c": ("13a3628bd08de099", fold_decal_mask),
    "b7c1aa75fad9de49": ("2ab72f864acc3d95", fold_decal_mask),
    "11d778b717b4dced": ("559d548a4390fa9c", fold_decal_mask),
    "35bd1fe09576b462": ("4c55be069c81112d", fold_decal_mask),
    "5b8b64831d3e88df": ("0ee5955c718da190", fold_decal_mask),
    "944454dd20b70677": ("f9e9a797d49f1707", fold_decal_mask),
    "aab1051a511ef01c": ("ab1adefc3d52b1ae", fold_decal_mask),
    "a2e76e895bc81392": ("b4c88ff7deb6c120", fold_decal_mask),
    "7c248a81439f0115": ("550c71a6f7feef7f", fold_decal_mask),
    "f7e0d3307787e0cf": ("4e9b8a24a9d3a91a", fold_decal_mask),
    "937a7f65c1f599f9": ("dee693dcd46f578e", fold_decal_mask),
    "29ef83d783ac5b89": ("55ba37dfbdc6c40c", fold_decal_mask),
    "09b673d34490764b": ("011460bb5bdb5e07", fold_decal_mask),
    "24ab93911056a88b": ("5cde847706f38724", fold_decal_mask),
    "8adc7bf3126f4706": ("63b3338bba9c3f53", fold_decal_mask),
    "5e1cdb2d5d175a9e": ("307c7063c530802a", fold_decal_mask),
    "8119b93e44cf16ee": ("05c90e5f4eb33043", fold_decal_mask),
    "f519d24186e278ff": ("82f06b5969b0f34c", fold_decal_mask),
    "907b9cff60bd501e": ("2a424fed9fec31c3", fold_decal_mask),
    "26f0447acdad0f67": ("c5fcefbdf8ed1a28", fold_decal_mask),
    "4bc037c444d70189": ("3bb77d0da4c46fe1", fold_decal_mask),
    "f198970a9b33efe3": ("2cd8cef33456821c", fold_decal_mask),
    "267c6700a72e5ea6": ("278a3847493ce8aa", fold_decal_mask),
    "fd5fd47ed412f145": ("3b127945651339e5", fold_decal_mask),
    "86b1c9ac79bd8dbf": ("4957577db29d930e", fold_decal_mask),
    "d01ece7f893a7dd9": ("6f192a87348bda98", fold_decal_mask),
    "19a362f8d3fae778": ("ac2e21c5f65e21d9", fold_decal_mask),
    "dc56aa56dcadd716": ("495902da7f6514db", fold_decal_mask),
    "fb592a0b54b35ff2": ("92c352112a9b568d", fold_decal_mask),
    "e95272fa29c2da20": ("dd8cba5d15d6d119", fold_decal_mask),
    "55cee3747dd42cd8": ("48a733a6dd0ed1e6", fold_decal_mask),
    "e14ac37830c1dca2": ("72551350fea822cb", fold_decal_mask),
    "e4e12dc338383350": ("14e79a4904bf8e7f", fold_decal_mask),
    "914423e60a8d440d": ("a539d7a75eae6107", fold_decal_mask),
    "07c2e49cbd2584dd": ("ba3e8c45a2103fc7", fold_decal_mask),
    "d24de72d0d99dfee": ("411fd97d6051ed8f", fold_decal_mask),
    "20be5d1c4a82398e": ("e2f465838e25a71d", fold_decal_mask),
    "720b51680378e283": ("7f2261d7cabd0a20", fold_decal_mask),
    "364e094ae316d26d": ("8a68b548564264c0", fold_decal_mask),
    "721171142ee789d8": ("22df3591399f5df7", fold_decal_mask),
    "90d48ea872c19e54": ("eb7b674b7b255f62", fold_decal_mask),
    "6375eaeab74f5903": ("351c6f1c391a7ac8", fold_decal_mask),
    "d2b9dbc233ab6bb5": ("21a439a9563334d0", fold_decal_mask),
    "d00e76d89ce0b236": ("80c126b260c7fb8c", fold_decal_mask),
    "ecba7360591b8ca2": ("bf5e34c4929a833d", fold_decal_mask),
    "2d248ec4949690e1": ("edaaab25886441b2", fold_decal_mask),
    "43fa817a25269ee5": ("d3dcce0d1d4885a2", fold_decal_mask),
    "8983c81b51764c34": ("93a966ec60a373b7", fold_decal_mask),
    "be53a54eb46996c3": ("760180d1b83e1fee", fold_decal_mask),
    "3f6ea4eec442ff65": ("885796af0cf6be04", fold_decal_mask),
    "fde9fc1fbbdcde63": ("f8479bbe0a4b40a9", fold_decal_mask),
    "bb8e852c22911ab1": ("3e9a34a9901d6103", fold_decal_mask),
    "9f21690d47cc5911": ("4dd73dfb72f8354a", fold_decal_mask),
    "9003aa0b17e6c35c": ("cc078741288d3e3b", fold_decal_mask),
    "e3a368c3124e5efd": ("a54ce191b7acce14", fold_decal_mask),
    "0d0951709096c2bf": ("ffbb5ae11d2f6c36", fold_decal_mask),
    "8ee546b67d3e4d83": ("a50b5612b2b7ec1b", fold_decal_mask),
    "754e65f29921d226": ("bbe9edb2f7d21af6", fold_decal_mask),
    "db8706c507892c2d": ("5c31777436e0a36a", fold_decal_mask),
    "c1b85a126c53c240": ("8664590fb4b54e7f", fold_decal_mask),
}


def scheduled_native_material(source):
    """Fold decal masks and sink single-use top-level native loads to consumers."""
    out = fold_decal_mask(list(source))
    addr_def = {}
    for i, line in enumerate(out):
        m = re.match(r"^    (temp_\d+) = floatBitsToInt\(fp_c16\.data\[(\d+)\]\.x\) \+ (.+);$", line)
        if m:
            addr_def[m.group(1)] = (int(m.group(2)), m.group(3), i)
            continue
        m = re.match(r"^    (temp_\d+) = (temp_\d+) \+ (\d+);$", line)
        if m and m.group(2) in addr_def:
            slot, base_expr, _ = addr_def[m.group(2)]
            addr_def[m.group(1)] = (slot, f"({base_expr}) + {m.group(3)}", i)
            continue
        m = re.match(r"^    (temp_\d+) = floatBitsToInt\(fp_c16\.data\[(\d+)\]\.x\);$", line)
        if m:
            addr_def[m.group(1)] = (int(m.group(2)), "0", i)

    sunk = 0
    for i, line in enumerate(out):
        m = re.match(r"^    (temp_\d+) = LoadMultiNative\((temp_\d+), floatBitsToInt\(fp_c16\.data\[(\d+)\]\.y\).*\);$", line)
        if not m:
            continue
        res, ptr, slot = m.group(1), m.group(2), int(m.group(3))
        if ptr not in addr_def or addr_def[ptr][0] != slot:
            continue
        sym = re.compile(rf"\b{res}\b")
        users = [j for j in range(i + 1, len(out)) if sym.search(out[j])]
        if len(users) != 1 or len(sym.findall(out[users[0]])) != 1:
            continue
        offset_expr = addr_def[ptr][1]
        deps = set(re.findall(r"\btemp_\d+\b", offset_expr))
        if any(re.match(rf"^\s*{d}\s*=", out[k]) for k in range(addr_def[ptr][2] + 1, users[0]) for d in deps):
            continue
        expr = f"materialWord(fp_c16.data[{slot}].xy, {offset_expr})"
        u = users[0]
        out[u] = out[u].replace(f"intBitsToFloat({res})", f"uintBitsToFloat({expr})")
        out[u] = sym.sub(f"int({expr})", out[u])
        out[i] = ""
        sunk += 1

    unsigned_fraction(out)
    for i, line in enumerate(out):
        out[i] = re.sub(r"\((floatBitsToInt\(temp_\d+\)) << 4\) \+ ~\1 \+ 1", r"\1 * 15", line)
    if sunk:
        main_i = out.index("void main()")
        out = out[:main_i] + material_helper() + [""] + out[main_i:]
    return out


def translucent_fog_words(source):
    """Load immutable fog coefficients near their sole uses."""
    lines = source.copy()
    offsets = {}
    low_word = re.compile(r"    (temp_\d+) = floatBitsToInt\(fp_c16\.data\[3\]\.x\) \+ (\d+);")
    load_word = re.compile(r"    (temp_\d+) = LoadMultiNative\((temp_\d+), (.*)\);")
    origin = "floatBitsToUint(fp_c16.data[3].x)"
    high_word = "floatBitsToInt(fp_c16.data[3].y)"
    for i, line in enumerate(lines):
        match = low_word.fullmatch(line)
        if match:
            offsets[match[1]] = match[2]
            continue
        match = load_word.fullmatch(line)
        if not match or match[2] not in offsets:
            continue
        value, address, high = match.groups()
        carry = f" + (uint({address}) < {origin} ? 1 : 0)"
        if high not in (high_word + carry, high_word + f" + ({origin} < {origin} ? 1 : 0)" + carry):
            continue
        read = f"intBitsToFloat({value})"
        uses = [j for j in range(i + 1, len(lines)) if re.search(rf"\b{value}\b", lines[j])]
        if len(uses) != 1 or lines[uses[0]].count(read) != 1:
            continue
        use = uses[0]
        if not lines[use].startswith("    out_attr0.") or re.search(rf"\b{value}\b", lines[use].replace(read, "")):
            continue
        word = f"materialWord(fp_c16.data[3].xy, {offsets[address]})"
        lines[use] = lines[use].replace(read, f"uintBitsToFloat({word})")
        lines[i] = ""
    main = lines.index("void main()")
    return lines[:main] + material_helper() + [""] + lines[main:]


def velocity_skin_vs(source):
    """Accumulate bone skinning sequentially for the velocity pass and drop unused outputs."""
    main_i = source.index("void main()")
    body = [
        "vec3 skinBone(uint buf, int idx, float w, vec4 pos)",
        "{",
        "    int base = idx * 3;",
        "    samplerBuffer sb = samplerBuffer(uvec2(buf, 0u));",
        "    vec4 r0 = texelFetch(sb, base);",
        "    vec4 r1 = texelFetch(sb, base + 1);",
        "    vec4 r2 = texelFetch(sb, base + 2);",
        "    return vec3(dot(r0, pos), dot(r1, pos), dot(r2, pos)) * w;",
        "}",
        "",
        "vec3 skinPos(uint buf, vec4 pos, bool extra)",
        "{",
        "    vec3 p = skinBone(buf, floatBitsToInt(in_attr3.x), in_attr4.x, pos);",
        "    p += skinBone(buf, floatBitsToInt(in_attr3.y), in_attr4.y, pos);",
        "    p += skinBone(buf, floatBitsToInt(in_attr3.z), in_attr4.z, pos);",
        "    p += skinBone(buf, floatBitsToInt(in_attr3.w), in_attr4.w, pos);",
        "    if (extra)",
        "    {",
        "        p += skinBone(buf, floatBitsToInt(in_attr14.x), in_attr15.x, pos);",
        "        p += skinBone(buf, floatBitsToInt(in_attr14.y), in_attr15.y, pos);",
        "        p += skinBone(buf, floatBitsToInt(in_attr14.z), in_attr15.z, pos);",
        "        p += skinBone(buf, floatBitsToInt(in_attr14.w), in_attr15.w, pos);",
        "    }",
        "    return p + in_attr12.xyz;",
        "}",
        "",
        "void main()",
        "{",
        "    vec4 pos = vec4(in_attr0.xyz + in_attr11.xyz, 1.0);",
        "    bool extra = floatBitsToUint(vp_c3.data[0].y) > 4u;",
        "    bool hasPrev = floatBitsToInt(vp_c3.data[0].x) != 0;",
        "    vec3 curLocal = skinPos(floatBitsToUint(vp_c16.data[2].x), pos, extra);",
        "    vec3 curWorld = vec3(",
        "        fma(curLocal.z, vp_c5.data[2].x, fma(curLocal.x, vp_c5.data[0].x, curLocal.y * vp_c5.data[1].x)) + (vp_c5.data[3].x + vp_c4.data[70].x),",
        "        fma(curLocal.z, vp_c5.data[2].y, fma(curLocal.x, vp_c5.data[0].y, curLocal.y * vp_c5.data[1].y)) + (vp_c5.data[3].y + vp_c4.data[70].y),",
        "        fma(curLocal.z, vp_c5.data[2].z, fma(curLocal.x, vp_c5.data[0].z, curLocal.y * vp_c5.data[1].z)) + (vp_c5.data[3].z + vp_c4.data[70].z));",
        "    vec4 curClip = vec4(",
        "        curWorld.x * vp_c4.data[0].x + curWorld.y * vp_c4.data[1].x + curWorld.z * vp_c4.data[2].x + vp_c4.data[3].x,",
        "        curWorld.x * vp_c4.data[0].y + curWorld.y * vp_c4.data[1].y + curWorld.z * vp_c4.data[2].y + vp_c4.data[3].y,",
        "        curWorld.x * vp_c4.data[0].z + curWorld.y * vp_c4.data[1].z + curWorld.z * vp_c4.data[2].z + vp_c4.data[3].z,",
        "        curWorld.x * vp_c4.data[0].w + curWorld.y * vp_c4.data[1].w + curWorld.z * vp_c4.data[2].w + vp_c4.data[3].w);",
        "    vec3 prevLocal = hasPrev ? skinPos(floatBitsToUint(vp_c16.data[3].x), pos, extra) : curLocal;",
        "    vec3 prevWorld = vec3(",
        "        fma(prevLocal.z, vp_c5.data[12].x, fma(prevLocal.x, vp_c5.data[10].x, prevLocal.y * vp_c5.data[11].x)) + (vp_c5.data[13].x + vp_c4.data[113].x),",
        "        fma(prevLocal.z, vp_c5.data[12].y, fma(prevLocal.x, vp_c5.data[10].y, prevLocal.y * vp_c5.data[11].y)) + (vp_c5.data[13].y + vp_c4.data[113].y),",
        "        fma(prevLocal.z, vp_c5.data[12].z, fma(prevLocal.x, vp_c5.data[10].z, prevLocal.y * vp_c5.data[11].z)) + (vp_c5.data[13].z + vp_c4.data[113].z));",
        "    gl_Position = vec4(curClip.x, curClip.y, curClip.z + (floatBitsToInt(vp_c4.data[135].x) > 1 ? curClip.w * 0.00100000005 : 0.0), curClip.w);",
        "    gl_ClipDistance[0] = fma(curWorld.z - vp_c4.data[70].z, vp_c4.data[127].z, fma(curWorld.x - vp_c4.data[70].x, vp_c4.data[127].x, (curWorld.y - vp_c4.data[70].y) * vp_c4.data[127].y)) + vp_c4.data[127].w;",
        "    out_attr0 = curClip;",
        "    out_attr1 = vec4(",
        "        fma(prevWorld.z, vp_c4.data[93].x, fma(prevWorld.x, vp_c4.data[91].x, prevWorld.y * vp_c4.data[92].x)) + vp_c4.data[94].x,",
        "        fma(prevWorld.z, vp_c4.data[93].y, fma(prevWorld.x, vp_c4.data[91].y, prevWorld.y * vp_c4.data[92].y)) + vp_c4.data[94].y,",
        "        fma(prevWorld.z, vp_c4.data[93].z, fma(prevWorld.x, vp_c4.data[91].z, prevWorld.y * vp_c4.data[92].z)) + vp_c4.data[94].z,",
        "        fma(prevWorld.z, vp_c4.data[93].w, fma(prevWorld.x, vp_c4.data[91].w, prevWorld.y * vp_c4.data[92].w)) + vp_c4.data[94].w);",
        "    out_attr2 = vec4(0.0);",
        "    out_attr3 = vec4(0.0);",
        "    out_attr4 = vec4(0.0);",
        "}",
    ]
    return source[:main_i] + body


def foliage_material_fast(source):
    """Skip foliage DBuffer decals and bent-normal/higher SH bands while preserving lightmaps."""
    out = list(source)
    decal_var = decal_load = None
    for i, line in enumerate(out):
        m = re.match(r"^    (temp_\d+) = intBitsToFloat\((temp_\d+)\) > 0\.0 && 0\.0 < fp_c3\.data\[195\]\.w;$", line)
        if m:
            decal_var, decal_load = m.group(1), m.group(2)
            out[i] = f"    {decal_var} = false;"
            break
    if not decal_var:
        raise ValueError("Missing decal predicate")
    for i, line in enumerate(out):
        if line.startswith(f"    {decal_load} = LoadMultiNative("):
            out[i] = f"    {decal_load} = 0x3F800000;"
            break
    for i, line in enumerate(out):
        if line == f"    if (!(!{decal_var}))":
            end = out.index("    }", i + 1)
            for j in range(i, end + 1):
                out[j] = ""
            break
    bent_var = None
    for i, line in enumerate(out):
        m = re.match(r"^    (temp_\d+) = 0\.0 != fp_c3\.data\[186\]\.y;$", line)
        if m:
            bent_var = m.group(1)
            out[i] = f"    {bent_var} = false;"
            break
    if not bent_var:
        raise ValueError("Missing bent-normal predicate")

    sq_used = False
    for i, line in enumerate(out):
        if line.startswith("    out_attr5."):
            line = re.sub(
                r"fma\((temp_\d+\.[xyzw]), intBitsToFloat\((temp_\d+)\), fma\(intBitsToFloat\(\2\), -0\.5, 0\.5\)\)",
                r"fma(\1 - 0.5, intBitsToFloat(\2), 0.5)",
                line,
            )
            m = re.search(r"\((clamp\(.+?, 0\.0, 1\.0\)) \* \1\)", line)
            if m:
                line = line[:m.start()] + f"sqSat({m.group(1)})" + line[m.end():]
                sq_used = True
            out[i] = line
    if sq_used:
        mi = out.index("void main()")
        out = out[:mi] + ["float sqSat(float x) { return x * x; }", ""] + out[mi:]

    addr_def = {}
    for i, line in enumerate(out):
        m = re.match(r"^    (temp_\d+) = floatBitsToInt\(fp_c16\.data\[(\d+)\]\.x\) \+ (.+);$", line)
        if m:
            addr_def[m.group(1)] = (int(m.group(2)), m.group(3), i)
            continue
        m = re.match(r"^    (temp_\d+) = (temp_\d+) \+ (\d+);$", line)
        if m and m.group(2) in addr_def:
            slot, base_expr, _ = addr_def[m.group(2)]
            addr_def[m.group(1)] = (slot, f"({base_expr}) + {m.group(3)}", i)
            continue
        m = re.match(r"^    (temp_\d+) = floatBitsToInt\(fp_c16\.data\[(\d+)\]\.x\);$", line)
        if m:
            addr_def[m.group(1)] = (int(m.group(2)), "0", i)
    sunk = 0
    for i, line in enumerate(out):
        m = re.match(r"^    (temp_\d+) = LoadMultiNative\((temp_\d+), floatBitsToInt\(fp_c16\.data\[(\d+)\]\.y\).*\);$", line)
        if m:
            res, ptr, slot = m.group(1), m.group(2), int(m.group(3))
            if ptr not in addr_def or addr_def[ptr][0] != slot:
                continue
            offset_expr, def_line = addr_def[ptr][1], addr_def[ptr][2]
        else:
            m2 = re.match(r"^    (temp_\d+) = LoadMultiNative\(floatBitsToInt\(fp_c16\.data\[(\d+)\]\.x\), floatBitsToInt\(fp_c16\.data\[\2\]\.y\).*\);$", line)
            if not m2:
                continue
            res, slot, offset_expr, def_line = m2.group(1), int(m2.group(2)), "0", i
        sym = re.compile(rf"\b{res}\b")
        users = [j for j in range(i + 1, len(out)) if sym.search(out[j])]
        if len(users) != 1 or len(sym.findall(out[users[0]])) != 1:
            continue
        deps = set(re.findall(r"\btemp_\d+\b", offset_expr))
        if any(re.match(rf"^\s*{d}\s*=", out[k]) for k in range(def_line + 1, users[0]) for d in deps):
            continue
        expr = f"materialWord(fp_c16.data[{slot}].xy, {offset_expr})"
        u = users[0]
        out[u] = out[u].replace(f"intBitsToFloat({res})", f"uintBitsToFloat({expr})")
        out[u] = sym.sub(f"int({expr})", out[u])
        out[i] = ""
        sunk += 1
    unsigned_fraction(out)
    for i, line in enumerate(out):
        out[i] = re.sub(r"\((floatBitsToInt\(temp_\d+\)) << 4\) \+ ~\1 \+ 1", r"\1 * 15", line)
    if sunk:
        mi = out.index("void main()")
        out = out[:mi] + material_helper() + [""] + out[mi:]

    hits = 0
    for i, line in enumerate(out):
        if "fp_c3.data[187]." not in line or "fp_c16.data[4].xy" not in line:
            continue
        m = re.search(r"max\(0\.0, fma\(temp_\d+, uintBitsToFloat\(materialWord\(fp_c16\.data\[4\]\.xy, (96|100|104)\)\), (.*?)\) \* fp_c3\.data\[187\]", line)
        if not m:
            raise ValueError("Missing SH band expression")
        b0 = m.group(2).split(" + fma(", 1)[0]
        out[i] = line[:m.start()] + f"max(0.0, {b0}) * fp_c3.data[187]" + line[m.end():]
        hits += 1
    if hits != 3:
        raise ValueError(f"Expected 3 SH lines, got {hits}")
    return out


def row_address(source):
    """Fold the two carries for row + component into one unsigned comparison.

    The pinned vertex records use 16-byte row offsets. Adding a component
    (at most 12) cannot overflow the offset, even for the last uint row.
    Compare the final low word against the descriptor, allowing unaligned bases.
    """
    carry = re.compile(
        r"\(uint\((temp_\d+)\) < (floatBitsToUint\(vp_c16\.data\[\d+\]\.x\)) \? 1 : 0\)"
        r" \+ \(uint\((temp_\d+)\) < uint\(\1\) \? 1 : 0\)")
    return [carry.sub(r"(uint(\3) < \2 ? 1 : 0)", line) for line in source]


def contact_length_off(source):
    """Select both existing zero-length paths, including the no-hit setup."""
    lines = source.copy()
    for i, zero in ((2472, "0"), (3080, "0.0")):
        lines[i] = lines[i].split(" = ")[0] + " = " + zero + ";"
    return fold_contact_tests(lines)


def reflection_model_gate(source):
    """Models 0 and 7 both return black. Test before the other G-buffer reads."""
    lines = source[:532] + [source[549]]
    lines.extend("    " + temp(i) + " = 0;" for i in range(112, 115))
    lines.extend(["    if (temp_23 != 0 && temp_23 != 7)", "    {"])
    lines.extend("    " + line for line in source[532:549] + source[550:681])
    lines.extend(line[4:] for line in source[714:1335])
    return lines + source[1336:]


def reflection_off(source):
    """The specular-only variant already emits transparent black for models 0 and 7."""
    return source[:58] + ["    out_attr0 = vec4(0.0);", "}"]


def motion_gather(source):
    # The two outer pairs have their own offset, velocity and color loads.
    # Remove their declarations and producers, including four early offsets.
    dead = {86, 87, 97, 101, *range(105, 149)}
    lines = []
    for i, line in enumerate(source):
        match = re.match(r"^ +(?:precise )?(?:\w+ )?temp_(\d+)(?:;| = )", line)
        if match and int(match[1]) in dead:
            continue
        if 359 <= i < 363:
            outer = " + (temp_135" if i == 359 else " + fma(temp_122"
            scale = ", -0.125" if i == 359 else ", 0.125"
            line = line[:line.index(outer)] + line[line.index(scale):].replace("0.125", "0.25")
        lines.append(line)
    return lines


def post_material_range(source):
    """The two integer masks intersect at IDs 1 through 5. Keep the depth test."""
    lines = source.copy()
    i = next(i for i, line in enumerate(lines) if line.startswith("    temp_13 = "))
    lines[i] = lines[i].split(" ? ")[0] + " ? (floatBitsToUint(temp_6) - 1u < 5u ? 1.0 : 0.0) : 0.0;"
    return material_filter(lines, 121)


RULES.update({
    ("c0b1c975c113728f", "@gbuffer:fast"): ("97e6d4b607493a39", fold_decal_mask),
    ("3d956b66a98d355b", "@gbuffer:fast"): ("87fab98763e05275", scheduled_native_material),
    ("eae86558e1c629f7", "@post:fast"): ("e73a6b6b29a783df", motion_gather),
    ("a4f0c94999a50ea2", "@gbuffer:fast"): ("03071ad165a2c58a", lean),
    ("e4b975e7d58e7c8d", "@gbuffer:fast"): ("46025fa4a46c3919", lean),
    ("845378df624ba9e5", "@gbuffer:fast"): ("96f5b24253d34628", row_address),
    ("bb0e9357d643c653", "@gbuffer:fast"): ("1ad060208ee8ca0c", row_address),
    ("732187dbbef6367d", "@gbuffer:fast"): ("d2aa281be83d8838", row_address),
    ("871b30ec40a639db", "@reflect:lite"): ("4c3a95bd3e9149ba", reflection_model_gate),
    ("871b30ec40a639db", "@reflect:off"): ("4c3a95bd3e9149ba", reflection_off),
    ("48a869d61415829c", "@contact:off"): ("bffba40c991dabfd", contact_length_off),
    ("b5e69936ea0d1a5f", "@post:fast"): ("6a052af358af7715", post_material_range),
    ("73850d6671499cea", "@sfilter:fast"): ("a1baea3eac65be96", shared_shadow_filter),
    ("c58b92d765b17873", "@sfilter:fast"): ("930943996f7bf843", shared_shadow_filter),
    ("65b5d4cd8a4ac5c1", "@sfilter:fast"): ("3e32a70c21017fd3", shared_shadow_filter),
    ("c7138bfac2562cb8", "@sfilter:fast"): ("5230cb214c3cb80b", shared_shadow_filter),
    ("d95fb16baaed931d", "@gbuffer:fast"): ("8528488f1dc8f07b", scheduled_volume_material),
    ("3dcbc93e7e5ca0d5", "@gbuffer:fast"): ("73f5a2f38cd64de0", scheduled_volume_material),
    ("21c9106e641e10e9", "@gbuffer:fast"): ("946b56d044722267", foliage_material_fast),
    ("e6c19d809ec7109b", "@gbuffer:fast"): ("ae7433d9e18eb777", foliage_material_fast),
    ("7befb43a6ed4ebdc", "@gbuffer:fast"): ("dd46657dc6799249", scheduled_native_material),
    ("44a60258fce4d0b2", "@gbuffer:fast"): ("7daa235bdcdf397d", velocity_skin_vs),
    # Same translated shadow predicate as ead9ea9fa89b940c.
    ("98931373c64727e7", "@gbuffer:fast"): ("52142f25b9b6deff", alpha_dither),
    ("f8654d46a64ecb17", "@gbuffer:fast"): ("149321daaa8de6a6", fold_decal_mask),
    ("ff38f585d7516289", "@gbuffer:fast"): ("1f2fc42d53b64059", fold_decal_mask),
    ("1a9b4e0c47a5b2be", "@gbuffer:fast"): ("eaba55832107c0b5", fold_decal_mask),
    ("1d0189ca6055f8c3", "@contact:off"): ("474cee8ca8c3549d", split_contact),
    ("5199e5f62b777c76", "@post:fast"): ("e282a6953481f48b", directional_filter),
    ("4831dc58d11b7dd1", "@post:fast"): ("e996188c00d938d5", vector_motion_tile),
    ("d2d0c782127bae23", "@post:fast"): ("4931ea62c0ecf334", bounded_histogram),
    ("e8356af046e783c5", "@trans:fast"): ("5918464ed415bfaf", translucent_fog_words),
    ("205be0fef357a4b1", "@trans:fast"): ("971a64854bf81476", translucent_fog_words),
    ("b25df37e5a665e42", "@gbuffer:fast"): ("aebd4e3db5976b92", scheduled_native_material),
    ("55ef5c4ef74af2a4", "@gbuffer:fast"): ("b6bdf90cf9c140f5", scheduled_native_material),
    ("7a0b5249fb941780", "@gbuffer:fast"): ("e9c06a3279e08c2f", scheduled_native_material),
    ("0b0dcd934d3ee178", "@post:fast"): ("b7be2379afb9e107", material_filter),
})

BALANCED = {
    ("b25df37e5a665e42", "@gbuffer:fast"),
    ("845378df624ba9e5", "@gbuffer:fast"),
    ("bb0e9357d643c653", "@gbuffer:fast"),
    ("732187dbbef6367d", "@gbuffer:fast"),
    ("871b30ec40a639db", "@reflect:lite"),
    ("48a869d61415829c", "@contact:off"),
    ("b5e69936ea0d1a5f", "@post:fast"),
    ("df531fba14a47082", "@ao:fast"),
    ("da326343f500e654", "@reflect:lite"),
    ("b6e377d0c80a4e27", "@reflect:lite"),
    ("41eca7f508872a91", "@gbuffer:fast"),
    ("d8cae68d225424eb", "@gbuffer:fast"),
    ("ff38f585d7516289", "@gbuffer:fast"),
    ("1a9b4e0c47a5b2be", "@gbuffer:fast"),
    ("1d0189ca6055f8c3", "@contact:off"),
    ("5199e5f62b777c76", "@post:fast"),
    ("0b0dcd934d3ee178", "@post:fast"),
}

# Both reflection layouts produce the same pinned replacements.
NATIVE_LITE = {
    "da326343f500e654": "936579632b775f2b",
    "b6e377d0c80a4e27": "120c438c613b403b",
}


def swaps(delta_only=False, balanced=False):
    """Use the profile as the sole authority for destination hashes."""
    for path in sorted((PROFILE / "patches").glob("*.ini")):
        if "37" <= path.name[:2] <= "42":
            for line in path.read_text(encoding="utf-8").splitlines():
                if line.lstrip().startswith("shader_swap"):
                    option, key, destination = line.split("=", 1)[1].split()[:3]
                    if balanced and (key, option) not in BALANCED:
                        continue
                    if option == "@gbuffer:fast" and key in GBUFFER_DELTA:
                        expected, transform = GBUFFER_DELTA[key]
                    elif delta_only:
                        continue
                    else:
                        expected, transform = RULES[key, option]
                    yield key, expected, transform, destination


def prepare(folder, out, delta_only=False, balanced=False):
    pairs = []
    pending = {}
    for key, expected, transform, destination in swaps(delta_only, balanced):
        path = folder / (key + ".glsl.gz")
        try:
            data = gzip.decompress(path.read_bytes())
        except FileNotFoundError:
            print(f"Skipping missing translation {path.name}")
            continue
        actual = digest(data)
        accepted = (expected,)
        if transform in (environment_lite, capture_lite, environment_hot, capture_hot,
                         environment_diffuse, capture_diffuse):
            accepted += (NATIVE_LITE[key],)
        matches = actual in accepted
        if not matches:
            # The translator writes host line endings, but transforms use splitlines().
            alternate = (data.replace(b"\r\n", b"\n") if b"\r\n" in data
                         else data.replace(b"\n", b"\r\n"))
            matches = digest(alternate) in accepted
        if not matches:
            # A different translator revision may coexist with a previously
            # generated replacement. Reuse only the exact pinned output.
            cached = PROFILE / "custom_shaders" / (destination + ".glsl")
            if not cached.is_file():
                raise ValueError(f"Unexpected translation for {key}, expected {expected}, got {actual}")
            result = cached.read_bytes()
            if digest(result) != destination:
                raise ValueError(f"Corrupt local replacement {destination} for {key}")
            print(f"Using verified local replacement {destination} for {key}")
        else:
            lines = transform(data.decode("utf-8").splitlines())
            result = ("\n".join(lines) + "\n").encode("utf-8")
        if digest(result) != destination:
            raise ValueError(f"{key} expected {destination}, got {digest(result)}")
        pending[destination] = result
        pairs.append(f"{key}\t{destination}\n")

    if balanced and len(pairs) != len(BALANCED):
        raise ValueError("Incomplete balanced shader set")
    if pending:
        out.mkdir(parents=True, exist_ok=True)
        for destination, result in pending.items():
            target = out / (destination + ".glsl")
            if target.is_file() and target.read_bytes() == result:
                continue
            target.write_bytes(result)
    if delta_only or balanced:
        out.mkdir(parents=True, exist_ok=True)
        (out / "delta.tsv").write_bytes("".join(pairs).encode("ascii"))
    print(f"Prepared {len(pending)} shaders in {out}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("glsl_dir", type=Path)
    parser.add_argument("--out", type=Path)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--balanced-only", action="store_true",
                       help="Build the balanced v262144 delta and write delta.tsv in --out")
    group.add_argument("--delta-only", action="store_true",
                        help="Prepare only the v262144 G-buffer expansion and write "
                             "delta.tsv (original and replacement keys, no header) in --out")
    args = parser.parse_args()
    if (args.delta_only or args.balanced_only) and args.out is None:
        parser.error("incremental builds require --out")
    prepare(args.glsl_dir, args.out or PROFILE / "custom_shaders", args.delta_only, args.balanced_only)


if __name__ == "__main__":
    main()
