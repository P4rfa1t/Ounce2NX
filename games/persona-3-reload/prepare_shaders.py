"""Rebuild local fragment replacements from hash-pinned P3R translations.

All ranges refer to zero-based source lines, with exclusive ends. The input
digest pins both that layout and the translator's temporary allocation.
"""

import argparse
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
    # Drop the last two directions and renormalize the four surviving terms.
    line = source[390]
    direction = "fma((-(max("
    terms = line.split(direction)
    if len(terms) != 7:
        raise ValueError("Expected six AO directions")
    prefix = direction.join(terms[:5])
    return (source[:288] + source[299:301] + source[302:314] + source[322:325]
            + source[326:329] + source[332:337] + [source[338]] + source[341:349]
            + source[350:390] + ["    // Four directions, two radii per direction. Keep the normal-aware resolve.",
                                 prefix + "9.99999975E-05)))) * 0.24999375;"] + source[391:])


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


def finish_diffuse(p):
    p.add(1, statement('if ({} == 7)', 25), '{')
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


def environment_lite(source):
    p = Patch(source, ((0, 1), (173, 17), (176, 25), (178, 54),
                       (245, 93), (255, 107), (310, 131), (311, 146), (313, 159)))
    p.keep(655, (658, 718), (720, 797), (799, 885))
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
    p.keep((1074, 1084), (1087, 1121), (1122, 1129), (1131, 1145), (1148, 1158), (1159, 1171))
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
    p.keep((1711, 1743))
    return p.finish()


def capture_lite(source):
    p = Patch(source, ((0, 1), (152, 25), (156, 54), (220, 109), (298, 133), (304, 160)))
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
    p.add(1, '// With skylight, stop after captures cover most of the surface and specular weight.')
    finish_diffuse(p)
    p.keep((1321, 1326, -1), (1327, 1338, -1))
    p.add(3, irradiance(p, True))
    p.add(2, '}')
    p.keep((1361, 1362, -1), (1364, 1366, -1))
    capture_offset(p)
    p.keep((1379, 1380, -1), (1397, 1398, -1))
    p.add(2, '// Keep the full capture list when the sky is disabled or has no tint.')
    p.add(2, statement('bool allowSkyTail = {} && any(greaterThan(fp_c4.data[187].xyz, vec3(0.0)));', 493))
    p.keep((1398, 1416, -1), (1434, 1435, -1))
    p.add(2, statement('{} = {} ? {} : fma({}, {}, {});', 526, 84, 510, 41, 394, 510))
    p.keep((1447, 1462, -1), (1465, 1470, -1), (1475, 1476, -1), (1479, 1484, -1))
    p.keep((1486, 1487, -1), (1489, 1491, -1))
    p.add(4, statement('{} = {} < 0.00100000005 || (allowSkyTail && {} < 0.5 && {} < 0.5);', 562, 536, 541, 536))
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
    p.keep((1857, 1858, -1), (1374, 1376, -1))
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
    p.add(5, statement('{} = {} < 0.00100000005 || (allowSkyTail && {} < 0.5 && {} < 0.5);', 790, 766, 773, 766))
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
    return p.finish()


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
    return p.finish()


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
    ("da326343f500e654", "@reflect:lite"): ("93731ff1ad47f55e", environment_lite),
    ("b6e377d0c80a4e27", "@reflect:lite"): ("140eadf5fc613ac2", capture_lite),
    ("39b62a40972f6449", "@contact:off"): ("e0440485caa595cf", contact_off),
    ("6bf33af0477f3794", "@gbuffer:fast"): ("9b800a33d6a715e2", volume),
    ("afd5f7755056f439", "@gbuffer:fast"): ("c64de765036cb070", decal_normal),
    ("63a2433aa3299044", "@gbuffer:fast"): ("2e036716996c6906", decal_volume),
    ("41eca7f508872a91", "@gbuffer:fast"): ("771b38a755055b3d", lightmap),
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
    ("dacb8f20ed83dced", "@trans:fast"): ("f51e787762c123fb", fog),
    ("15a98045e53ece7a", "@trans:fast"): ("5571ed8c66309cf2", forward),
    ("58d85cfb7568f846", "@trans:fast"): ("46225dc122fafad7", forward_variant),
}


def swaps():
    """Use the profile as the sole authority for destination hashes."""
    for path in sorted((PROFILE / "patches").glob("*.ini")):
        if "37" <= path.name[:2] <= "42":
            for line in path.read_text(encoding="utf-8").splitlines():
                if line.lstrip().startswith("shader_swap"):
                    option, key, destination = line.split("=", 1)[1].split()[:3]
                    expected, transform = RULES[key, option]
                    yield key, expected, transform, destination


def prepare(folder, out):
    pending = {}
    for key, expected, transform, destination in swaps():
        path = folder / (key + ".glsl.gz")
        try:
            data = gzip.decompress(path.read_bytes())
        except FileNotFoundError:
            print(f"Skipping missing translation {path.name}")
            continue
        if digest(data) != expected:
            raise ValueError(f"Unexpected translation for {key}, expected {expected}, got {digest(data)}")
        lines = transform(data.decode("utf-8").splitlines())
        result = ("\n".join(lines) + "\n").encode("utf-8")
        if digest(result) != destination:
            raise ValueError(f"{key} expected {destination}, got {digest(result)}")
        pending[destination] = result

    if pending:
        out.mkdir(parents=True, exist_ok=True)
        for destination, result in pending.items():
            (out / (destination + ".glsl")).write_bytes(result)
    print(f"Prepared {len(pending)} shaders in {out}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("glsl_dir", type=Path)
    parser.add_argument("--out", type=Path, default=PROFILE / "custom_shaders")
    args = parser.parse_args()
    prepare(args.glsl_dir, args.out)


if __name__ == "__main__":
    main()
