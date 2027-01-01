"""Rebuild local shader replacements from hash-pinned P3R translations.

All ranges refer to zero-based source lines, with exclusive ends. The input
digest pins both that layout and the translator's temporary allocation.
"""

import argparse
import ast
from functools import partial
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


class NativeLayout:
    """Project a pinned native translation onto an existing Patch recipe.

    Spans index retained GLSL by its legacy line number. Temporary runs map
    native IDs to the IDs allocated by the recipe, including its shifts.
    The gaps contain native address arithmetic that the recipe emits itself.
    """

    operand_pattern = re.compile(r"intBitsToFloat\((temp_\d+)\)|float\(uint\((temp_\d+)\)\)|(temp_\d+)")
    declaration = re.compile(r"    ((?:precise )?\w+) temp_(\d+);")
    native_load = re.compile(r" *temp_(\d+) = LoadMultiNative\(")

    def __init__(self, spans, temps, *, float_aliases=(), material_rows=(),
                 material_flag=None, material_alias=None):
        self.spans = spans
        self.numbers = {i: i + delta for first, end, delta in temps for i in range(first, end)}
        self.float_aliases = set(float_aliases)
        self.material_rows = material_rows
        self.material_flag = material_flag
        self.material_alias = material_alias

    @staticmethod
    def material_read(slot, address):
        return f"materialWord(fp_c16.data[{slot}].xy, {address})"

    def patch(self, source):
        main = source.index("void main()")
        header = source[:main]
        loads = {}
        types = {}
        lines = [""] * self.spans[-1][1]
        if self.material_rows:
            start = header.index("int LoadMultiNative(int a0, int a1);")
            header[start:] = material_helper() + [""]
            for first, slot, index, offsets in self.material_rows:
                for lane, additions in enumerate(offsets):
                    address = temp(index) + "".join(f" + {value}" for value in additions)
                    loads[first + lane] = f"uintBitsToFloat({self.material_read(slot, address)})"
            flag, index = self.material_flag
            operand = "in_attr5.x" if index is None else temp(index)
            address = f"floatBitsToInt({operand}) * 0x250 + 0x1B0"
            loads[flag] = f"float({self.material_read(2, address)})"
        else:
            for line in source[main + 2:]:
                load = self.native_load.match(line)
                if load and int(load[1]) not in self.numbers:
                    loads[int(load[1])] = None

        for line in source[main + 2:self.spans[0][0] + self.spans[0][2]]:
            declaration = self.declaration.fullmatch(line)
            if declaration:
                kind, number = declaration[1], int(declaration[2])
                if number in self.numbers:
                    types[self.numbers[number]] = "precise float" if number in self.float_aliases else kind

        def renumber_operand(match):
            number = int(match[match.lastindex][5:])
            if number in loads:
                return loads[number] or "@%#"[match.lastindex - 1]
            symbol = temp(self.numbers.get(number, number))
            if match[1] and number in self.float_aliases:
                return symbol
            return re.sub(TEMP, symbol, match[0])

        for first, end, delta in self.spans:
            lines[first:end] = [self.operand_pattern.sub(renumber_operand, line)
                                for line in source[first + delta:end + delta]]
        if self.material_alias:
            line, result, index = self.material_alias
            # The native translation folds this scalar read into its uses.
            # Keep its legacy assignment and temporary in the pinned output.
            lines[line] = f"    {temp(result)} = uintBitsToFloat({self.material_read(2, temp(index))});"
            types[result] = "precise float"
        return lines, header, types


class Patch:
    """Reassemble main from source spans and new operations.

    Each (first, delta) shifts temporary IDs starting at first to make
    room for native address calculations. Storage reads become placeholders
    for float (@), unsigned-to-float (%) or integer (#) operands. Only
    temporaries still referenced after pruning get declarations.
    """

    def __init__(self, source, shifts=(), *, material=False, mask=False, contact=False,
                 layout=None):
        self.body = []
        if layout is not None:
            self.lines, self.header, self.types = layout.patch(source)
            if mask:
                decals(self.lines)
            return
        self.lines = source.copy()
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


def environment_fast(source, *, layout=None):
    p = Patch(source, ((0, 1), (173, 17), (176, 25), (178, 54),
                       (245, 93), (255, 107), (310, 131), (311, 146), (313, 159)), layout=layout)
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


def capture_fast(source, *, layout=None):
    p = Patch(source, ((0, 1), (152, 25), (156, 54), (220, 109), (298, 133), (304, 160)), layout=layout)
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


def share_projected_mask(lines):
    """Fetch the common mask only when one of the two original paths uses it."""
    lines = lines.copy()
    first, second = [i for i, line in enumerate(lines)
                     if line.startswith("            ") and "textureLod(" in line
                     and line.endswith(".xyzw;")]
    result, sample = lines[first].split(" = ")
    other, other_sample = lines[second].split(" = ")
    if sample != other_sample or any(lines[i - 1] != "        {" for i in (first, second)):
        raise ValueError("Expected identical projected mask lookups")
    a, b = (re.fullmatch(r"        if \((!?temp_\d+)\)", lines[i - 2]) for i in (first, second))
    inputs = set(re.findall(r"\btemp_\d+\b", sample))
    inputs.update(guard[1].lstrip("!") for guard in (a, b) if guard)
    writes = set(re.findall(r"^ +(?:\w+ )?(temp_\d+)\s*=", "\n".join(lines[first:second]), re.M))
    if not a or not b or inputs & writes:
        raise ValueError("Expected independent mask predicates")
    lines[second] = f"{other} = {result.strip()};"
    lines[first - 2:first + 1] = [f"        if ({a[1]} || {b[1]})", "        {", lines[first],
                                  "        }", lines[first - 2], "        {"]
    return lines


def early_deferred_reject(lines):
    """Pull the model and channel dependencies ahead of the other G-buffer reads."""
    gate = next(i for i, line in enumerate(lines) if re.match(r"    temp_\d+ = temp_\d+ != 0[ ;]", line))
    flag = lines[gate].split()[0]
    reject = lines.index(f"    if (!{flag})", gate)
    shade = lines.index(f"    if (!(!{flag}))", reject)
    end = lines.index("    }", shade)
    if lines[reject + 1] != "    {" or lines[reject + 6] != "    }" or lines[shade + 1] != "    {":
        raise ValueError("Unexpected deferred lighting branches")

    # On the rejected path every output must trace back to positive zero
    # through copies. Reuse the original exposure operation for all lanes.
    zeros = set()
    for line in lines[reject + 2:reject + 6]:
        zero = re.fullmatch(r"        (temp_\d+) = 0\.0;", line)
        if not zero:
            raise ValueError("Expected positive zero in the rejected lighting branch")
        zeros.add(zero[1])
    for line in lines[reject + 7:shade] + lines[end + 1:-6]:
        copy = re.fullmatch(r"    (temp_\d+) = (temp_\d+);", line)
        if not copy or copy[2] not in zeros:
            raise ValueError("Unexpected rejected lighting output")
        zeros.add(copy[1])
    outputs = []
    for lane, line in zip("xyzw", lines[-6:-2]):
        output = re.fullmatch(rf"    out_attr0\.{lane} = (temp_\d+) \* fp_c3\.data\[135\]\.y;", line)
        if not output or output[1] not in zeros:
            raise ValueError("Expected zero RGBA before exposure")
        outputs.append(output[1])

    needed = {flag}
    early = []
    for i in range(gate, lines.index("void main()"), -1):
        assignment = re.match(r" +(?:\w+ )?(temp_\d+) = (.*);", lines[i])
        if assignment and assignment[1] in needed:
            if not lines[i].startswith(f"    {assignment[1]} = "):
                raise ValueError("Expected unconditional lighting inputs")
            early.append(i)
            needed.remove(assignment[1])
            needed.update(re.findall(r"\btemp_\d+\b", assignment[2]))
    if needed:
        raise ValueError("Missing deferred lighting inputs")
    start = min(early)
    # Keep a single exposure epilogue for both paths.
    shaded = [lines[i] for i in range(start, reject) if i not in early]
    shaded.extend(lines[reject + 7:shade])
    shaded.extend(line[4:] for line in lines[shade + 2:end])
    shaded.extend(lines[end + 1:-6])
    result = lines[:start] + [lines[i] for i in reversed(early)]
    result.extend([f"    if ({flag})", "    {", *("    " + line if line else line for line in shaded),
                   "    }", "    else", "    {", *(f"        {value} = 0.0;" for value in outputs),
                   "    }"])
    return result + lines[-6:]


def slim_contact(source, transform, *, share_mask=False):
    lines = transform(source)
    if share_mask:
        lines = share_projected_mask(lines)
    return early_deferred_reject(lines)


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


def decal_normal(source, *, layout=None):
    p = Patch(source, ((0, 1), (14, 9), (15, 14), (214, 15), (215, 34), (219, 56), (222, 58)), layout=layout)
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


def decal_volume(source, *, layout=None):
    p = Patch(source, ((0, 1), (19, 9), (26, 36), (44, 44), (47, 52), (48, 60), (83, 62), (84, 67), (332, 69)), layout=layout)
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


def lightmap_variant(source, *, layout=None):
    p = Patch(source, ((0, 1), (10, 4), (11, 12), (12, 17), (217, 18),
                       (218, 37), (222, 59), (241, 61)), mask=True, layout=layout)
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


def lightmap_a(source, *, layout=None):
    p = Patch(source, ((0, 1), (3, 9), (13, 14), (208, 16), (209, 34), (213, 56), (232, 58)), mask=True, layout=layout)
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


def lightmap_b(source, *, layout=None):
    p = Patch(source, ((0, 1), (3, 9), (13, 14), (216, 16), (217, 34), (221, 56), (240, 58)), mask=True, layout=layout)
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


def volume_mask(source, *, layout=None):
    p = Patch(source, ((0, 1), (13, 12), (18, 29), (26, 31), (27, 36), (317, 38)), mask=True, layout=layout)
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


def volume_mask_variant(source, *, layout=None):
    p = Patch(source, ((0, 1), (17, 17), (27, 25), (61, 30), (77, 41),
                       (86, 51), (124, 58), (368, 60)), mask=True, layout=layout)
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


def lightmap_c(source, *, layout=None):
    p = Patch(source, ((0, 1), (19, 9), (20, 14), (216, 15), (217, 16), (220, 34), (222, 58)), mask=True, layout=layout)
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


def decals_a(source, *, layout=None):
    p = Patch(source, material=True, mask=True, layout=layout)
    p.keep((330, 458), (459, 479))
    p.add(2, '// A nonzero decal mask enables all three samples.')
    p.add(2, statement('if ({})', 111), '{')
    p.keep((484, 805))
    return p.finish()


def decals_b(source, *, layout=None):
    p = Patch(source, material=True, mask=True, layout=layout)
    p.keep((333, 468), (469, 484))
    p.add(2, '// A nonzero decal mask enables all three samples.')
    p.add(2, statement('if ({})', 115), '{')
    p.keep((489, 811))
    return p.finish()


def decals_c(source, *, layout=None):
    p = Patch(source, material=True, mask=True, layout=layout)
    p.keep((348, 491), (492, 510))
    p.add(2, '// A nonzero decal mask enables all three samples.')
    p.add(2, statement('if ({})', 130), '{')
    p.keep((515, 827))
    return p.finish()


def forward(source, *, layout=None):
    p = Patch(source, ((0, 1), (10, 4), (11, 5), (12, 20), (14, 28),
                       (41, 61), (89, 129), (90, 91), (91, 97), (119, 103), (120, 99)), layout=layout)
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


def forward_variant(source, *, layout=None):
    p = Patch(source, ((0, 1), (8, 8), (9, 16), (10, 17), (11, 25),
                       (36, 58), (89, 126), (90, 88), (91, 94), (119, 100), (120, 96)), layout=layout)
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
    ("39b62a40972f6449", "@contact:off"): ("e0440485caa595cf", partial(slim_contact, transform=contact_off)),
    ("0f4eb97fa18bd7f8", "@contact:off"): ("6a70f3e72d83e5a1", contact_variant),
    ("2a10b079b7993982", "@contact:off"): ("f908b2d206f40861", contact_variant),
    ("2b4a127d92916a04", "@contact:off"): ("e40645f11afd5fbb", partial(slim_contact, transform=contact_variant)),
    ("2cdecf584f57de98", "@contact:off"): ("2adf069964b1e7c9", contact_variant),
    ("2d2955146babacf2", "@contact:off"): ("43fc9748d5428664", contact_variant),
    ("325664a1ad310a0e", "@contact:off"): ("a0843ea350f11a8f", contact_variant),
    ("3416631a5fddd576", "@contact:off"): ("f5e9bcd33b727886", contact_variant),
    ("35b39d32d9ca5e85", "@contact:off"): ("71621bbcf72f8fe7", partial(slim_contact, transform=contact_variant)),
    ("4ebcf1b0b0518298", "@contact:off"): ("ff22b22d5067eb60", partial(slim_contact, transform=contact_variant)),
    ("5b43238fdea5e91b", "@contact:off"): ("385320556238e44a", contact_variant),
    ("8c0dea6fe0babb39", "@contact:off"): ("74b26f62cb1b3198", contact_variant),
    ("c91244332ce2f3a7", "@contact:off"): ("f0b35286c5f32669", contact_variant),
    ("e81df01b15b2f040", "@contact:off"): ("9b6fc1dfa24b4ee2", contact_variant),
    ("ea242cda51c1b83d", "@contact:off"): ("6f4dc4b8e1b16035", partial(slim_contact, transform=contact_variant)),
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
    # The projection defaults are observable only on the skipped branch.
    # Inside transmission the six-model test already implies (model | 1)
    # is 3, 5, 7 or 9, including the independent model-5 texture lookup.
    if model is None:
        start = 177 if first == 160 else 175
        result = 48 if first == 160 else 47
        lines[start:start + 7] = [f"    {temp(result)} = 1.0;"]
        predicate = "temp_41 == 9 || temp_41 == 7 || temp_41 == 5 || !temp_42"
    else:
        if model == 15:
            lines[241:249] = [source[247], "    temp_33 = 0.5;"]
        else:
            lines[243:250] = ["    temp_33 = 0.5;"]
        predicate = "temp_56"
    for i, line in enumerate(lines):
        lines[i] = line.replace(f"{predicate} ? temp_6.y : 0.0", "temp_6.y").replace(
            "temp_56 ? temp_7 : 0.0", "temp_7")

    # Both final square roots become one at zero shadow strength. Two
    # variants still need the depth-dependent alpha even on that path.
    start = lines.index("    temp_0 = gl_FragCoord.x;")
    if first in (159, 256):
        start += 5
        depth = next(i for i, line in enumerate(lines) if "fp_c4.data[65]" in line)
        lines.insert(start, lines.pop(depth))
        lines.insert(start + 1, lines.pop(-3))
        start += 2
        full = "    out_attr0.xyz = vec3(1.0);"
    else:
        full = "    out_attr0 = vec4(1.0);"
    if first != 256:
        # Start the independent model lookup before the normal samples.
        index = next(i for i, line in enumerate(lines) if " & 15;" in line)
        normal = next(i for i, line in enumerate(lines) if line.startswith("    temp_5 = "))
        lines.insert(normal, lines.pop(index))
    lines[start:start] = ["    if (fp_c3.data[2].x == 0.0)", "    {", "    " + full, "        return;", "    }"]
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


def fold_loads(source):
    return volume_loads(fold_decal_mask(source))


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
    "6d5418ed3d31d5d5": ("a0bf5431f9d54617", fold_loads),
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
    "c606e5fc4f3093fb": ("32c2ca48a200fb3f", fold_loads),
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
    "d2b9dbc233ab6bb5": ("21a439a9563334d0", fold_loads),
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
    return schedule_words(fold_decal_mask(list(source)))


def schedule_words(source, *, constant_only=False):
    """Sink immutable native descriptor reads to their single consumers."""
    out = source.copy()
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
        if constant_only and not offset_expr.isdigit():
            continue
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
    if (sum(line.strip() == "discard;" for line in out) != 1
            or any(re.search(r"\b(?:gl_FragDepth|gl_SampleMask|imageStore)\b", line) for line in out)
            or len({line.split(".")[0] for line in out if line.startswith("    out_attr")}) != 6):
        raise ValueError("Expected the prepassed six-MRT cutout shader")
    return foliage_world_variation(out)


def foliage_world_variation(source):
    # These two materials use finite normalized texture channels. Keep all
    # blend arithmetic, including the zero multiply, on both sides of the guard.
    live = [i for i, line in enumerate(source) if line.strip() == "discard;"]
    end = source.index("    }", live[0]) + 1
    matrix = source[end]
    if "fp_c3.data[46].w" not in matrix:
        raise ValueError("Missing world-position reconstruction")
    indices = [end]
    limit = next(i for i in range(end, len(source)) if " * fp_c6.data[3].z;" in source[i])
    for i in range(end + 1, limit):
        line = source[i]
        if " = texture(" in line and ("fp_c3.data[46].x" in line
                                      or line.endswith((").x;", ").xyz;"))):
            indices.append(i)
    if len(indices) != 4 or "fp_c6.data[3].y" not in source[indices[-1]]:
        raise ValueError("Missing foliage variation samples")
    _, _, mask, color = [source[i].split(" = ")[0] for i in indices]
    setup_refs = set(SHADER_TEMP.findall(source[indices[0]] + source[indices[1]]))
    for i in range(live[0] - 1, source.index("void main()"), -1):
        match = SHADER_ASSIGN.fullmatch(source[i])
        if (match and match[2] in setup_refs and match[3] in
                ("1.0 / fp_c6.data[2].x", "gl_FragCoord.z")):
            indices.insert(0, i)
    lines = ([line for i, line in enumerate(source[:end]) if i not in indices]
             + ["    if (fp_c6.data[3].z != 0.0)", "    {"]
             + ["    " + source[i] for i in sorted(indices)]
             + ["    }", "    else", "    {", f"    {mask} = 0.0;",
                f"    {color} = vec3(0.0);", "    }"]
             + [line for i, line in enumerate(source[end:], end) if i not in indices])
    first = next(i for i, line in enumerate(lines) if line.startswith("layout"))
    lines[first:first] = ["layout(early_fragment_tests) in;", ""]
    return lines


SHADER_TEMP = re.compile(r"\btemp_\d+\b")
SHADER_ASSIGN = re.compile(r"( +)(temp_\d+) = (.+);")


def point_cubemap_sequential(source):
    """Schedule the translated six-face cull and emission in layer order."""
    if "layout (triangle_strip, max_vertices = 18) out;" not in source:
        raise ValueError("Expected six cubemap faces")
    guards = [i for i, line in enumerate(source) if line.startswith("    if ")
              and line.count("clamp(") == 18 and line.count(" || ") == 5]
    if len(guards) != 6:
        raise ValueError("Expected six frustum rejects")
    transforms = {}
    inputs = {}
    setup = []
    for line in source[:guards[0]]:
        match = SHADER_ASSIGN.fullmatch(line)
        if match and match[1] == "    ":
            name, expr = match[2], match[3]
            if re.fullmatch(r"in_attr\d+\[temp_\d+\]\.[xyzw]", expr):
                if name in inputs:
                    raise ValueError("Reassigned geometry input")
                inputs[name] = expr
                continue
            if "gp_c3.data[" in expr:
                if name in transforms or not expr.startswith("fma("):
                    raise ValueError("Unexpected clip transform")
                transforms[name] = line
                continue
        setup.append(line)
    if len(transforms) != 72:
        raise ValueError("Expected 12 clip components per face")
    positions = {name for line in transforms.values() for name in SHADER_TEMP.findall(line.split(" = ")[1])}
    if len(positions) != 12 or not positions <= inputs.keys():
        raise ValueError("Unexpected clip position inputs")
    if len({inputs[name].split("[")[0] for name in positions}) != 1:
        raise ValueError("Clip positions use multiple attributes")
    payload = {name: expr for name, expr in inputs.items() if name not in positions}
    if any(set(SHADER_TEMP.findall(line.split(" = ")[-1])) & (payload.keys() | transforms.keys())
           for line in setup if not line.strip().endswith(";") or " = " in line):
        raise ValueError("Geometry setup uses a face result before culling")
    result = setup + [f"    {name} = {expr};" for name, expr in inputs.items() if name in positions]
    used = set()
    for face, (start, end) in enumerate(zip(guards, guards[1:] + [len(source)])):
        block = source[start:end]
        clip = set(SHADER_TEMP.findall(block[0]))
        exported = re.findall(r"gl_Position\.[xyzw] = (temp_\d+);", "\n".join(block))
        if (len(clip) != 12 or clip != set(exported) or len(exported) != 12
                or clip & used or not clip <= transforms.keys()
                or sum(line.strip() == "EmitVertex();" for line in block) != 3
                or sum(line.strip() == "EndPrimitive();" for line in block) != 1
                or {line.strip() for line in block if "gl_Layer =" in line} != {f"gl_Layer = {face};"}):
            raise ValueError("Unexpected cubemap face emission")
        used.update(clip)
        result.extend(line for name, line in transforms.items() if name in clip)
        for line in block:
            if SHADER_TEMP.search(line) and set(SHADER_TEMP.findall(line)) & payload.keys():
                if not re.fullmatch(r" +out_attr\d+\.[xyzw] = temp_\d+;", line):
                    raise ValueError("Geometry payload is used outside an export")
                line = SHADER_TEMP.sub(lambda m: payload.get(m[0], m[0]), line)
            result.append(line)
    return result


SKIN_FETCH = re.compile(r"texelFetch\(samplerBuffer\(uvec2\(floatBitsToUint\(vp_c16\.data\[[2-7]\]\.x\), 0u\)\), temp_\d+(?: \+ [12])?\)\.xyzw")
SKIN_FMA = re.compile(r"fma\((temp_\d+)(\.[xyzw])?, (temp_\d+), (.*)\)")
SKIN_MUL = re.compile(r"(temp_\d+)(\.[xyzw])? \* (temp_\d+)")
SKIN_ALIAS = re.compile(r"(temp_\d+)\.([xyzw])")
SKIN_DECL = re.compile(r" +precise (float|vec4) (temp_\d+);")
SKIN_EXPORT = re.compile(r" +(out_attr\d+|gl_Position)(?:\.[xyzw])? = [^;{}]+;")


def skin_blend(expr, versions, loads, aliases, partials, scalars):
    """Resolve each operand at its original read, including saved scalar prefixes."""
    terms = []
    while True:
        fma = SKIN_FMA.fullmatch(expr)
        mul = SKIN_MUL.fullmatch(expr)
        if not (fma or mul):
            break
        name, axis, weight = (fma or mul).groups()[:3]
        if not axis and name in aliases:
            name, axis, version = aliases[name]
            if versions[name] != version:
                return None
        if name not in loads or not axis or weight not in scalars:
            return None
        terms.append((name, versions[name], weight, versions.get(weight), axis[-1]))
        if mul:
            break
        expr = fma[4]
    if not terms:
        return None
    terms.reverse()
    seed = None
    if not mul:
        if expr not in scalars:
            return None
        if expr in partials:
            prefix, _, seed = partials[expr]
            terms = list(prefix) + terms
        else:
            seed = (expr, versions.get(expr))
    lane = terms[0][-1]
    if any(t[-1] != lane for t in terms):
        return None
    return tuple(terms), lane, seed


def sequential_skin_block(block, offset, scalars, vectors):
    """Group only identical versioned multiply/FMA chains in one basic block."""
    versions = {}
    loads = set()
    aliases = {}
    partials = {}
    groups = {}
    for i, line in enumerate(block):
        match = SHADER_ASSIGN.fullmatch(line)
        if not match:
            continue
        _, dst, expr = match.groups()
        blend = None
        if dst in scalars:
            blend = skin_blend(expr, versions, loads, aliases, partials, scalars)
        versions[dst] = i
        loads.discard(dst)
        aliases.pop(dst, None)
        partials.pop(dst, None)
        if dst in vectors and SKIN_FETCH.fullmatch(expr):
            loads.add(dst)
        elif dst in scalars and (alias := SKIN_ALIAS.fullmatch(expr)) and alias[1] in loads:
            aliases[dst] = (*alias.groups(), versions[alias[1]])
        elif blend:
            terms, lane, seed = blend
            if len(terms) == 4:
                key = tuple(t[:-1] for t in terms), seed is not None
                groups.setdefault(key, []).append((i, lane, dst, seed))
            elif len(terms) < 4:
                partials[dst] = blend

    insertions = {}
    replacements = {}
    for (terms, extends), members in groups.items():
        if len(members) != 4 or {lane for _, lane, _, _ in members} != set("xyzw"):
            continue
        start = members[0][0]
        seeds = {lane: seed for _, lane, _, seed in members if seed}
        dependencies = [(name, version) for term in terms for name, version in
                        ((term[0], term[1]), (term[2], term[3]))]
        dependencies.extend(seeds.values())
        # No dependency may be written between its original read and the last
        # scalar write. This also rejects self-overwrites and stale prefixes.
        if any(versions.get(name) != version or version is not None and version >= start
               for name, version in dependencies):
            continue
        indent = block[start][:len(block[start]) - len(block[start].lstrip())]
        row = f"skinRow{offset + start}"
        first, *rest = terms
        if extends:
            accumulator = "vec4(" + ", ".join(seeds[lane][0] for lane in "xyzw") + ")"
            init = f"fma({first[0]}, vec4({first[2]}), {accumulator})"
        else:
            init = f"{first[0]} * {first[2]}"
        insertions[start] = [f"{indent}precise vec4 {row} = {init};"]
        insertions[start].extend(f"{indent}{row} = fma({name}, vec4({weight}), {row});"
                                 for name, _, weight, _ in rest)
        for i, lane, dst, _ in members:
            replacements[i] = f"{indent}{dst} = {row}.{lane};"
    if not insertions:
        return block
    result = [line for i, old in enumerate(block)
              for line in (*insertions.get(i, ()), replacements.get(i, old))]
    return sink_skin_loads(sink_skin_loads(result, aliases=True), aliases=False)


def sink_skin_loads(source, *, aliases):
    """Delay a single definition only up to its first read in this basic block."""
    at = {}
    moved = set()
    fetches = set()
    for i, line in enumerate(source):
        load = SHADER_ASSIGN.fullmatch(line)
        if not load:
            continue
        indent, name, expr = load.groups()
        fetches.discard(name)
        if SKIN_FETCH.fullmatch(expr):
            fetches.add(name)
            if aliases:
                continue
        elif not aliases or not (alias := SKIN_ALIAS.fullmatch(expr)) or alias[1] not in fetches:
            continue
        dependencies = set(SHADER_TEMP.findall(expr))
        for j in range(i + 1, len(source)):
            following = source[j]
            assignment = SHADER_ASSIGN.fullmatch(following)
            if assignment and assignment[2] in dependencies | {name}:
                break
            if name in SHADER_TEMP.findall(following):
                if following.startswith(indent) and not following[len(indent)].isspace():
                    at.setdefault(j, []).append(line)
                    moved.add(i)
                break
    return [line for i, old in enumerate(source) for line in (*at.get(i, ()), *((old,) if i not in moved else ()))]


def sequential_skin_rows(source, *, required=True):
    """Treat every scope, branch, call and unrecognized write as a barrier."""
    scalars = set()
    vectors = set()
    result = []
    start = 0
    for i, line in enumerate(source):
        if decl := SKIN_DECL.fullmatch(line):
            (scalars if decl[1] == "float" else vectors).add(decl[2])
        if SHADER_ASSIGN.fullmatch(line) or SKIN_EXPORT.fullmatch(line):
            continue
        result.extend(sequential_skin_block(source[start:i], start, scalars, vectors))
        result.append(line)
        start = i + 1
    result.extend(sequential_skin_block(source[start:], start, scalars, vectors))
    if required and result == source:
        raise ValueError("Missing supported matrix-row skinning")
    return result


def four_bone_skin(source):
    """Remove the second influence block while keeping the vertex exports."""
    condition = "floatBitsToUint(vp_c3.data[0].x) > 4u"
    primary = source.copy()
    guard = f"    if (!(!({condition})))"
    for i, line in enumerate(source):
        match = SHADER_ASSIGN.fullmatch(line)
        if match and match[1] == "    " and match[3] == condition:
            # The translated shader can use the same flag to seed the
            # four-influence path before it reaches the extra influence block.
            guard = f"    if (!(!{match[2]}))"
            primary[i] = f"    {match[2]} = false;"
            break
    if source.count(guard) != 1:
        raise ValueError("Missing eight-influence skinning guard")
    start = source.index(guard)
    end = source.index("    }", start)
    secondary = source[start + 2:end]
    del primary[start:end + 1]
    weights = [i for i, line in enumerate(primary)
               if re.fullmatch(r"    temp_\d+ = in_attr4\.[xyzw];", line)]
    indices = [i for i, line in enumerate(primary)
               if re.fullmatch(r"    temp_\d+ = in_attr3\.[xyzw];", line)]
    fetches = [m for m in map(SHADER_ASSIGN.fullmatch, secondary)
               if m and SKIN_FETCH.fullmatch(m[3])]
    if (source[start + 1] != "    {" or source[end + 1:end + 2] == ["    else"] or len(weights) != 4 or
            {primary[i][-2] for i in weights} != set("xyzw") or
            len(indices) != 4 or len(fetches) != 12 or
            any(not SHADER_ASSIGN.fullmatch(line) for line in secondary) or
            any(re.search(r"\bin_attr1[45]\.", line) for line in primary)):
        raise ValueError("Unexpected eight-influence skinning layout")

    # A zero primary sum still uses the first primary bone. This avoids a
    # zero transform even when all nonzero weights were in the dropped set.
    for i in weights:
        primary[i] = primary[i].replace("in_attr4.", "skinWeights.")
    first = min(indices[0], weights[0])
    primary[first:first] = [
        "    precise float skinSum = in_attr4.x + in_attr4.y + in_attr4.z + in_attr4.w;",
        "    precise vec4 skinWeights = skinSum >= 1e-6",
        "        ? in_attr4 * (1.0 / max(skinSum, 1e-6)) : vec4(1.0, 0.0, 0.0, 0.0);",
    ]
    return sequential_skin_rows(primary, required=False)


def wave5_shadow_skin(source):
    """Replay the pinned Wave 5 schedule for the one pre-existing shadow override."""
    if "65fd76156e00015d" not in translation_digests(("\n".join(source) + "\n").encode()):
        raise ValueError("Unexpected Wave 5 shadow translation")
    lines = source.copy()
    # The original schedule delays these immutable reads past four unrelated
    # conditionals. Only the exact pinned input has this layout.
    lines[321:321] = [source[i] for i in (270, 271, 274)]
    lines[322:322] = [source[i] for i in (264, 267, 268, 269, 272, 273, 275, 276, 277)]
    del lines[267:278]
    del lines[264]
    return sequential_skin_rows(lines)


def vertex_stub(source, position):
    outputs = [line for line in source if re.fullmatch(
        r"layout \(location = \d+\) out vec4 out_attr\d+;", line)]
    if not outputs or len(outputs) != sum(" out " in line for line in source):
        raise ValueError("Unexpected vertex output layout")
    lines = ["#version 450 core", *outputs, "void main()", "{",
             f"    gl_Position = vec4({position}, 1.0);", "    gl_PointSize = 1.0;"]
    for index in sorted(set(re.findall(r"gl_ClipDistance\[(\d+)\]", "\n".join(source)))):
        lines.append(f"    gl_ClipDistance[{index}] = 0.0;")
    for output in outputs:
        lines.append(f"    {output.split()[-1][:-1]} = vec4(0.0);")
    return [*lines, "}"]


def velocity_off_vs(source):
    return vertex_stub(source, "2.0, 2.0, 2.0")


def point_shadow_vs_off(source):
    position = [line.strip() for line in source if "gl_Position" in line]
    if position != [f"gl_Position.{lane} = {value}.0;" for lane, value in zip("xyzw", "0001")]:
        raise ValueError("Expected a GS-only shadow vertex shader")
    return vertex_stub(source, "0.0, 0.0, 0.0")


def point_shadow_gs_off(source):
    layers = re.findall(r"gl_Layer = (\d+);", "\n".join(source))
    if ("layout (triangle_strip, max_vertices = 18) out;" not in source or
            "layout (invocations = 1, triangles) in;" not in source or
            layers != [str(face) for face in range(6) for _ in range(3)] or
            sum(line.strip() == "EmitVertex();" for line in source) != 18):
        raise ValueError("Expected six cubemap faces")
    return ["#version 450 core", "layout (invocations = 1, triangles) in;",
            "layout (triangle_strip, max_vertices = 1) out;", "void main() {}"]


def point_shadow_projection_off(source):
    outputs = [line for line in source if " out " in line]
    if (outputs != ["layout (location = 0) out vec4 out_attr0;"]
            or sum(line.count("samplerCubeShadow(") for line in source) != 5):
        raise ValueError("Expected a single-target point shadow projection")
    return [source[0], *outputs, "void main()", "{", "    out_attr0 = vec4(1.0);", "}"]


def point_shadow_lighting_off(source):
    lines = source.copy()
    index, = [i for i, line in enumerate(source) if "samplerCubeShadow(" in line]
    sample = re.fullmatch(r"( +temp_\d+ = )texture\(samplerCubeShadow\(.*\);", source[index])
    if not sample:
        raise ValueError("Expected a scalar cubemap comparison")
    lines[index] = sample[1] + "1.0;"
    return lines


def secondary_normal_taps(source):
    # In both projection paths the depth blend is independent of the normal
    # taps. Vote before branching to keep implicit derivatives available.
    taps = [i for i, line in enumerate(source) if " = texture(" in line and "uint(temp_21)" in line]
    if len(taps) != 8 or not source[301].startswith("    temp_98 = clamp("):
        raise ValueError("Unexpected secondary normal and depth-blend layout")
    setup = (230, 231, 238, 249, 250, 256)
    depth_merges = (257, 258, 259, *range(260, 271), 273, 274,
                    *range(275, 285), *range(288, 298), 301)
    replacements = dict.fromkeys((*taps, *setup, *depth_merges), ())
    replacements[taps[0]] = [source[i] for i in setup] + [
        "    temp_94 = temp_71;",
        "    if (temp_70)", "    {",
        source[268],
        "        temp_83 = temp_79;",
        source[277], source[282],
        "        temp_94 = temp_80 + temp_86;", "    }",
        source[301],
        "    if (!allInvocationsARB(temp_98 == 0.0))", "    {",
        *["    " + source[i] for i in taps], "    }", "    else", "    {",
        *[f"    {source[i].split(' = ')[0]} = vec2(0.5);" for i in taps], "    }",
    ]
    return [line for i, old in enumerate(source) for line in replacements.get(i, (old,))]


def guarded_post_overlays(source):
    # Consume the same rectangle predicates and keep the original blend math.
    # The vote avoids changing implicit derivatives along a rectangle edge.
    lines = source.copy()
    for sample, mask in reversed(((178, 200), (185, 204), (187, 209), (213, 230))):
        rect = re.search(r" \* \((.+) \? 1\.0 : 0\.0\);$", source[mask])
        tap = source[sample]
        if not rect or " = texture(" not in tap:
            raise ValueError("Missing guarded overlay sample")
        name = tap.split(" = ")[0].strip()
        lines[sample:sample + 1] = [f"    {name} = vec4(0.0);",
                                   f"    if (!allInvocationsARB(!({rect[1]})))", "    {",
                                   "    " + tap, "    }"]
    taps = [line for line in lines if " = texture(" in line and "uint(temp_21)" in line]
    if len(taps) != 3 or "temp_98 = clamp(" not in source[286]:
        raise ValueError("Missing scrolling samples or mask")
    first = lines.index(taps[0])
    mask = source[286].rsplit(" * ", 1)[1].rsplit(", 0.0, 1.0)", 1)[0]
    lines[first:first + 3] = [f"{line.split(' = ')[0]} = 0.0;" for line in taps] + [
        f"    if (!allInvocationsARB({mask} == 0.0))", "    {",
        *["    " + line for line in taps], "    }",
    ]
    return lines


def reuse_cube_lod(source):
    lod = "vp_c3.data[114].z"
    taps = [(i, line.split(" = ")) for i, line in enumerate(source) if " = textureLod(samplerCube" in line]
    if len(taps) != 2:
        raise ValueError("Expected two cubemap samples")
    (_, (first, biased)), (i, (second, zero)) = taps
    if biased.replace(lod, "0.0") != zero:
        raise ValueError("Cubemap sample descriptors or coordinates differ")
    return source[:i] + [f"{second} = {lod} == 0.0 ? {first.strip()} : {zero}"] + source[i + 1:]


def motion_tile_off(source):
    """Retain dispatch dimensions for the motion-blur-off compute swap."""
    workgroup, = [line for line in source if re.fullmatch(
        r"layout \(local_size_x = \d+, local_size_y = \d+, local_size_z = \d+\) in;", line)]
    return [source[0], workgroup, "", "void main() {}"]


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


def contact_rays_off(source, *, remove_dead_rays=False):
    """Keep projected shadows and take both zero-length paths in the split layout."""
    lines = source.copy()
    heads = [i for i, line in enumerate(lines) if '0.25' in line and 'textureLod(' in line
             and line.endswith(' : -1.0;')]
    if len(heads) != 2:
        raise ValueError('Expected two contact traces')
    for first in reversed(heads):
        start = next(i for i in range(first, 0, -1) if lines[i].strip().startswith('if ('))
        pad = lines[start].split('if (')[0]
        end = lines.index(pad + '}', first)
        length, = [i for i in range(start - 24, start) if re.fullmatch(
            pad + r'temp_\d+ = temp_\d+ \? .+ : (0x3F000000|0\.5);', lines[i])]
        if sum('textureLod(' in s for s in lines[start:end]) != 10:
            raise ValueError('Expected eight depth and two hit lookups')
        zero = '0' if lines[length].endswith('0x3F000000;') else '0.0'
        assignment = lines[length].split(' = ')[0]
        if remove_dead_rays:
            if lines[end + 1] == pad + "else":
                raise ValueError("Expected a separate no-hit path")
            value = assignment.strip()
            test = f"intBitsToFloat({value})" if zero == "0" else value
            condition = lines[start].strip()
            if condition != f"if (!(!({test} > 0.0)))":
                predicate = re.fullmatch(r"if \(!\(!(temp_\d+)\)\)", condition)
                if not predicate or f"{pad}{predicate[1]} = {test} > 0.0;" not in lines[length:start]:
                    raise ValueError("Expected a positive-length contact ray")
            del lines[start:end + 1]
        lines[length] = assignment + ' = ' + zero + ';'
        # Let the compiler fold the existing zero-length control flow.
    return fold_contact_tests(lines)


def deferred_contact_off(source):
    return contact_rays_off(deferred_mask(source), remove_dead_rays=True)


def area_lighting(source):
    """Share the two LTC table reads across the six mutually exclusive material paths."""
    contact = 'data[17]' in source[3525]
    model = temp(26 if contact else 27)
    lines = source.copy()
    shift = 8 if contact else 0
    start = 3496 + shift
    # All six use the same roughness and clamped view angle. Models 4 and 5
    # use separate layered lookups. Model 7 and the fallback need neither.
    pair = [3517, 3761, 4029, 4902, 5116, 5298]
    a = pair[0] + shift
    pad = ' ' * 24
    mask = sum(1 << i for i in (1, 2, 3, 6, 8, 9, 10, 11))
    shared = [pad + 'precise vec4 ltcMatrix = vec4(0.0);', pad + 'precise vec2 ltcScale = vec2(0.0);',
              pad + f'if (({mask:#x} & (1 << {model})) != 0)', pad + '{']
    shared.extend(pad + '    ' + lines[i].strip() for i in range(a - 4, a))
    shared.extend(pad + '    ' + name + ' = ' + lines[i].split(' = ')[1]
                  for i, name in ((a, 'ltcMatrix'), (a + 5, 'ltcScale')))
    shared.append(pad + '}')
    if not lines[start].startswith(pad + 'if ('):
        raise ValueError('Unexpected material dispatch')
    for index in pair:
        for offset in (0, 5):
            i = index + shift + offset
            if ('textureLod(' not in lines[i] or lines[i].split(' = ')[1].split(', vec2(')[0] !=
                    source[a + offset].split(' = ')[1].split(', vec2(')[0]):
                raise ValueError('Unexpected area lookup')
            lines[i] = lines[i].split(' = ')[0] + ' = ' + ('ltcScale;' if offset else 'ltcMatrix;')
    lines[start:start] = shared
    if contact:
        return deferred_mask(contact_length_off(lines))
    # deferred_channels uses fixed source positions. Apply it before insertion.
    del lines[start:start + len(shared)]
    result = deferred_channels(lines)
    at = result.index(lines[start][4:], result.index(lines[start - 1][4:]))
    result[at:at] = [s[4:] for s in shared]
    return fold_contact_tests(result)


def tiled_lighting(source):
    """Return black immediately for empty tiles or unlit pixels."""
    first = 5806
    if source[first].strip() != 'if (temp_18)' or source[5820].strip() != 'if (!temp_18)':
        raise ValueError('Unexpected light tile gate')
    return (source[:first + 2] + ['        out_attr0 = vec4(0.0);', '        return;', '    }'] +
            source[5812:5820] + [s[4:] for s in source[5822:15311]] + source[15312:])


def bilateral_filter(source):
    """Stream the 25-tap weighted RGB and denominator reductions in original FMA order."""
    start = source.index('    {', source.index('void main()') + 2) + 1
    sums = [i for i, s in enumerate(source) if s.count('fma(') >= 24]
    if len(sums) != 4:
        raise ValueError('Unexpected bilateral filter')
    first, red, blue, green = sums
    end = red + 1
    defs = {}
    for i in range(start, end):
        if i not in sums:
            name, expr = source[i].strip().split(' = ')
            if name in defs:
                raise ValueError('Repeated tap definition')
            defs[name] = source[i]
    result = source[:start]
    tail = source[end:]
    chains = []
    for i, name in zip(sums, ('weightSum', 'redSum', 'blueSum', 'greenSum')):
        line = source[i]
        expr = line.split(' = ')[1].split('fma(' * (3 if i > red else 1), 1)[1]
        expr = 'fma(' + expr
        ops = []
        for _ in range(24):
            op = re.match(r'fma\(temp_\d+(?:\.[xyz])?, temp_\d+, ', expr)
            ops.append(op[0])
            expr = expr[op.end():]
        base = expr.split(')' * 24)[0]
        original = ''.join(ops) + base + ')' * 24
        if original not in line:
            raise ValueError('Unexpected filter expression')
        chains.append([f'precise float {name} = {base};'] + [f'{name} = {op}{name});' for op in reversed(ops)])
        if i > red:
            tail[i - end] = line.replace(original, name)
    def emit(line):
        for dep in re.findall(r'temp_\d+', line):
            if dep in defs:
                emit(defs.pop(dep))
        result.append(line)
    for taps in zip(*chains):
        for tap in taps:
            emit('        ' + tap)
    result.append(source[first].split(' = ')[0] + ' = weightSum;')
    for line in list(defs.values()):
        if line.split()[0] in defs:
            emit(defs.pop(line.split()[0]))
    return result + [source[red].split(' = ')[0] + ' = redSum;'] + tail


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


def motion_off(source):
    # temp_3/4 map the velocity tiles. Scene color uses the original in_attr0 UV.
    return source[:45] + [source[55], *source[195:198], source[208],
                          "    out_attr0 = vec4(temp_13, 0.0);", "}"]


def outline(source, *, trim):
    # Preserve the center sample, matching depth/material test, exposure and
    # alpha. Only the four clamped neighbors and the edge mask can be omitted.
    wide = len(source) == 128
    first, mask, u, v, center = (86, 13, 15, 10, 23) if wide else (84, 11, 14, 12, 21)
    lines = material_filter(source, first + center + 12)
    lines[first + mask] = material_range(lines[first + mask])
    result = lines[:first] + [lines[first + i] for i in (0, 1, 2, 3, 4, 5, 6, 8, 9, mask, v, u)]
    result.extend(lines[first + center:first + center + 8])
    rgb = ", ".join(temp(center + i) for i in (5, 7, 6))
    plain = f"out_attr0 = vec4(max(vec3(0.0), vec3({rgb})) * fp_c4.data[135].y, 1.0);"
    if not trim:
        return result + ["    " + plain, "}"]
    # The original radius bottoms out at 0.70 / 0.00125. Vote before
    # branching to keep implicit texture derivatives valid in mixed quads.
    result += ["    if (allInvocationsARB(temp_9 >= 560.0 || floatBitsToUint(temp_6) == 20u))",
               "    {", "        " + plain, "        return;", "    }"]
    result.append(lines[first + 7])
    result.extend(lines[first + i] for i in range(10, center) if i not in (mask, u, v))
    return result + lines[first + center + 8:]


def outline_fast(source):
    return outline(source, trim=True)


def outline_off(source):
    return outline(source, trim=False)


def distance_fade(source):
    # Both layouts interpolate from unity to a clamped distance fade. At
    # zero strength the depth lookup and world reconstruction are unused.
    return (source[:64] + ["    temp_8 = fp_c4.data[135].z;", "    if (fp_c5.data[0].x != 0.0)", "    {"]
            + ["    " + line for line in source[64:68]] + ["    }"] + source[68:])


def depth_composite(source):
    # Keep both implicit samples unconditional. min(alpha, clamp(mask, 0, 1))
    # equals alpha for non-positive alpha. Unsigned IDs pass a non-positive
    # threshold, so the remaining depth test can use zero as the ID then.
    return (source[:65] + source[69:74] + ["    temp_12 = temp_6.w;", "    if (temp_6.w > 0.0)", "    {"]
            + ["    " + line for line in source[65:69]]
            + ["        temp_11 = 0.0;", "        if (fp_c5.data[0].x > 0.0)", "        " + source[74],
               "    " + source[75], "    }"] + source[76:])


def radial_repeat(source):
    # The loop counter and step are uniform. Cache tap zero when all UVs
    # coincide, retaining every HDR addition and the final normalization.
    return (source[:89] + ["        precise vec3 sampleRGB;"] + source[89:96]
            + ["            if (temp_13 == 0 || temp_9 != 0.0)",
               "    " + source[96].replace("temp_17 = ", "sampleRGB = "),
               "            temp_17 = sampleRGB;"] + source[97:])


def skinned_depth(source, order=(0, 1, 2), *, early=False, interleave=False):
    """Blend complete matrix rows before applying the original vertex math.

    The primary weights accumulate in y,x,z,w order, the optional four in
    x,y,z,w order. Each final FMA identifies the row and component needed
    by the translator's scalar outputs. Schedule independent rows to limit
    the lifetime of buffer loads without changing any per-component chain.
    """
    first = source.index("    temp_0 = in_attr3.x;")
    branch = source.index("    if (!(!(floatBitsToUint(vp_c3.data[0].x) > 4u)))")
    end = source.index("    }", branch)
    lines = source[:first]
    for part, indices, lanes, indent in (
            (source[first:branch], 3, "yxzw", "    "),
            (source[branch + 2:end], 14, "xyzw", "        ")):
        if indices == 14:
            lines.extend(source[branch:branch + 2])
        inputs = [line for line in part if " = in_attr" in line
                  and not re.search(r" = in_attr(?:3|4|14|15)\.", line)]
        if early:
            lines.extend(inputs)
        taps = [line.split(" = ")[0].strip() for line in part if "texelFetch(" in line]
        # Both pinned blocks finish with the three rows of the w influence.
        operations = []
        copies = []
        for row in order:
            name = f"boneRow{row}"
            for j, lane in enumerate(lanes):
                address = f"floatBitsToInt(in_attr{indices}.{lane}) * 3 + {row}"
                fetch = f"texelFetch(samplerBuffer(uvec2(floatBitsToUint(vp_c16.data[2].x), 0u)), {address})"
                weight = f"in_attr{indices + 1}.{lane}"
                if j == 0 and indices == 3:
                    operations.append(f"{indent}precise vec4 {name} = {fetch} * {weight};")
                else:
                    operations.append(f"{indent}{name} = fma({fetch}, vec4({weight}), {name});")
            for line in part:
                if f" = fma({taps[9 + row]}." in line:
                    dst, expr = line.split(" = ")
                    copies.append(f"{dst} = {name}.{expr.split('.')[1][0]};")
        if len(copies) != 12:
            raise ValueError("Incomplete skinned matrix")
        if interleave:
            operations = [op for i in range(4) for op in operations[i::4]]
        lines.extend(operations + copies)
        if not early:
            lines.extend(inputs)
        lines.extend(line for line in part if re.search(r" = temp_\d+;", line))
    return lines + source[end:]


def depth_rows(source, *, skip=()):
    # As in row_address(), the stride (0x250) and every row offset are
    # multiples of 16. The last component (+12) fits even on row 0xfffffff0.
    # Compare the final low word to the base, including for unaligned bases.
    # Retain the original chains on selected rows to avoid register spills.
    lines = source.copy()
    base = next(re.search(r"vp_c16\.data\[\d+\]", line)[0] for line in source if "vp_c16.data[" in line
                and "].y)" in line and "floatBitsToInt(vp_c16" in line)
    for i, line in enumerate(source):
        if " = LoadMultiNative(" in line and i not in skip:
            start, address = line.split(", ", 1)[0].split("LoadMultiNative(")
            lines[i] = (f"{start}LoadMultiNative({address}, floatBitsToInt({base}.y) + "
                        f"(uint({address}) < floatBitsToUint({base}.x) ? 1 : 0));")
    return lines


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


def material_range(line):
    return line.split(" ? ")[0] + " ? (floatBitsToUint(temp_6) - 1u < 5u ? 1.0 : 0.0) : 0.0;"


def post_material_range(source):
    """The two integer masks intersect at IDs 1 through 5. Keep the depth test."""
    lines = source.copy()
    i = next(i for i, line in enumerate(lines) if line.startswith("    temp_13 = "))
    lines[i] = material_range(lines[i])
    return material_filter(lines, 121)


RULES.update({
    ("c0b1c975c113728f", "@gbuffer:fast"): ("97e6d4b607493a39", fold_decal_mask),
    ("3d956b66a98d355b", "@gbuffer:fast"): ("87fab98763e05275", scheduled_native_material),
    ("eae86558e1c629f7", "@mblur:fast"): ("e73a6b6b29a783df", motion_gather),
    ("a4f0c94999a50ea2", "@gbuffer:fast"): ("03071ad165a2c58a", lean),
    ("e4b975e7d58e7c8d", "@gbuffer:fast"): ("46025fa4a46c3919", lean),
    ("845378df624ba9e5", "@gbuffer:fast"): ("96f5b24253d34628", row_address),
    ("bb0e9357d643c653", "@gbuffer:fast"): ("1ad060208ee8ca0c", row_address),
    ("732187dbbef6367d", "@gbuffer:fast"): ("d2aa281be83d8838", row_address),
    ("871b30ec40a639db", "@reflect:lite"): ("4c3a95bd3e9149ba", reflection_model_gate),
    ("871b30ec40a639db", "@reflect:off"): ("4c3a95bd3e9149ba", reflection_off),
    ("48a869d61415829c", "@contact:off"): ("bffba40c991dabfd", area_lighting),
    ("b5e69936ea0d1a5f", "@outline:game"): ("6a052af358af7715", post_material_range),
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
    ("1d0189ca6055f8c3", "@contact:off"): ("474cee8ca8c3549d", partial(slim_contact, transform=split_contact, share_mask=True)),
    ("5199e5f62b777c76", "@post:fast"): ("e282a6953481f48b", directional_filter),
    ("4831dc58d11b7dd1", "@post:fast"): ("e996188c00d938d5", vector_motion_tile),
    ("4831dc58d11b7dd1", "@mblur:off"): ("e996188c00d938d5", motion_tile_off),
    ("68d5125a2c8f88ec", "@gbuffer:fast"): ("a7cb5c3fd318ecda", fold_decal_mask),
    ("d5574928b7b51cca", "@gbuffer:fast"): ("edf130dd741d28f5", fold_decal_mask),
    ("2bd5ae6ff3838830", "@gbuffer:fast"): ("edf130dd741d28f5", fold_decal_mask),
    ("d2d0c782127bae23", "@post:fast"): ("4931ea62c0ecf334", bounded_histogram),
    ("e8356af046e783c5", "@trans:fast"): ("5918464ed415bfaf", translucent_fog_words),
    ("205be0fef357a4b1", "@trans:fast"): ("971a64854bf81476", translucent_fog_words),
    ("b25df37e5a665e42", "@gbuffer:fast"): ("aebd4e3db5976b92", scheduled_native_material),
    ("55ef5c4ef74af2a4", "@gbuffer:fast"): ("b6bdf90cf9c140f5", scheduled_native_material),
    ("7a0b5249fb941780", "@gbuffer:fast"): ("e9c06a3279e08c2f", scheduled_native_material),
    ("0b0dcd934d3ee178", "@outline:game"): ("b7be2379afb9e107", material_filter),
    ("eae86558e1c629f7", "@mblur:off"): ("e73a6b6b29a783df", motion_off),
    ("b5e69936ea0d1a5f", "@outline:fast"): ("6a052af358af7715", outline_fast),
    ("0b0dcd934d3ee178", "@outline:fast"): ("b7be2379afb9e107", outline_fast),
    ("b5e69936ea0d1a5f", "@outline:off"): ("6a052af358af7715", outline_off),
    ("0b0dcd934d3ee178", "@outline:off"): ("b7be2379afb9e107", outline_off),
    ("50af35338eba5c55", "@post:fast"): ("d09fcbe782f8950f", distance_fade),
    ("a4cabea065d7c5c5", "@post:fast"): ("92517bb81c1d4ac5", distance_fade),
    ("d437298246d97973", "@post:fast"): ("fb81fb55aff30b68", depth_composite),
    ("f0783f8410f1ddc5", "@post:fast"): ("5f375914740ede05", radial_repeat),
    ("04d18ca5b34ea824", "@depth:fast"): (
        "f4c6b3f571d5c1f5", partial(skinned_depth, order=(1, 2, 0), early=True)),
    ("087a500add2e4e45", "@depth:fast"): (
        "658bec28ad88d230", partial(skinned_depth, order=(1, 0, 2))),
    ("0e0644806d861d7a", "@depth:fast"): (
        "d09b474da0b8e007", partial(skinned_depth, order=(1, 2, 0), early=True)),
    ("2fab5e8126d0266e", "@depth:fast"): ("c40b4648c96c9a15", skinned_depth),
    ("414c22eb9108d0ad", "@depth:fast"): ("4f51047607fce09b", skinned_depth),
    ("89fb681767244949", "@depth:fast"): ("42ff6c563816f555", skinned_depth),
    ("ac5eb5f839a75268", "@depth:fast"): ("e7527b9a7b7fc6be", skinned_depth),
    ("b8e79518b771cd8d", "@depth:fast"): (
        "0761ff51015f6bc3", partial(skinned_depth, order=(2, 0, 1), interleave=True)),
    ("c9f746e6c6823fcb", "@depth:fast"): (
        "44c996bb710dfe6a", partial(skinned_depth, order=(2, 1, 0))),
    ("def9c513f500197c", "@depth:fast"): (
        "89484722c3bfff7d", partial(skinned_depth, order=(1, 2, 0), interleave=True)),
    ("13188951002601bf", "@depth:fast"): ("0a66478e7b5e1e67", depth_rows),
    ("1a11967f25d84ff0", "@depth:fast"): ("08f5338a92e2df6f", depth_rows),
    ("3ec11d712bf4d87b", "@depth:fast"): ("e45eaa2d9a7d9161", depth_rows),
    ("3fbe61a66b7a0043", "@depth:fast"): (
        "87d5759d05735eb5", partial(depth_rows, skip=range(287, 291))),
    ("46402520253e1ae1", "@depth:fast"): ("90b72c42e05878c6", depth_rows),
    ("492080b5fc193184", "@depth:fast"): (
        "bf25a0d89a489721", partial(depth_rows, skip=range(183, 186))),
    ("5c32ea1af1a12130", "@depth:fast"): (
        "7c4bd95ea98920cf", partial(depth_rows, skip=range(242, 257))),
})

def volume_words(source):
    # Preserve both carries for dynamic material indices.
    return schedule_words(source, constant_only=True)


def glass_lights(p):
    """Read one index per light and reject unmatched channels before shading."""
    p.keep((1824, 1827), (1836, 1842))
    p.add(1, 'for (uint light = 0u; light < temp_418; ++light)', '{')
    p.add(0, p.lines[1853].replace('temp_417)).x', 'temp_417) + int(light)).x'))
    p.keep((1861, 1862, -1), (1879, 1880, -1), (1889, 1893, -1), (2416, 2417, -1), (2437, 2439, -1))
    p.keep((1881, 1889), (1893, 1903), (1933, 1937), (1938, 1945), 1946, (1948, 1953),
           1954, 1957, 1959, (1967, 1979))
    # Keep the original weighted sum (the first bit uses the shadow factor).
    # Only the unweighted 0/1 sums can be replaced by population counts.
    p.add(4, 'temp_546 = 1.0;')
    p.keep((1985, 1999))
    p.add(5, 'temp_546 = fma(float(bitCount(floatBitsToUint(temp_480) & 15u)), '
          'temp_558 + -1.0, 1.0) * float(bitCount(floatBitsToUint(temp_480) & 240u));')
    p.keep(2008, 2017, (2026, 2047), (2048, 2057), (2059, 2072), (2076, 2080), 2084, 2085, 2090)
    # Both paths start with the point-light distance and cosine. Only the
    # extended source and penumbra branches can change them.
    p.add(5, 'temp_610 = temp_576;', 'temp_613 = temp_596;')
    p.keep((2104, 2112), (2113, 2115, 1), 2119,
           (2121, 2122, 1), 2124, (2126, 2127, 1), 2136, (2138, 2139, 1), 2141, (2143, 2144, 1), 2146, 2147,
           (2148, 2165), (2166, 2171), (2172, 2190), (2192, 2197), (2198, 2233), (2235, 2240),
           (2241, 2248), (2250, 2255), (2256, 2260), (2263, 2278))
    p.add(0, fuse(p.lines, 2278, 2316), fuse(p.lines, 2316, 2369))
    p.keep((2369, 2378))
    # The low bit is independent of every flag carried from the prior light.
    p.add(5, 'temp_746 = (!temp_485 ? temp_597 : 1.0) * temp_705;')
    p.keep((2379, 2391), (2394, 2402), (2413, 2415))
    for dst, value in zip(range(428, 434), (770, 757, 758, 771, 756, 755)):
        p.add(3, statement('{} += {};', dst, value))
    p.add(2, '}')
    p.add(1, '}')


def glass_captures(p):
    """Keep spherical and box projections, early saturation and both sky modes."""
    p.keep((2495, 2506), (2524, 2531, -1))
    p.add(1, 'for (; uint(temp_827) < temp_809; ++temp_827)', '{')
    p.keep((2533, 2536, -1), (2545, 2549, -1), (2583, 2600, -1), (2613, 2622, -1), (2623, 2625, -1))
    for dst, value in zip(range(911, 915), ('temp_805', 'temp_806', 'temp_807', '0.0')):
        p.add(5, f'{temp(dst)} = {value};')
    p.add(4, '}', 'else')
    p.keep((2640, 2647, -1), (2648, 2683, -1), (2689, 2694, -1), (2701, 2713, -1), (2722, 2727, -1))
    p.add(3, 'temp_826 = temp_859;', 'temp_828 = intBitsToFloat(temp_900);')
    for dst in range(829, 833):
        p.add(3, statement('{} = {};', dst, dst + 40))
    p.add(2, '}')
    p.add(1, '}')
    for dst in range(873, 877):
        p.add(1, statement('{} = {};', dst, dst - 44))
    p.add(1, 'temp_877 = temp_828;', 'temp_878 = temp_826;')
    p.keep((2799, 2803), 2804, 2805, (2809, 2814), 2826, 2828, 2829)
    p.add(2, 'temp_1010 = temp_996;', 'temp_1018 = temp_1009;',
          'temp_1019 = 0.0;', 'temp_1020 = 0.0;', 'temp_1021 = 0.0;',
          'temp_1022 = temp_998;', 'temp_1023 = temp_999;')
    p.add(1, '}', 'else', '{')
    p.keep((2852, 2857), (2885, 2888))
    p.add(2, 'if (temp_1027)', '{')
    p.add(3, 'temp_1018 = temp_1009;', 'temp_1010 = temp_996;', 'temp_1022 = temp_998;',
          'temp_1023 = temp_999;', 'temp_1019 = temp_1040;', 'temp_1020 = temp_1041;', 'temp_1021 = temp_1042;')
    p.add(2, '}', 'else', '{')
    p.keep(2868)
    p.add(3, 'temp_1018 = fma(temp_1017, temp_991, temp_1009);')
    p.keep((2901, 2907), (2908, 2920, 1), 2907)
    p.add(1, '}')
    p.keep((2921, 2932))


def glass(source):
    """Schedule glass emission and indirect lighting outside the forward loops."""
    if len(source) != 3061 or "texelFetch" not in source[1853] or "samplerCubeArray" not in source[2706]:
        raise ValueError("Unexpected glass lighting layout")
    p = Patch(source)
    p.keep((1241, 1269), (1275, 1286), (1310, 1313), (1329, 1358))
    for channel in range(3):
        i = 3055 + channel
        line = source[i]
        start = line.index('max(0.0')
        emission = line[start:line.index(' + fma(', start)]
        p.add(1, f'precise float emission{channel} = {emission};')
        p.lines[i] = line.replace(emission, f'emission{channel}')
    p.keep((1488, 1496), (1497, 1502), (1504, 1510), (1511, 1515), (1532, 1545))
    p.keep(1424, 1434, 1435, 1436, (1438, 1439, 1), 1448, (1450, 1451, 1), 1457, 1458)
    p.add(1, 'else', '{', '    temp_174 = 1.0;', '}')
    p.keep(1459, 1515, 1527, (1545, 1550), (1555, 1578))
    p.add(0, fuse(source, 1578, 1611))
    p.keep((1611, 1699), (1702, 1712), (1725, 1768), (1774, 1781), (1787, 1792), (1798, 1801),
           (1802, 1806), (1819, 1823))
    glass_lights(p)
    p.keep((2478, 2484))
    # Evaluate native and volume SH one channel at a time before captures.
    p.keep(1293, 1358, 1359, 1368, 1369, (1370, 1377), (1378, 1392, 1))
    p.add(1, '}', 'else', '{')
    p.keep((1394, 1414), (1415, 1423), 1425, 1427, 1428, (1463, 1468), 1476, 1477,
           (1485, 1488), (1269, 1273))
    p.keep((1286, 1293), (1313, 1321), 1478, 1481, 1451, 1273, 1274, 1502)
    p.keep((1294, 1302), (1321, 1329), 1479, 1482, 1429, 1452, 1453, 1496, 1503)
    p.keep((1302, 1310), (1468, 1476), 1480, 1483, 1426, 1484, (1460, 1463), 1510)
    glass_captures(p)
    p.keep((2932, len(source)))
    return volume_words(p.finish())


def glass_variant(source):
    """Apply the glass loops to the three forward material permutations."""
    p = Patch(source)
    if len(source) == 2812:
        p.keep(1140, (1142, 1623))
        initial = (322, 320, 323, 339, 324, 321)
        accum = 721
        count, fetch, index, stride, flags, gate = 343, 1644, 1655, 1672, (1683, 1686), 2238
    elif len(source) == 3171:
        p.keep(1293, (1295, 1949))
        initial = (481, 482, 467, 465, 483, 466)
        accum = 843
        count, fetch, index, stride, flags, gate = 488, 1974, 1982, 1998, (2008, 2012), 2550
    elif len(source) == 2291:
        p.keep(942, (944, 1364))
        initial = (303, 291, 294, 292, 295, 293)
        accum = 610
        count, fetch, index, stride, flags, gate = 307, 1379, 1389, 1404, (1414, 1416), 1859
    else:
        raise ValueError("Unexpected glass material layout")

    # As in glass_lights, gate all six contributions on the channel mask.
    for dst, value in enumerate(initial, accum):
        p.add(1, statement('{} = {};', dst, value))
    p.add(1, f'for (uint light = 0u; light < {temp(count)}; ++light)', '{')
    p.add(0, source[fetch].replace(')).x);', ') + int(light)).x);'))
    p.keep((index, index + 1, -1), (stride, stride + 1, -1), (*flags, -1), (gate, gate + 2, -1))
    if accum == 721:
        p.keep((1674, 1683), (1686, 1697), (1729, 1733), (1734, 1741), 1742, (1744, 1749),
               1750, 1753, 1755, (1762, 1774))
        p.add(4, 'temp_469 = 1.0;')
        p.keep((1780, 1787), (1790, 1793))
        p.add(5, 'temp_469 = fma(float(bitCount(floatBitsToUint(temp_402) & 15u)), '
              'temp_480 + -1.0, 1.0) * float(bitCount(floatBitsToUint(temp_402) & 240u));')
        p.keep(1803, 1812, (1821, 1879), (1880, 1932), (1933, 1944), (1946, 1971), (1972, 1977),
               (1978, 1992), 1993, (1995, 2033), (2035, 2046), (2048, 2051), (2053, 2067))
        p.add(0, fuse(source, 2067, 2106), fuse(source, 2106, 2160))
        p.keep((2160, 2163), 2164, (2166, 2170), (2171, 2173), 2174, 2175)
        p.add(5, 'temp_669 = (!temp_408 ? temp_517 : 1.0) * temp_622;')
        p.keep((2177, 2189), 2190, (2195, 2199))
        contributions = (464, 463, 465, 466, 462, 461)
    elif accum == 843:
        p.keep((2000, 2008), (2012, 2020), 2021, 2022, (2051, 2055), (2056, 2063),
               2064, (2066, 2071), 2072, 2075, 2077, (2085, 2097))
        p.add(4, 'temp_612 = 1.0;')
        p.keep(2103, 2104, 2111)
        p.add(5, 'temp_612 = fma(float(bitCount(floatBitsToUint(temp_547) & 15u)), '
              'fma(temp_619, temp_480, -1.0), 1.0) * float(bitCount(floatBitsToUint(temp_547) & 240u));')
        p.keep(2125, 2133, (2147, 2227), (2228, 2230))
        p.add(0, source[2230].replace('temp_633;', 'temp_677 * 4.0;'))
        p.keep((2231, 2234), (2235, 2267), 2268, (2270, 2291), (2292, 2297), (2298, 2316), (2317, 2320),
               (2321, 2335), (2336, 2358), (2359, 2363), (2364, 2372), (2373, 2377),
               (2378, 2384), (2386, 2395), (2396, 2401))
        p.add(0, fuse(source, 2401, 2436), fuse(source, 2436, 2490))
        p.keep((2490, 2498))
        p.add(5, 'temp_811 = (!temp_552 ? temp_661 : 1.0) * temp_771;')
        p.keep((2499, 2509), 2510, (2512, 2515))
        contributions = (605, 'intBitsToFloat(temp_607)', 609, 606, 604, 'intBitsToFloat(temp_608)')
    else:
        p.keep((1406, 1414), (1416, 1426), 1428, (1448, 1480))
        p.add(4, 'temp_402 = 1.0;')
        p.keep((1486, 1494), 1497)
        p.add(5, 'temp_402 = fma(float(bitCount(floatBitsToUint(temp_355) & 15u)), '
              'fma(temp_175, temp_412, fma(temp_145, temp_408, fma(temp_407, temp_302, '
              'temp_174 * temp_406))) + -1.0, 1.0) * float(bitCount(floatBitsToUint(temp_355) & 240u));')
        p.keep(1505, 1512, (1519, 1649), (1650, 1719))
        p.add(0, fuse(source, 1719, 1765), fuse(source, 1765, 1808))
        p.keep((1808, 1815), 1816, 1817)
        p.add(5, 'temp_575 = (!temp_360 ? temp_443 : 1.0) * temp_530;')
        p.keep((1820, 1833), 1834, 1835)
        contributions = (398, 396, 395, 399, 397, 394)
    for dst, value in enumerate(contributions, accum):
        p.add(3, f'{temp(dst)} += {temp(value) if isinstance(value, int) else value};')
    p.add(2, '}')
    p.add(1, '}')

    # Preserve the per-material capture weights, early exit and sky modes.
    if accum == 721:
        p.keep((2303, 2313), (2331, 2336, -1))
        p.add(1, 'for (; uint(temp_755) < temp_737; ++temp_755)', '{')
        p.keep((2338, 2340, -1), (2352, 2355, -1), (2384, 2402, -1), (2405, 2414, -1),
               (2416, 2427, -1), (2428, 2438, -1), (2439, 2443, -1), (2444, 2484, -1),
               (2494, 2499, -1), (2510, 2522, -1), (2534, 2537, -1))
        p.add(3, 'temp_754 = temp_784;', 'temp_756 = temp_795;', 'temp_757 = temp_796;', 'temp_758 = temp_797;')
        p.add(2, '}')
        p.add(1, '}', 'temp_914 = temp_758;', 'temp_915 = temp_756;', 'temp_916 = temp_757;', 'temp_917 = temp_754;')
        p.keep((2604, 2610), (2614, 2618))
        p.add(1, 'if (!temp_921)', '{', '    temp_939 = 0.0;', '    temp_940 = 0.0;',
              '    temp_941 = 0.0;', '    temp_942 = temp_922;', '}', 'else', '{')
        p.keep((2635, len(source)))
    elif accum == 843:
        p.keep((2606, 2615), (2633, 2640, -1))
        p.add(1, 'for (; uint(temp_885) < temp_867; ++temp_885)', '{')
        p.keep((2642, 2644, -1), (2645, 2646, -1), (2656, 2660, -1), (2695, 2715, -1),
               (2718, 2734, -1), (2736, 2760, -1), (2761, 2800, -1), (2808, 2813, -1),
               (2822, 2835, -1), (2846, 2851, -1))
        p.add(3, 'temp_884 = temp_919;', 'temp_886 = intBitsToFloat(temp_960);')
        for dst in range(887, 891):
            p.add(3, statement('{} = {};', dst, dst + 43))
        p.add(2, '}')
        p.add(1, '}', 'temp_1055 = temp_888;', 'temp_1056 = temp_889;', 'temp_1057 = temp_890;',
              'temp_1058 = temp_887;', 'temp_1059 = temp_886;', 'temp_1060 = temp_884;')
        p.keep((2932, 2938), 2944, 2945)
        p.add(1, 'if (!temp_1067)', '{', '    temp_1085 = temp_1070;', '    temp_1086 = 0.0;',
              '    temp_1087 = 0.0;', '    temp_1088 = 0.0;', '    temp_1089 = temp_1065;',
              '    temp_1090 = temp_1066;', '}', 'else', '{')
        p.keep((2969, len(source)))
    else:
        p.keep((1914, 1922), (1927, 1934, -1))
        p.add(1, 'for (; uint(temp_628) < temp_623; ++temp_628)', '{')
        p.keep((1936, 1939, -1), (1946, 1950, -1), (1972, 2007, -1), (2008, 2032, -1),
               (2033, 2070, -1), (2076, 2081, -1), (2088, 2097, -1), (2104, 2109, -1))
        p.add(3, 'temp_627 = temp_654;', 'temp_629 = temp_687;')
        for dst in range(630, 634):
            p.add(3, statement('{} = {};', dst, dst + 32))
        p.add(2, '}')
        p.add(1, '}', 'temp_766 = temp_632;', 'temp_767 = temp_630;', 'temp_768 = temp_631;', 'temp_769 = temp_633;')
        p.keep((2161, len(source)))
    return volume_words(p.finish())


def volume_filter(source):
    """Schedule each eight-tap volume average in the original addition order."""
    steps = []
    for i in range(2):
        start = len(source) - 10 + 4 * i
        taps = re.findall(r'temp_\d+', source[start])
        if len(taps) != 8:
            raise ValueError('Expected eight volume taps')
        for j, c in enumerate('xyzw'):
            terms = ' + '.join(f'{tap}.{c}' for tap in taps)
            if source[start + j] != f'    out_attr{i}.{c} = ({terms}) * 0.125;':
                raise ValueError('Unexpected volume filter weights')
        steps.append(f'    precise vec4 box{i} = {taps[0]};')
        steps.extend(f'    box{i} += {tap};' for tap in taps[1:])
        steps.append(f'    out_attr{i} = box{i} * 0.125;')
    return scheduled(source, steps, -10)


def material_pairs(source):
    """Delay coefficient pairs until the single expression shading their channel."""
    lines = fold_decal_mask(source)
    pairs = {}
    for i, line in enumerate(lines):
        if not (line.startswith('    temp_') and 'textureLod(sampler3D' in line and line.endswith('.xyzw;')):
            continue
        symbol = re.compile(rf'\b{line.split()[0]}\b')
        uses = [j for j in range(i + 1, len(lines)) if symbol.search(lines[j])]
        if len(uses) != 1 or not lines[uses[0]].startswith('    temp_'):
            continue
        j = uses[0]
        deps = set(re.findall(TEMP, line.split(' = ')[1]))
        for other in lines[i + 1:j]:
            m = re.match(r'\s*temp_(\d+) = ', other)
            if m and m[1] in deps:
                raise ValueError('Volume sample input changed')
        pairs.setdefault(j, []).append(i)
    moved = {j: pair for j, pair in pairs.items() if len(pair) == 2}
    if not moved:
        raise ValueError('Missing coefficient pairs')
    skip = {i for pair in moved.values() for i in pair}
    result = []
    for j, line in enumerate(lines):
        if j not in skip:
            result.extend(lines[i] for i in moved.get(j, ()))
            result.append(line)
    return result


def early_material(source):
    """Finish RGB before decals so the intermediate material terms can expire."""
    lines = fold_decal_mask(source)
    if len(source) == 1026 and 'temp_341 = fma(' in source[975]:
        start, rgb = 637, (975, 976, 977)
    elif len(source) == 1135 and 'temp_390 = fma(' in source[1085]:
        start, rgb = 748, (1085, 1087, 1088)
    elif len(source) == 1200 and 'temp_417 = fma(' in source[1153]:
        start, rgb = 827, (1153, 1154, 1155)
    elif len(source) == 1216 and 'temp_413 = fma(' in source[1166]:
        start, rgb = 820, (1166, 1167, 1168)
    elif 'temp_394 = fma(' in source[1096]:
        start, rgb = 699, (1096, 1100, 1101)
    elif 'temp_405 = fma(' in source[1157]:
        start, rgb = 800, (1157, 1158, 1159)
    else:
        raise ValueError('Unexpected material layout')
    return lines[:start] + [lines[i] for i in rgb] + [
        lines[i] for i in range(start, len(lines)) if i not in rgb]


def late_fog(source):
    """Keep depth alpha intact and sample the two fog volumes at the RGB blend."""
    lines = source.copy()
    start = {511: 450, 507: 446}[len(source)]
    if not all('textureLod(sampler3D' in line for line in lines[start:start + 2]):
        raise ValueError('Unexpected fog samples')
    lines[start:-6] = source[start + 5:-6] + source[start:start + 5]
    if start == 450:
        lines[374:396] = fuse(source, 374, 396)
    return lines


def atmosphere(source):
    """Skip the ordinary lookup pair where the horizon path overwrites all channels."""
    # Both paths use the same horizontal lookup coordinates. The second
    # blend still needs the ordinary pair when the horizon test is disabled.
    ordinary = ['    ' + line for line in source[816:826]]
    ordinary += ['                        if (!temp_36)', *source[879:897]]
    lines = source.copy()
    lines[816:897] = [source[828][4:], source[829][4:],
                      '                    if (temp_36 && !temp_234)', '                    {',
                      *(line[4:] for line in source[832:875]), '                    }',
                      '                    else', '                    {', *ordinary, '                    }']
    return lines


def capture_gate(source):
    """Move the model 0/7 black result ahead of the remaining G-buffer reads."""
    gate = next(i for i, line in enumerate(source) if '>= 7)))' in line)
    model = re.search(r'temp_\d+', source[gate])[0]
    read = next(i for i, line in enumerate(source) if line.startswith(f'    {model} = '))
    sample = re.search(r'(temp_\d+)\.w', source[read])[1]
    start = next(i for i, line in enumerate(source) if line.startswith(f'    {sample} = ')) + 1
    end = len(source) - 11
    result = source[:start] + [source[read]]
    result.extend(line[8:] for line in source[gate + 6:gate + 9])
    result.extend([f'    if ({model} != 0 && {model} != 7)', '    {'])
    result.extend('    ' + line for line in source[start:read] + source[read + 1:gate])
    result.extend(line[4:] for line in source[gate + 32:end])
    return result + source[end + 1:]


def capture_black(source):
    # Additive specular-only pass, matching reflection_off.
    return source[:source.index('void main()') + 2] + ['    out_attr0 = vec4(0.0);', '}']


def deferred_channels(source):
    """Reject unlit or channel-masked pixels before the other G-buffer reads."""
    early = (2233, 2236, 2240, 2242, 2249, 2350)
    result = source[:2218] + [source[i] for i in early]
    result.extend(['    if (!temp_98)', '    {', '        out_attr0 = vec4(0.0) * fp_c3.data[135].y;',
                   '        return;', '    }'])
    result.extend(source[i] for i in range(2218, 2353) if i not in early)
    # The second sample's zw is already present in the first sample's xzw.
    body = source[2370:5590]
    body[4] = '        temp_113 = temp_111.yz;'
    return result + [line[4:] for line in body] + source[5591:]


def blur(source):
    """Accumulate RGBA taps inside out, keeping every weight, FMA and final add."""
    outputs = source[-6:-2]
    prefix = re.compile(r'    out_attr0\.([xyzw]) = (.*);')
    rgba = [prefix.fullmatch(line)[2] for line in outputs]
    expr = rgba[0]
    if [expr.replace('.x', '.' + c) for c in 'xyzw'] != rgba:
        raise ValueError('Asymmetric filter')
    fma = re.compile(r'fma\((temp_\d+\.x(?: \* temp_\d+)?), (fp_c3\.data\[\d+\]\.x), ')
    layers = []
    while m := fma.match(expr):
        layers.append(m.groups())
        expr = expr[m.end():]
    if not layers:
        raise ValueError('Missing filter chain')
    base, tail = expr.split(')' * len(layers), 1)
    steps = ['    precise vec4 filtered = ' + base.replace('.x', '') + ';']
    for tap, weight in reversed(layers):
        steps.append(f'    filtered = fma({tap}, {weight}, filtered);'.replace('.x', ''))
    steps.append('    out_attr0 = filtered' + tail.replace('.x', '') + ';')
    return scheduled(source, steps, -6)


def scheduled(source, steps, end):
    """Emit each straight-line definition just before its first consumer."""
    first = next(i for i, line in enumerate(source) if line.startswith('    temp_') and ' = ' in line)
    out = source[:first]
    deps = {}
    for line in source[first:end]:
        m = re.fullmatch(r'    (temp_\d+) = .*;', line)
        if not m or m[1] in deps:
            raise ValueError('Expected straight-line filter')
        deps[m[1]] = line

    def emit(line):
        for name in re.findall(r'\btemp_\d+\b', line):
            if name in deps:
                emit(deps.pop(name))
        out.append(line)

    for step in steps:
        emit(step)
    if deps:
        raise ValueError('Unreferenced instructions')
    return out + source[-2:]


def directional(source):
    """Schedule the directional RGB taps before the original color correction."""
    expr = source[136].split(' = ')[1]
    layers = []
    while m := re.match(r'fma\((temp_\d+)\.x, (fp_c3\.data\[2\]\.[xyz]), ', expr):
        layers.append(m.groups())
        expr = expr[m.end():]
    steps = ['    precise vec3 filtered = temp_16.xyz * fp_c3.data[2].y;']
    for tap, weight in reversed(layers):
        steps.append(f'    filtered = fma({tap}.xyz, vec3({weight}), filtered);')
    steps += [f'    temp_{i} = filtered.{c} * fp_c3.data[3].w;' for i,c in enumerate('xyz', 45)]
    return scheduled(source, steps + source[139:-2], 136)


# Courtyard and shop translations.
RULES.update({
    ("51845d1bc2756cb8", "@reflect:fast"): ("a58c08a8b64c3b19", capture_gate),
    ("0112ef56e4663633", "@gbuffer:fast"): ("5631821c95607cb2", scheduled_native_material),
    ("04601de810c16a37", "@gbuffer:fast"): ("f80af8b895c9ac4c", volume_words),
    ("0a4cd903b45ffb1d", "@gbuffer:fast"): ("eaf15599ebc739d0", scheduled_native_material),
    ("0be7d145c2a4953a", "@gbuffer:fast"): ("6e8921a483ac53b9", scheduled_native_material),
    ("1236faf3edd87263", "@gbuffer:fast"): ("e74daae6b993fe20", scheduled_native_material),
    ("2084f5be39893a33", "@gbuffer:fast"): ("6ea6c4fda9929b82", scheduled_native_material),
    ("234097309e832ed2", "@gbuffer:fast"): ("5809d5f670660586", scheduled_native_material),
    ("24c103b68c94cdaf", "@gbuffer:fast"): ("6ea6c4fda9929b82", scheduled_native_material),
    ("3422e9f07abcfcc8", "@gbuffer:fast"): ("5c056723b98ec3f2", scheduled_native_material),
    ("3456264209c062e1", "@gbuffer:fast"): ("b1bc678ba0d60123", scheduled_native_material),
    ("3869c42e6d9aee77", "@gbuffer:fast"): ("d0888965384e1314", scheduled_native_material),
    ("4a621c5c71959610", "@gbuffer:fast"): ("5b2c3cef53a0096b", scheduled_native_material),
    ("4cbf40c1f82e6070", "@gbuffer:fast"): ("2b700cccf21f05b7", scheduled_native_material),
    ("4db3feae94591c08", "@gbuffer:fast"): ("270469ee0f9c4b63", scheduled_native_material),
    ("4de5d2a94ac829b4", "@gbuffer:fast"): ("ebacf54597c1b027", scheduled_native_material),
    ("52cc6c1004e2ff8f", "@gbuffer:fast"): ("09cec090741bd529", scheduled_native_material),
    ("534eb934cc58816c", "@gbuffer:fast"): ("75ebb7cf347ce1a1", scheduled_native_material),
    ("53676107f932f7ed", "@gbuffer:fast"): ("0068feda7ee0810e", scheduled_native_material),
    ("549392f38d1d24d1", "@gbuffer:fast"): ("38e3dd9e42619ac9", scheduled_native_material),
    ("7dbfdad3cecb9cdc", "@gbuffer:fast"): ("ce60aed293b0588f", scheduled_native_material),
    ("7f3e60b41b1c72e4", "@gbuffer:fast"): ("139553936ac09b7e", scheduled_native_material),
    ("816e693a981fd05a", "@gbuffer:fast"): ("113541a69d6bbac8", scheduled_native_material),
    ("873c0e53b40af931", "@gbuffer:fast"): ("84122fc37cbfa240", scheduled_native_material),
    ("990267a0e9ddfb5f", "@gbuffer:fast"): ("5ac820a669733a7c", volume_words),
    ("9a93f7088d6df6a9", "@gbuffer:fast"): ("cd7839cd100d96c1", scheduled_native_material),
    ("9f7995f7c531383e", "@gbuffer:fast"): ("3d3af0aeb4a45623", scheduled_native_material),
    ("a8fe8432606fe30d", "@gbuffer:fast"): ("708ec9a1ff9cbcb4", scheduled_native_material),
    ("b35b5fcf7e3aed5d", "@gbuffer:fast"): ("2ced6edd9f13e7d2", scheduled_native_material),
    ("b57b507dd6dd90da", "@gbuffer:fast"): ("fb681c7db85dba09", scheduled_native_material),
    ("bff42450c4993fd7", "@gbuffer:fast"): ("ae7433d9e18eb777", scheduled_native_material),
    ("c7eebc6a634cf3d3", "@gbuffer:fast"): ("afc3733ada9c88cb", scheduled_native_material),
    ("cd2fe65f9a93d8c5", "@gbuffer:fast"): ("e5a69d048f50cd35", scheduled_native_material),
    ("e18717a7fe48ec07", "@gbuffer:fast"): ("cebc1cf15f63f267", scheduled_native_material),
    ("e538a546a2a786bd", "@gbuffer:fast"): ("c560b4f7b45bf7cc", scheduled_native_material),
    ("ed46e0c1febb8875", "@gbuffer:fast"): ("514664facaaf13fb", scheduled_native_material),
    ("ef0898b282bce4d5", "@gbuffer:fast"): ("54b0c360a200f124", scheduled_native_material),
    ("f766e9cc59bea8c4", "@gbuffer:fast"): ("802c4995a3cfb6fd", scheduled_native_material),
    ("51845d1bc2756cb8", "@reflect:off"): ("a58c08a8b64c3b19", capture_black),
    ("001c80bbb424da65", "@post:fast"): ("a377af04e403e758", blur),
    ("0194d904a1afa3e2", "@post:fast"): ("0fd9810345e8dbeb", blur),
    ("08cef50e5b7d101d", "@post:fast"): ("29ea4db9691d8c57", blur),
    ("09528d7feb67469c", "@post:fast"): ("66a4af529794d860", blur),
    ("0a026fab6ac828ed", "@post:fast"): ("7de7261d9ceea6b2", blur),
    ("0ad331a92dc7c2b0", "@post:fast"): ("d04b9b20e8c40963", blur),
    ("131777e33e04fc31", "@post:fast"): ("9824cb4210236e2a", blur),
    ("18a0e9bbcf362039", "@post:fast"): ("c15c0d03ecd37c40", blur),
    ("1e1e9ecd75c42b54", "@post:fast"): ("0dc8e99b4a4ddf7e", blur),
    ("1e2034d1dd4db7d9", "@post:fast"): ("900ed915c4094834", blur),
    ("25f682e4061d1bba", "@post:fast"): ("8e73c6e55b43c079", blur),
    ("2b1c08e5be984492", "@post:fast"): ("0e87e210c1ef0e94", blur),
    ("2cc8da98d353bec6", "@post:fast"): ("53d41846dff5b634", blur),
    ("3aeafd840cab238b", "@post:fast"): ("66656149bf2d7fef", directional),
    ("43b6b20d1e440d8f", "@post:fast"): ("3b0a06761892c628", blur),
    ("446cffeaaff3dbfe", "@post:fast"): ("fbca93d56cacdfd7", blur),
    ("460b5a28d08126d4", "@post:fast"): ("fb93f64cfc553c02", blur),
    ("48b45d483f4ab663", "@post:fast"): ("6f4b27d0aa2ab67f", blur),
    ("4c949f399b11fe65", "@post:fast"): ("54c88e9466483997", blur),
    ("4f41a2dcb8e76694", "@post:fast"): ("66fbee46695521cd", blur),
    ("524bd2f4244af964", "@post:fast"): ("9d8849dea1ec0150", blur),
    ("5271050320cf37ec", "@post:fast"): ("8055c340b51659ce", blur),
    ("556fe7b4535ca44d", "@post:fast"): ("e4b89e6dabba17f6", blur),
    ("5ae8ceac056da6de", "@post:fast"): ("38c34b2630d854c8", blur),
    ("5c67716107127a60", "@post:fast"): ("d73f7dfc822bf0db", blur),
    ("60d092b5c69d3423", "@post:fast"): ("5d4029f95f6692b2", blur),
    ("6156911753f2af22", "@post:fast"): ("d418d350540c9ba2", blur),
    ("641945e548b79061", "@post:fast"): ("1659dd0f052c2f8e", blur),
    ("64fe1aac2aa183d8", "@post:fast"): ("3e0bf6053cae3870", blur),
    ("672fe5c73544150f", "@post:fast"): ("9dd3d02bfadea2ae", blur),
    ("6c5a0a7b3fc61b7b", "@post:fast"): ("e34eb82e3cb477eb", blur),
    ("6dcfddc5c963c29a", "@post:fast"): ("697650f4b447f401", blur),
    ("6ec5a7c968da49fb", "@post:fast"): ("ce3bef246a90d41a", blur),
    ("6edf727835124dd7", "@post:fast"): ("0fcba2473e19131f", blur),
    ("6fa1cf9f2c9c0c7d", "@post:fast"): ("befa8649d8f5bc02", blur),
    ("7253bdb6e96f2878", "@post:fast"): ("cf7888bf84c95897", blur),
    ("7400fed6e7923c3d", "@post:fast"): ("917b3592f8b7b315", blur),
    ("77a61849e58c08e8", "@post:fast"): ("ed6b76c3cc8e8eb4", blur),
    ("782c0dcc3f28ac22", "@post:fast"): ("742dd35cf636b8b1", area_lighting),
    ("801321c8c4e32e55", "@post:fast"): ("1589b59622262de9", blur),
    ("80b91293afaa7752", "@post:fast"): ("4fa22c8fc23f1cf6", blur),
    ("833d483bb52ed434", "@post:fast"): ("dafa672aed2d30fa", blur),
    ("83faef83343e1f90", "@post:fast"): ("91f8c1548ac4f924", blur),
    ("879f39da601b98d0", "@post:fast"): ("d96b1451361e830e", blur),
    ("8c91b2aaeace81dc", "@post:fast"): ("2fb7ad6ae0f8d65d", blur),
    ("9a89c472378aba59", "@post:fast"): ("eaed661c7418c460", blur),
    ("9a940541c272e638", "@post:fast"): ("0b0e40ad74d7de70", blur),
    ("a015e3452ef0a0cf", "@post:fast"): ("0d800de8488bf821", blur),
    ("a0a4c5bfd457c05d", "@post:fast"): ("e4342afa5a728e64", blur),
    ("a5b90d063b678c4a", "@post:fast"): ("ed72368dadc2866f", blur),
    ("abb5e189e4629194", "@post:fast"): ("8ac8b117e3b40bd9", blur),
    ("b13fdfa25babffc4", "@post:fast"): ("99805b5a46c3a51c", blur),
    ("b444af9c041dc5d2", "@post:fast"): ("b8949bd86e0298a6", blur),
    ("b68fbfdaeb0694f3", "@post:fast"): ("e1384d7fbbab8b71", blur),
    ("bbca50be34410e03", "@post:fast"): ("56799dd331ac9202", blur),
    ("c16396999cf604bb", "@post:fast"): ("a412fe833480a3fa", blur),
    ("c1681453f2fdbf10", "@post:fast"): ("ba0e355790139377", blur),
    ("cc2af7255e267bfb", "@post:fast"): ("670840d3ee07bcb8", blur),
    ("cccfadaaa9f123d9", "@post:fast"): ("5dcf39f91c13a019", blur),
    ("cd6b94f927749dd2", "@post:fast"): ("338568c303d47edf", blur),
    ("cfcc9446083f5c3d", "@post:fast"): ("06238767bc091790", blur),
    ("dcdcbee723bf5247", "@post:fast"): ("4d6420dc1b2280fc", blur),
    ("dff465779cc43dfc", "@post:fast"): ("36a697c8c742eb23", blur),
    ("e6b01bd59e54f908", "@post:fast"): ("9ce209554b6cfd33", blur),
    ("ee496160dd7803fe", "@post:fast"): ("4497fe30151d3bd3", blur),
    ("f14293536cb73bb0", "@post:fast"): ("d8fa1887c65887d8", blur),
    ("f9e0a48f71944eef", "@post:fast"): ("eaa27b4cb6263a64", blur),
    ("fb7ff3d12b41b3c6", "@post:fast"): ("2819e8052ea66a34", blur),
    ("fc8c00360d929696", "@post:fast"): ("272467ef4281e35e", blur),
    ("29dada4b9f8ce710", "@reflect:lite"): ("1e6088355bedc032", capture_gate),
    ("51845d1bc2756cb8", "@reflect:lite"): ("a58c08a8b64c3b19", capture_gate),
    ("61732109d7321d6c", "@reflect:lite"): ("bac97da75bb2b5a3", capture_gate),
    ("c13d5951f22f715f", "@reflect:lite"): ("b7ed62add6b579d4", capture_gate),
    ("ff3f1ee92fbc6a1e", "@reflect:lite"): ("0b705bb4dbfd9546", capture_gate),
    ("3077d7df64e82610", "@trans:fast"): ("6fddd47121c9e87f", volume_words),
    ("31a73b7b6dacc129", "@trans:fast"): ("be44b9f108ca4df2", volume_words),
    ("359b8aa3691f3a83", "@trans:fast"): ("fb6a740d0acc79eb", volume_words),
    ("41422d07abb2dd07", "@trans:fast"): ("bc5d4830cf7adc05", volume_words),
    ("5bcd943faca0e97f", "@trans:fast"): ("7340afe913178f19", volume_words),
    ("5bdfe80381dd4465", "@trans:fast"): ("f1be92da553d90b7", volume_words),
    ("6a1c43b9ff2af8a6", "@trans:fast"): ("4b0202e66ea6b765", volume_words),
    ("6a8aecbb2c82ca19", "@trans:fast"): ("55a001130ebd162a", volume_words),
    ("720ef31e60f2f5f3", "@trans:fast"): ("30bfc60c235408a8", volume_words),
    ("984053fc9b3fcd64", "@trans:fast"): ("79ebdef2980219ae", volume_words),
    ("a27d609b881ce6b2", "@trans:fast"): ("0912d55f6e016cf2", volume_words),
    ("a2b3dc84f84edd7b", "@trans:fast"): ("bf38875e4cfee498", volume_words),
    ("b9efdcbb9b9c44cc", "@trans:fast"): ("58a614b2bde41a42", volume_words),
    ("d96ca85cc00ed5de", "@trans:fast"): ("f1be92da553d90b7", volume_words),
    ("dcdf0afb7fd9dd7f", "@trans:fast"): ("7cdb030fcaca32db", volume_words),
    ("e65359ad6b9dac6c", "@trans:fast"): ("f562a8da99228191", volume_words),
    ("f488a7da3a204fe4", "@trans:fast"): ("b58a1da7c4aee97a", volume_words),
    # Velvet Room
    ("551a0c92696cc342", "@trans:fast"): ("163e6d7666548d57", glass),
    ("89d538452b72937f", "@trans:fast"): ("81ed113a653c86dc", glass_variant),
    ("19c2ae1ed646a3e1", "@trans:fast"): ("e2ba30fcc0e915a6", glass_variant),
    ("af04c09b5a0b8392", "@trans:fast"): ("88bab18fd1b3fca2", glass_variant),
    ("151b2dab18660b87", "@post:fast"): ("39d9b27419ab6c4f", blur),
    ("1fa7c190e5023523", "@post:fast"): ("859c04300da3c1dd", blur),
    ("2b5f9a48df080c56", "@post:fast"): ("ae36be80e1aa2ca8", blur),
    ("3598897e078dd9af", "@post:fast"): ("7f4ec02b2d014926", blur),
    ("3a930a9f34aa3bb8", "@post:fast"): ("5d35663586c0010a", blur),
    ("3b46152ee0365967", "@post:fast"): ("a12d7926b74cd80c", blur),
    ("968a3649da80985e", "@post:fast"): ("316f21836ac570ba", blur),
    ("9a5b52fbf31ac916", "@post:fast"): ("ee54d5358c31608d", blur),
    ("a1e3fa4ae983946c", "@post:fast"): ("0b195e528efb1b43", blur),
    ("b3cb887eef2035fb", "@post:fast"): ("46b012e88e13e309", blur),
    ("d3f6a4f886720623", "@post:fast"): ("e62ecc1a98b6beba", blur),
    ("e4ea746c6bcd8b69", "@post:fast"): ("54b8472aa7682aef", blur),
    ("f84143a42870a402", "@post:fast"): ("3db53b85223bc2a9", blur),
    ("14d7f87bd6b66993", "@trans:fast"): ("61f09e65c8a5cbaf", late_fog),
    ("22126044eb1b6ad7", "@trans:fast"): ("c88d99bd77f3b488", atmosphere),
    ("29f8ad4a379ae1b5", "@trans:fast"): ("12fb4ec66aba164c", late_fog),
    ("629aba11c58a79dd", "@trans:fast"): ("de1dbe4005aae27d", volume_words),
    ("7d5ea0a974bc3963", "@trans:fast"): ("79de7f2d5b1d8e3e", volume_words),
    ("cc458dc4b73c9e44", "@trans:fast"): ("58c1531b4b28b7a5", volume_words),
    ("5bb780ec88fa5b9a", "@post:fast"): ("38a1cb2c404148ae", volume_filter),
    ("0eab803d1b21f440", "@gbuffer:fast"): ("fff7931b0a60f9bc", material_pairs),
    ("16cc1d1013bee6cc", "@gbuffer:fast"): ("eabdad346e1c174b", fold_decal_mask),
    ("1aea911fdd4b2ed4", "@gbuffer:fast"): ("a43d3bc3fd656264", material_pairs),
    ("1c6aa856f99a3702", "@gbuffer:fast"): ("e7ffe1cef39cd2df", fold_decal_mask),
    ("1ecdeb18b0cd7218", "@gbuffer:fast"): ("14b0555a7be35543", material_pairs),
    ("2140cfe428c5a1e2", "@gbuffer:fast"): ("a9620cac9fc2c9af", material_pairs),
    ("332f1fcde8fc5e7f", "@gbuffer:fast"): ("53dc72d75786809b", material_pairs),
    ("3465afbee3932101", "@gbuffer:fast"): ("ca6fe29fcb3dba8f", material_pairs),
    ("34d3a80324f91aad", "@gbuffer:fast"): ("a275009a9152b12e", material_pairs),
    ("37ae39a92967a8d3", "@gbuffer:fast"): ("8d1356a440291059", material_pairs),
    ("53fdb9a3c67eb5e8", "@gbuffer:fast"): ("64da32d586e4d2bd", material_pairs),
    ("55ef463c563d5c8b", "@gbuffer:fast"): ("0502c41e9a9141e3", fold_decal_mask),
    ("58ff4356efe46026", "@gbuffer:fast"): ("9e57541bdc937dff", fold_decal_mask),
    ("68bfd047ab32de18", "@gbuffer:fast"): ("78ec2a8935bc7285", material_pairs),
    ("83c449fec552a1e8", "@gbuffer:fast"): ("ae2c24bab0f50bcb", early_material),
    ("8557ec757c84ef65", "@gbuffer:fast"): ("877dfc474e363bd7", material_pairs),
    ("976276d38af79f48", "@gbuffer:fast"): ("6f304e70e3cee27f", material_pairs),
    ("9d6e3c3527fd1cd9", "@gbuffer:fast"): ("291d2e4a66b99527", fold_decal_mask),
    ("bb42fe093f3ab66f", "@gbuffer:fast"): ("1a1383dcfd37db02", fold_decal_mask),
    ("bf947e38cb9ad735", "@gbuffer:fast"): ("bfaeac1658d65380", fold_decal_mask),
    ("bfbad311d7ba6359", "@gbuffer:fast"): ("00cea4478df69c4a", material_pairs),
    ("c099ba5dd3d11b2f", "@gbuffer:fast"): ("7a9effc7c0df0f9e", material_pairs),
    ("c5137471bb9fa4ce", "@gbuffer:fast"): ("3f5e33321632148d", material_pairs),
    ("caba87c25fac59d3", "@gbuffer:fast"): ("67f8bcdb29ccb732", material_pairs),
    ("d35b0cd30e1cbed5", "@gbuffer:fast"): ("c568423d4e3d4869", material_pairs),
    ("d8fe216d87c5a906", "@gbuffer:fast"): ("a43add2e1762d997", material_pairs),
    ("d9b06dd426c5d018", "@gbuffer:fast"): ("821a984ad7f5ad41", fold_decal_mask),
    ("e0792f17c551396c", "@gbuffer:fast"): ("1512ef6b14b8dbab", early_material),
    ("eabc7cac069166d7", "@gbuffer:fast"): ("9131bac7140febfa", fold_decal_mask),
})

def deferred_mask(source):
    """Run the model/channel test with just its own G-buffer inputs."""
    lines = source.copy()
    gate = next(i for i, line in enumerate(lines) if re.match(r'    temp_\d+ = temp_\d+ != 0[ ;]', line))
    flag = lines[gate].split()[0]
    reject = lines.index(f'    if (!{flag})')
    shade = lines.index(f'    if (!(!{flag}))')
    if shade != reject + 15 or lines[-11] != '    }' or not all(
            line.endswith(' = 0.0;') for line in lines[reject + 2:reject + 6]):
        raise ValueError('Unexpected lighting gate')

    # The later zw lookup reads exactly the yz components of the xzw sample.
    first, second = [i for i in range(shade, len(lines)) if 'textureLod(' in lines[i]
                     and lines[i].endswith(('.xzw;', '.zw;'))]
    sample = lines[first].split(' = ')[1]
    if not lines[second].endswith(' = ' + sample.replace('.xzw;', '.zw;')):
        raise ValueError('Different lighting samples')
    lines[second] = lines[second].split(' = ')[0] + ' = ' + lines[first].split()[0] + '.yz;'

    needed = {flag}
    early = []
    for i in range(gate, -1, -1):
        m = re.fullmatch(r'    (temp_\d+) = (.*);', lines[i])
        if m and m[1] in needed:
            early.append(i)
            needed.remove(m[1])
            needed.update(re.findall(r'temp_\d+', m[2]))
    if needed:
        raise ValueError('Missing model inputs')
    start = next(i for i, line in enumerate(lines) if ' = textureLod(' in line)
    start = min(start, min(early))
    result = lines[:start] + [lines[i] for i in reversed(early)]
    result.extend([f'    if (!{flag})', '    {', '        out_attr0 = vec4(0.0) * fp_c3.data[135].y;',
                   '        return;', '    }'])
    result.extend(lines[i] for i in range(start, reject) if i not in early)
    result.extend(lines[reject + 7:shade])
    result.extend(line[4:] for line in lines[shade + 2:-11])
    return result + lines[-10:]


def fog_mrt(source):
    """Select one fog volume directly and keep the invariant UV lookup outside the loop."""
    if len(source) != 952 or '0xA30' not in source[490] or 'textureLod' not in source[600]:
        raise ValueError('Unexpected fog dispatch')
    lines = source.copy()
    pad = ' ' * 20
    dispatch = []
    for i, start in enumerate((508, 522, 533, 541)):
        test = f'if (floatBitsToInt(temp_96) == 0xA{3 + 2 * i}0)' if i < 3 else ''
        dispatch.extend([pad + (('else ' if i else '') + test).rstrip(), pad + '{'])
        dispatch.extend(pad + '    ' + line.strip() for line in source[start:start + 4])
        dispatch.append(pad + '}')
    lines[923:933] = [source[931], '        while (temp_296 < floatBitsToInt(fp_c3.data[12].w));']
    del lines[600]
    lines[490:548] = dispatch
    lines.insert(420, source[600][4:])
    return lines


def fold_words(source):
    return volume_words(fold_decal_mask(source))


# Light count, list fetch, stride, flags, shadow weight and channel test.
GLASS_LOOPS = {
    2277: (1313, 1331, 1355, 1365, 1366, 1462, 1842),
    2393: (1364, 1391, 1418, 1432, 1434, 1543, 1961),
    2341: (1314, 1338, 1363, 1373, 1375, 1489, 1910),
    2671: (1621, 1645, 1669, 1679, 1682, 1795, 2217),
    2829: (1705, 1728, 1750, 1760, 1761, 1861, 2251),
    2508: (1447, 1465, 1493, 1503, 1505, 1624, 2050),
    2379: (1350, 1377, 1404, 1418, 1420, 1529, 1947),
    2513: (1452, 1471, 1498, 1508, 1510, 1629, 2055),
    2892: (1715, 1736, 1759, 1769, 1770, 1874, 2314),
    2265: (1300, 1318, 1342, 1352, 1353, 1449, 1829),
    2425: (1383, 1402, 1429, 1440, 1442, 1556, 1985),
    3017: (1842, 1864, 1887, 1897, 1900, 2006, 2401),
    2865: (1711, 1739, 1761, 1771, 1773, 1875, 2298),
    2884: (1723, 1742, 1767, 1777, 1778, 1890, 2341),
    2839: (1715, 1738, 1760, 1770, 1771, 1871, 2261),
    2461: (1391, 1416, 1443, 1456, 1458, 1575, 2011),
    2525: (1464, 1483, 1510, 1520, 1522, 1641, 2067),
    2806: (1616, 1639, 1664, 1675, 1677, 1792, 2227),
    2748: (1630, 1647, 1674, 1684, 1685, 1790, 2195),
}


def live_copies(patch):
    """Keep every definition of a live temporary, including loop back edges."""
    uses = {}
    live = set()
    for line in patch.body:
        match = re.fullmatch(r'\s*(temp_\d+) = (.*);', line)
        if match:
            uses.setdefault(match[1], set()).update(re.findall(r'temp_\d+', match[2]))
        else:
            live.update(re.findall(r'temp_\d+', line))
    pending = list(live)
    while pending:
        for name in uses[pending.pop()] - live:
            live.add(name)
            pending.append(name)
    dead = uses.keys() - live
    patch.body = [line for line in patch.body if line.split()[0] not in dead]
    return patch.finish()


def glass_loop(source):
    """Index the light list directly, retaining the material's capture and sky paths."""
    count, fetch, stride, flags, mask, weight, gate = GLASS_LOOPS[len(source)]
    loop = source.index('        do', fetch)
    end = source.index('        while (true);', gate)
    limit = source[count].split()[0]
    index = source[fetch].split()[0]
    flag = source[mask].split()[0]
    if ('texelFetch' not in source[fetch] or not source[stride].endswith(' * 6;') or
            not source[end - 9].endswith(f'>= {limit})') or ' & ' not in source[gate]):
        raise ValueError('Unexpected light list')
    patch = Patch(source)
    start = next(i for i in range(source.index('void main()'), count) if ' = ' in source[i])
    patch.keep((start, fetch), (fetch + 1, loop))
    patch.add(2, f'for (uint light = 0u; light < {limit}; ++light)', '{')
    patch.add(1, source[fetch].replace(')).x);', ') + int(light)).x);'))
    patch.keep((loop + 2, stride + 1), (flags, mask + 1))
    test = source[gate].strip()
    if '>> 8' not in test:
        test = re.sub(r'int\(temp_\d+\)', f'int(floatBitsToUint({flag}) >> 8)', test)
    # Write back all six initial values even when every light is masked.
    outputs = {line.split()[0] for line in source[gate + 2:gate + 8]}
    defaults = [i for i in range(stride + 1, gate) if source[i].split()[0] in outputs]
    if len(defaults) != 6:
        raise ValueError('Unexpected light accumulators')
    patch.keep(*defaults)
    patch.add(3, test, '{')

    # Only the two unweighted flag sums can be replaced by population counts.
    factor = source[weight].split(', ', 1)[1].split(', 1.0) * ')[0]
    bits = f'floatBitsToUint({flag})'
    patch.lines[weight] = (source[weight].split(' = ')[0] + f' = fma(float(bitCount({bits} & 15u)), '
                           f'{factor}, 1.0) * float(bitCount({bits} & 240u));')
    for i in range(stride + 1, gate):
        if flags <= i <= mask or i in defaults or source[i].strip().startswith(index + ' = '):
            continue
        patch.lines[i] = re.sub(r'\(\((temp_\d+) \? 1 : 0\) \| .*?\? 64 : 0\)\) & 1',
                                r'(\1 ? 1 : 0)', patch.lines[i])
        patch.keep((i, i + 1, 1))
    patch.keep((gate + 2, gate + 8))
    patch.add(3, '}')
    patch.keep((gate + 9, end - 9))
    patch.add(2, '}')
    patch.keep((end + 1, len(source)))
    return volume_words(live_copies(patch))


def capture_models(source):
    """Only models 5 and 9 enter the subsurface branch before capture shading."""
    if len(source) != 1153 or 'temp_21 >= 9' not in source[515]:
        raise ValueError('Unexpected capture model dispatch')
    lines = source[:515] + ['    if (temp_21 == 5 || temp_21 == 9)', '    {']
    lines.extend(line[8:] for line in source[532:560])
    return capture_gate(lines + source[562:])


# Train, school and remaining lighting and post-processing variants.
RULES.update({
    ("003192fce39472ef", "@gbuffer:fast"): ("d54dc75ef4abf08a", fold_decal_mask),
    ("022cc322a56bc096", "@gbuffer:fast"): ("757bae9e8fbfcbd6", fold_words),
    ("02423370a4d5cff1", "@gbuffer:fast"): ("14afd4c06e5fa971", fold_words),
    ("0282ff95d97cd864", "@gbuffer:fast"): ("83ed4410ebe9bbc7", fold_words),
    ("038fdf39542715fc", "@post:fast"): ("6e1b89ec8b03ebe2", blur),
    ("044d32ed27dea51e", "@post:fast"): ("ab59c1868048b6b6", deferred_mask),
    ("04f9bc8c32810c61", "@trans:fast"): ("201bb29bd153bbb3", volume_words),
    ("06a86f06c27811c6", "@gbuffer:fast"): ("f0dcc90e62dd18a2", fold_words),
    ("0853ca35e6c93687", "@gbuffer:fast"): ("48495691d2f02b11", material_pairs),
    ("0892edd12cc716bc", "@gbuffer:fast"): ("7bba085ba9291c9c", material_pairs),
    ("08dc9fd2ed6a0ebc", "@post:fast"): ("efcbbce10aea6a72", deferred_mask),
    ("0977a7f189bd57f3", "@gbuffer:fast"): ("fb5da49033a77a52", fold_decal_mask),
    ("099d0245b498cd25", "@gbuffer:fast"): ("970bd44bf2acd511", fold_words),
    ("0a45e92255b3d678", "@gbuffer:fast"): ("fd68dd94032274ec", fold_words),
    ("0b1e083a692b586f", "@gbuffer:fast"): ("5c8219780d16d560", fold_words),
    ("0be292b6d8f37141", "@gbuffer:fast"): ("a78beed6d4fa944b", fold_words),
    ("0c8c2e97fd577879", "@gbuffer:fast"): ("2a631e612397def0", material_pairs),
    ("0d4498e9f1f78da2", "@gbuffer:fast"): ("7dd44147dd07111b", fold_decal_mask),
    ("0d495619ba90aafb", "@post:fast"): ("073b009c4ce4c83b", deferred_mask),
    ("0dae808ab4c71044", "@post:fast"): ("a93853a127fa4d22", deferred_mask),
    ("0e235e86ed417498", "@trans:fast"): ("b950c62f9b217de0", volume_words),
    ("0e9fbacf82df325b", "@gbuffer:fast"): ("d0b2a8d56b318faf", fold_words),
    ("1155d02a77cd2aae", "@gbuffer:fast"): ("610fc1094f4caa22", fold_decal_mask),
    ("12ea8ff8e94ca231", "@gbuffer:fast"): ("31a0d08f907796fb", fold_words),
    ("17428b71fa6b8328", "@gbuffer:fast"): ("9b88fa60d86f17b9", fold_words),
    ("17e433e2ff43fed2", "@trans:fast"): ("38a834190b801a15", volume_words),
    ("1ac1a42b5fe903fe", "@gbuffer:fast"): ("764e287a140e330b", fold_decal_mask),
    ("1b2188353803100f", "@gbuffer:fast"): ("d14c01b71d59b9b0", fold_words),
    ("1cdf9f7458d2c5fe", "@gbuffer:fast"): ("1e73ea5c9de58570", fold_decal_mask),
    ("1e6897457821748f", "@gbuffer:fast"): ("580149c9362bff14", fold_words),
    ("20429bc085fab7e5", "@gbuffer:fast"): ("3aa3422cf6844b2c", material_pairs),
    ("20b3d08563455069", "@gbuffer:fast"): ("8d73bf3cf76c454b", fold_words),
    ("243ade8e434ebe1d", "@gbuffer:fast"): ("4e287a0376e6426d", fold_words),
    ("2481b1792970db34", "@trans:fast"): ("b642a3a11a3a9251", volume_words),
    ("248423162d6aad0d", "@trans:fast"): ("43916f0ff798f438", volume_words),
    ("263ec44c9405a6fa", "@gbuffer:fast"): ("79b16d40c3ae2fa4", fold_words),
    ("2803b117ffafc225", "@gbuffer:fast"): ("854aa683e39a4c75", fold_words),
    ("28eafc8d20dee6f6", "@gbuffer:fast"): ("cfe8000417704f89", fold_decal_mask),
    ("2a36c576f05ebdc5", "@trans:fast"): ("ed889cd5e5110571", volume_words),
    ("2aa9f63704c59795", "@trans:fast"): ("a5b0230a4995a1f6", volume_words),
    ("2bdcf3b8e70ff6ce", "@gbuffer:fast"): ("170155983d08fb9e", fold_words),
    ("2d7e132da383b72b", "@trans:fast"): ("6f354c92a2f76653", glass),
    ("2f7f92d5fc67e0f1", "@gbuffer:fast"): ("d7f08e3c60daff5f", material_pairs),
    ("2f84f0efa7ef1b5e", "@gbuffer:fast"): ("610fc1094f4caa22", fold_decal_mask),
    ("308b0a67c92f75d6", "@gbuffer:fast"): ("c4215b540abb84f3", fold_words),
    ("316db27d1ec1fa94", "@gbuffer:fast"): ("115d68467f24ca07", material_pairs),
    ("32f49a65870d58e4", "@gbuffer:fast"): ("5b5f2d756a6a5692", fold_words),
    ("33043b9cb89aa6e2", "@gbuffer:fast"): ("20dd970d1a71aa3c", fold_words),
    ("33fd0a8fc586fc03", "@gbuffer:fast"): ("a5a7ac767c2b82ee", fold_words),
    ("353510b416e4d59e", "@gbuffer:fast"): ("c58265da4920fd8d", fold_words),
    ("3538f2fd8a4a3ead", "@gbuffer:fast"): ("02162b0bfd22708f", fold_words),
    ("35bb411ffcd918c5", "@trans:fast"): ("d04e5da1efa473b6", glass_loop),
    ("35ca84ba425b9dfe", "@gbuffer:fast"): ("4651602a2e148bf3", material_pairs),
    ("37079ee3db350c80", "@gbuffer:fast"): ("2ed1230aa09fc622", fold_words),
    ("390a09adf1365a14", "@gbuffer:fast"): ("da1ddd67ee366b4d", fold_words),
    ("40d00e615041e64c", "@gbuffer:fast"): ("763beeec66aef473", fold_decal_mask),
    ("40e996d7ca197656", "@gbuffer:fast"): ("f64767e1b50e2f48", fold_words),
    ("43af6bb95ca7fbb0", "@trans:fast"): ("b02e4ec6d78432d5", glass_loop),
    ("47881f7b5b71dd8a", "@post:fast"): ("036d2de2cdc8efb7", deferred_mask),
    ("48bcf34bfcd9db6b", "@gbuffer:fast"): ("eec4ccf904089d7b", fold_words),
    ("4a36bbd7db6b4348", "@gbuffer:fast"): ("07728dfba6a29182", fold_decal_mask),
    ("4b11a25da3bdc419", "@gbuffer:fast"): ("d83d9aadbc7e0627", fold_words),
    ("4bb94fcaa2c8e65e", "@gbuffer:fast"): ("4f7c5d6ec2b0c2aa", fold_decal_mask),
    ("4c19f27c8cf80fa1", "@trans:fast"): ("7dcbed89bff81267", volume_words),
    ("4d279fb3d1e0b0dc", "@gbuffer:fast"): ("2171c65975114a5f", material_pairs),
    ("4d35e4a89cc68cb2", "@gbuffer:fast"): ("2b851b3fdbb5c91c", fold_words),
    ("50579c3cb69de7ff", "@gbuffer:fast"): ("ab0b3c7e7ed1e498", volume_words),
    ("524b4ecce72b8cbd", "@gbuffer:fast"): ("a4cba25218c850f6", fold_words),
    ("5487736dcbc2a1e0", "@gbuffer:fast"): ("471f77ddc4613a4d", fold_words),
    ("558f16ed2fcdfd37", "@gbuffer:fast"): ("f361fedeebf5c2a0", fold_words),
    ("559e61ade3f54884", "@gbuffer:fast"): ("24a1e15afe09955b", fold_words),
    ("56d91a5bbd85430b", "@gbuffer:fast"): ("ecb1b261e8beb3f6", fold_decal_mask),
    ("5759d15edb02ea06", "@trans:fast"): ("295e5f5b00660d03", fog_mrt),
    ("58c5372d26847df9", "@trans:fast"): ("3f8f0fe28df1334d", volume_words),
    ("59113d528bb25d44", "@gbuffer:fast"): ("f3f348fb72fd5652", material_pairs),
    ("593d8a36449c6ab2", "@trans:fast"): ("d48aa2263d6a2f57", volume_words),
    ("5b438d640bb0ac5e", "@gbuffer:fast"): ("05755e037702e497", fold_words),
    ("5fa8d8a26ed3c218", "@gbuffer:fast"): ("eba4961c1db960c6", fold_decal_mask),
    ("603dd6673776934b", "@gbuffer:fast"): ("b4d3fb8a9e0915ba", material_pairs),
    ("614515f2c4141e82", "@gbuffer:fast"): ("e4795f884bc85ba8", fold_decal_mask),
    ("63b7dc1065885600", "@gbuffer:fast"): ("1a3fba6dbaec43ad", fold_decal_mask),
    ("64a6cfa67541b210", "@trans:fast"): ("7f4efb5d8b2936d9", volume_words),
    ("6646ec911d2b81f7", "@gbuffer:fast"): ("f124e37cf8e20a81", fold_words),
    ("69d36d604ec54eeb", "@gbuffer:fast"): ("056a21c4eb195df1", fold_words),
    ("6a4fd09c6f23afb7", "@gbuffer:fast"): ("1d7099d0b48857b2", material_pairs),
    ("6e6ecd8202d5acb5", "@gbuffer:fast"): ("97d2ffb3fb6881e8", fold_words),
    ("6f7306bfc7457e75", "@gbuffer:fast"): ("2eee6cec2eaf81e2", fold_words),
    ("72d69783c4a03d89", "@gbuffer:fast"): ("008a889a355969cc", fold_decal_mask),
    ("7557d21bf82dd5fd", "@trans:fast"): ("bb3e09f5441444ed", volume_words),
    ("75abebe6fcce4e9c", "@post:fast"): ("9afe137b7310ac38", deferred_mask),
    ("773d063e8cf49ab7", "@trans:fast"): ("cc4ef6b6056e7086", glass_loop),
    ("7bf83ffbfa5bc4a0", "@gbuffer:fast"): ("38db23953762c535", fold_words),
    ("7e8a289afe802df3", "@gbuffer:fast"): ("2a2c315a0db22600", fold_words),
    ("8098cd80641aa6e2", "@gbuffer:fast"): ("e294e16511bc5666", fold_words),
    ("80f4ff59bbe0a26d", "@trans:fast"): ("b2ab560f201d35ff", volume_words),
    ("8192c16efba770d8", "@gbuffer:fast"): ("4fe4ae4e898e77f7", fold_words),
    ("8343442673be1481", "@gbuffer:fast"): ("f4025c2df8c064ec", fold_words),
    ("85b9cdf47cde6f35", "@gbuffer:fast"): ("b5adc6bc62812230", fold_words),
    ("87c948a38993a4b8", "@trans:fast"): ("dcb382bc787c3593", glass_loop),
    ("8900d178f26ffda5", "@trans:fast"): ("d3982d64225737e8", volume_words),
    ("8c4f0faba99b12de", "@gbuffer:fast"): ("fff461280c9b0f94", fold_words),
    ("8c832a10e3e4a713", "@gbuffer:fast"): ("162c2792fcfa7af6", fold_words),
    ("8ca3435306528756", "@gbuffer:fast"): ("175ee4ab19b85af0", fold_decal_mask),
    ("8cd85f038492bc45", "@post:fast"): ("67afab299918a971", deferred_mask),
    ("8e21fbeb35b52a0b", "@gbuffer:fast"): ("a12580a2d9ba073f", fold_words),
    ("925f2083851f0335", "@gbuffer:fast"): ("2b60169b4879ae3c", fold_decal_mask),
    ("92c28ed8ec629b28", "@gbuffer:fast"): ("bb079f20adbb2ce5", fold_words),
    ("93988af663fd2867", "@gbuffer:fast"): ("c30a6c267391ba59", fold_decal_mask),
    ("946c44dea9201328", "@gbuffer:fast"): ("18babe40bcb313bc", fold_decal_mask),
    ("94fb779958f0876f", "@post:fast"): ("6c18a64b2838bd8c", deferred_mask),
    ("95763d93340207c9", "@gbuffer:fast"): ("38808ff44ee222e8", fold_decal_mask),
    ("95cd0036a6451521", "@post:fast"): ("7d515b0d19805f78", blur),
    ("9672ca55e5637fd2", "@trans:fast"): ("85c16dc82f368541", glass_loop),
    ("9c800a8855a39e04", "@gbuffer:fast"): ("5f1ee3a50ce42ba4", fold_words),
    ("9cf7045ac78af768", "@gbuffer:fast"): ("e03822cbae398e30", fold_decal_mask),
    ("9e955aedc6c1e056", "@post:fast"): ("2df07b7e00548d56", deferred_mask),
    ("9f1b3a9555707754", "@gbuffer:fast"): ("debd77a14260403d", material_pairs),
    ("9fff685d49345915", "@gbuffer:fast"): ("4b6a8ad4f37b5cf5", fold_words),
    ("a023506ce00af604", "@trans:fast"): ("cce2bf95f5de2b03", volume_words),
    ("a12a8ef58350849a", "@gbuffer:fast"): ("e03822cbae398e30", fold_decal_mask),
    ("a22c6e8e0fa596fd", "@gbuffer:fast"): ("aa4bd2e253166640", fold_decal_mask),
    ("a2faec17ff8c61d3", "@post:fast"): ("1be17c3f985c65f7", blur),
    ("a46926d975163bd8", "@gbuffer:fast"): ("3790762c22c177e2", fold_words),
    ("a53b36bca510bd7e", "@gbuffer:fast"): ("c62a406255c4c231", fold_decal_mask),
    ("a5821411f8ba1904", "@post:fast"): ("560fde35c591d898", deferred_mask),
    ("a593cc0f317f12b8", "@gbuffer:fast"): ("092344ed59fc4e1c", fold_words),
    ("a5dd35de348ead1b", "@gbuffer:fast"): ("3adb84cf5c2c5fea", material_pairs),
    ("a5f0146f70e3175d", "@gbuffer:fast"): ("a0d4489eb5932dab", fold_decal_mask),
    ("a7e9cc40a810fae8", "@gbuffer:fast"): ("4d30e6b47e6066d2", fold_words),
    ("ac176ba7338b33ab", "@gbuffer:fast"): ("73888a75b4fc9987", fold_words),
    ("ac878e50ec57a577", "@post:fast"): ("ef03a9c8c451694f", deferred_mask),
    ("b09e66e5cadc1c18", "@gbuffer:fast"): ("95465d38eee3b39a", fold_words),
    ("b2ea49bfe0a64b64", "@gbuffer:fast"): ("68d3b71633e55668", fold_words),
    ("b304608bfa5fbf1d", "@gbuffer:fast"): ("7a53fc01f3e9c89f", fold_words),
    ("b45e21eae057cfcc", "@post:fast"): ("cd97da164c518c7b", deferred_mask),
    ("b5816b139c0bd3c5", "@gbuffer:fast"): ("07599a9a095ecbdf", fold_words),
    ("b6de588ed3d202ef", "@trans:fast"): ("61520a6b314ba7ac", glass_loop),
    ("ba8d1e120e0267a8", "@gbuffer:fast"): ("c82895242db6494e", fold_words),
    ("bc0cebab05923837", "@gbuffer:fast"): ("3d65dc0c90db9d7d", fold_decal_mask),
    ("bc242677f9bcd756", "@gbuffer:fast"): ("861cd37a01f70301", material_pairs),
    ("bc895516cfe9e4d9", "@trans:fast"): ("9d60feeeba8e4536", glass_loop),
    ("bccb68b3afb7a45a", "@gbuffer:fast"): ("fa271d93f8f2cc60", fold_words),
    ("bed650f02a01a5b9", "@gbuffer:fast"): ("19c5418de95d73d6", fold_decal_mask),
    ("c24570ee72f34732", "@gbuffer:fast"): ("2f81f96a1ca6489c", fold_words),
    ("c37d3856631283c6", "@gbuffer:fast"): ("eb1396d0141ac721", fold_words),
    ("c5464530dfb30de4", "@gbuffer:fast"): ("ad4ab150ae7795d2", fold_words),
    ("c6dff6bd5d562c68", "@trans:fast"): ("e89923005add0d3b", glass_loop),
    ("c973509165c0e849", "@trans:fast"): ("d6f6b2d7bd19a97b", volume_words),
    ("ce868b3467181a9d", "@gbuffer:fast"): ("9fa475e443386223", fold_words),
    ("cf69c5b4b61eb537", "@gbuffer:fast"): ("af54ef697937ef57", fold_words),
    ("d34ad31654108f42", "@gbuffer:fast"): ("eccdb22c3b527f33", fold_words),
    ("d4bdbb492938f2fa", "@post:fast"): ("02e6a5c6c13cf2ee", blur),
    ("d631ca262cdae89c", "@trans:fast"): ("d5c3baa6a626abf1", volume_words),
    ("d72e800109ca167b", "@gbuffer:fast"): ("54d228b00ad8a863", fold_words),
    ("d86f5dcc940ea22b", "@trans:fast"): ("b6e84c1bcaa6acfe", volume_words),
    ("d8c4c113a6f2d76e", "@gbuffer:fast"): ("60e1d4ee31432544", fold_words),
    ("d8de98c009f4a8de", "@gbuffer:fast"): ("4303645efdb77664", fold_words),
    ("db7cf1f9c8246862", "@gbuffer:fast"): ("d74c4d9d087348e1", fold_words),
    ("de5dcd6386e57db7", "@gbuffer:fast"): ("d77ead36277fabbd", fold_words),
    ("df72da95d57d65d0", "@gbuffer:fast"): ("0d26f62c17e3242e", fold_words),
    ("dfe45db140cfcde7", "@post:fast"): ("c4c5d87eb43ba3cb", deferred_mask),
    ("dffc64360a5b9d08", "@gbuffer:fast"): ("6fa09209568f5157", fold_words),
    ("e087da4c27acd1b8", "@trans:fast"): ("41b3d77a35f2a87e", glass_loop),
    ("e3b7bf6f1566c21f", "@gbuffer:fast"): ("7f6111a94c7316e9", fold_decal_mask),
    ("e4573dcaf103593a", "@gbuffer:fast"): ("1637b69dad9069cb", fold_decal_mask),
    ("e521a741103eea49", "@gbuffer:fast"): ("b33050765c4f6cc5", fold_words),
    ("e6c150aef0482364", "@trans:fast"): ("f814ee4603105589", volume_words),
    ("ec4f9109a97d407c", "@gbuffer:fast"): ("09d0f55f51979f19", fold_words),
    ("eced97416e2a01b7", "@gbuffer:fast"): ("17ea7b985142b846", fold_words),
    ("ee85a8c766f30f48", "@reflect:lite"): ("7da29455ceaf6ed6", capture_models),
    ("ef53007c562b0418", "@gbuffer:fast"): ("04493a11a857fa5f", fold_decal_mask),
    ("f04ce599dd214128", "@gbuffer:fast"): ("a8a5cd9b7dbf560f", fold_words),
    ("f086ec3ed5e85178", "@gbuffer:fast"): ("aa1f7d17c51dbf2d", fold_words),
    ("f4571b84a5f4cc29", "@trans:fast"): ("1d5f321e2f97fbf8", glass_loop),
    ("f5b4958252516108", "@gbuffer:fast"): ("9d68ca7eb7721cb7", fold_words),
    ("f6c81d3c82b58838", "@gbuffer:fast"): ("1b3cad85f9023f3f", fold_words),
    ("f706c4882af98791", "@gbuffer:fast"): ("2050c87b33c6a365", fold_words),
    ("f727d9310fec2021", "@trans:fast"): ("7e9ea7a72a639b54", glass_loop),
    ("f730e22bb42bff0c", "@gbuffer:fast"): ("d90c51592e892d2d", fold_words),
    ("f9394b2088ffe9e5", "@post:fast"): ("428869c5e6b75208", deferred_mask),
    ("fd95237882e47c8d", "@trans:fast"): ("835109dc17779ae9", volume_words),
    ("fe298e75b292b10c", "@gbuffer:fast"): ("fad5657b482c1c65", fold_words),
    ("fef12e29d2886361", "@gbuffer:fast"): ("e9ae536c77c8bdac", fold_words),
    ("ff216fcf13b11096", "@gbuffer:fast"): ("b9cb7b96eebaa601", fold_words),
})


def volume_loads(source):
    """Delay material reads and both address carries until their first use."""
    lines = volume_words(source)
    load = re.compile(r'    (temp_\d+) = (?:LoadMultiNative\(.*\)|'
                      r'floatBitsToInt\(fp_c16\.data\[\d+\]\.x\) \+ temp_\d+|temp_\d+ \+ (?:4|8|12));')
    # Walk backwards so each address can move with its load.
    for i in reversed(range(len(lines))):
        match = load.fullmatch(lines[i])
        if not match:
            continue
        symbol = re.compile(rf'\b{match[1]}\b')
        j = next((n for n in range(i + 1, len(lines)) if symbol.search(lines[n])), None)
        if j is None or not lines[j].startswith(('    temp_', '    out_attr')):
            continue
        deps = set(re.findall(r'temp_\d+', lines[i]))
        if any(s.split()[0] in deps for s in lines[i + 1:j] if ' = ' in s):
            continue
        lines.insert(j - 1, lines.pop(i))
    return lines


def dof_gather(source):
    """Consume each ring of taps before fetching the next. Keep the FMA order."""
    first, last, count = {1760: (849, 1498, 9), 3994: (1803, 1933, 4)}[len(source)]
    prefix = re.compile(r'fma\(temp_\d+(?:\.[xyz])?, temp_\d+, ')
    indent = ' ' * 12
    defs = {line.split()[0]: i for i, line in enumerate(source[:last])
            if re.match(r' +temp_\d+ = ', line)}
    steps = {}
    for line in source[last:last + count]:
        dst, expr = line.strip()[:-1].split(' = ')
        layers = []
        while m := prefix.match(expr):
            layers.append(m[0])
            expr = expr[m.end():]
        if len(layers) not in (31, 48) or not expr.endswith(')' * len(layers)):
            raise ValueError('Unexpected depth of field accumulation')
        at = first
        for rhs in [expr[:-len(layers)]] + [op + dst + ')' for op in reversed(layers)]:
            for name in re.findall(r'temp_\d+', rhs):
                if name != dst:
                    at = max(at, defs[name])
            if not source[at].startswith(indent + 'temp_'):
                raise ValueError('Conditional tap definition')
            steps.setdefault(at, []).append(f'{indent}{dst} = {rhs};')
    result = []
    for i, line in enumerate(source[:last]):
        result.append(line)
        result.extend(steps.get(i, ()))
    return result + source[last + count:]


def vertical_filter(source):
    """Select the bypass color or the center depth once before the two sweeps."""
    p = Patch(source)
    p.keep((178, 184), (193, 195), (245, 247), (190, 191))
    p.add(2, source[198].strip().replace('temp_10', 'temp_6'))
    p.add(2, source[214].strip().replace('temp_14', 'temp_7'))
    p.add(2, 'temp_32 = temp_22.w;')
    for i in range(3):
        p.add(2, source[215 + i].strip().replace(temp(18 + i), temp(33 + i)))
    p.keep((251, 254), 205, (207, 208, 1), (224, 225, 1), (254, len(source)))
    return p.finish()


def screen_trace(source):
    """Reject zero-weight pixels before loading depth and normals for the trace."""
    p = Patch(source)
    p.keep((215, 222), 224, 225, 232)
    # Only shading model 4 consumes the auxiliary material sample.
    p.add(1, 'if (temp_9 == 4)', '{')
    p.keep(235, 236, 237)
    p.add(2, source[270].strip().replace('temp_11 ? intBitsToFloat(temp_20) : 0.0', 'intBitsToFloat(temp_12)')
          .replace('temp_11 ? intBitsToFloat(temp_22) : 0.0', 'intBitsToFloat(temp_13)'))
    p.add(1, '}')
    p.keep(272, 277, 278, 295, 296)
    p.add(2, 'out_attr0 = vec4(0.0);', 'return;')
    p.keep(302, 222, 223, (252, 266), (273, 277), (279, 282), 283, (303, len(source)))
    return p.finish()


def light_composite(source):
    """Drop two counter loops with unused results and share the identical BRDF tap."""
    if source[517].split(' = ')[1] != source[519].split(' = ')[1]:
        raise ValueError('Unexpected BRDF lookup')
    p = Patch(source)
    p.keep((228, 499), (516, 519))
    p.add(1, 'temp_162 = temp_160;')
    p.keep((520, 539), 555, (557, len(source)))
    return live_copies(p)


# Forward glass, volume materials, screen traces and post-processing.
RULES.update({
    ("002c6cc279f938fa", "@trans:fast"): ("dd8a5f512c81e010", volume_words),
    ("0572f496535de9ef", "@trans:fast"): ("2190c1fe56fa32e1", glass_loop),
    ("080efc9f13deb59e", "@post:fast"): ("c5f13b82043cbb25", blur),
    ("08bf05d6569e1d0e", "@post:fast"): ("9ff4c77ba5b64002", blur),
    ("0a2360b869db200f", "@trans:fast"): ("ba104de2ca74a755", volume_loads),
    ("0bfcf98bda7530ec", "@trans:fast"): ("5d5c1b98a1d2d62c", glass_loop),
    ("0e65c4bb327f7dae", "@trans:fast"): ("5825313d9561102f", volume_words),
    ("11c295ff410ed0e5", "@trans:fast"): ("feaa5814d0718a95", volume_words),
    ("120dc14ac39dfde7", "@trans:fast"): ("75d41d87aefffc57", volume_words),
    ("160ceef43db74052", "@post:fast"): ("3454471b5fa0f092", blur),
    ("1c51efbcb294a9cf", "@trans:fast"): ("f4bef912f8ccfdc6", volume_words),
    ("1fdf6f51b08ae8ad", "@trans:fast"): ("d36e072bd30ba59d", volume_loads),
    ("202d826b400ba0c0", "@post:fast"): ("13c13aa07a93bf9f", blur),
    ("22032ee7189ffe22", "@trans:fast"): ("f45bda975274e0f4", volume_words),
    ("23bfa962bcfa1306", "@trans:fast"): ("d878ab39822cba81", volume_words),
    ("248b83fbd33e7a96", "@trans:fast"): ("ebf410f17a882f01", volume_words),
    ("2fd15ac15614898a", "@trans:fast"): ("c891f5c0e77a526e", volume_words),
    ("32840dbef420ac4e", "@trans:fast"): ("e57afdac1b08a2ee", volume_loads),
    ("362149a294a6d94c", "@trans:fast"): ("1f5587855287121f", volume_loads),
    ("365e36df8f529493", "@post:fast"): ("c24f6c9620fe5717", blur),
    ("390de4fea2a85b02", "@trans:fast"): ("8a3d1bd9d4933f5d", volume_words),
    ("3a227f473e6d7076", "@trans:fast"): ("7fee8183cb4bf337", volume_words),
    ("3d6f2004ca3ec206", "@trans:fast"): ("830b5484299f535d", volume_loads),
    ("43172588e59fb845", "@trans:fast"): ("d878ab39822cba81", volume_words),
    ("44d84c87a2a8bbd3", "@trans:fast"): ("285fb392be8fb50e", volume_words),
    ("4706e1cdd098dd01", "@trans:fast"): ("02f377d2d2dd58c2", volume_words),
    ("485138adcd74890f", "@post:fast"): ("c19922b5478aa143", vertical_filter),
    ("4ad77d515d59dc91", "@trans:fast"): ("707f08ff707b3646", volume_words),
    ("4dbb396b1288a30c", "@post:fast"): ("0e2616f2e33aa4d3", blur),
    ("4eccb19b6c327364", "@post:fast"): ("f97c1eef2beb0dab", blur),
    ("4f45e375bba085c6", "@trans:fast"): ("51d6ef66f2bdf14c", volume_loads),
    ("4f523e5ac2e00699", "@trans:fast"): ("f60204c3bedf263b", volume_loads),
    ("54234072a3f603a1", "@trans:fast"): ("d36e072bd30ba59d", volume_loads),
    ("56c26756c2853233", "@trans:fast"): ("e25b71e29623d94c", volume_words),
    ("5891e12b24569b8f", "@trans:fast"): ("38dc832a5b5a9bc4", volume_words),
    ("5e240d62065e5198", "@trans:fast"): ("55d32dffb7d4dcb6", volume_words),
    ("5e981bfe8bd230f5", "@trans:fast"): ("190f268f8caa9bee", volume_loads),
    ("6020999d268ebf56", "@trans:fast"): ("d10f8909d2ef88ff", glass_loop),
    ("64a896ee006dc8b8", "@trans:fast"): ("17293de8406de86e", volume_words),
    ("6518b6fea7f61ddb", "@trans:fast"): ("a549f8420b2b8a29", volume_words),
    ("65c94a680c4995d8", "@trans:fast"): ("52a9de02893e2aef", volume_words),
    ("65ea5c7154fabdac", "@post:fast"): ("aa4b6354d4817322", blur),
    ("67ccab7017cac790", "@trans:fast"): ("5543732c9a53c8db", volume_words),
    ("6edff71110f02f35", "@trans:fast"): ("501bea9215275685", volume_words),
    ("73c5dcdaa0a141b5", "@trans:fast"): ("c6ced35809770fda", volume_loads),
    ("73f8156796e32883", "@post:fast"): ("2d70de12082bc497", blur),
    ("77935a8369692a79", "@trans:fast"): ("ac69b8367962ee4b", volume_words),
    ("78cedf2cfa00c697", "@trans:fast"): ("910972c79fe32daa", glass_loop),
    ("80560fe3cc3615d2", "@trans:fast"): ("5c7f2df418f126d7", glass_loop),
    ("814bae9106890945", "@post:fast"): ("2b4552ce12346d19", blur),
    ("834805e4d78cc5c5", "@post:fast"): ("6dd5c05207723e2e", dof_gather),
    ("844484ab189a351e", "@post:fast"): ("a729b1f8e5f7657b", dof_gather),
    ("87b2691003933d3c", "@trans:fast"): ("fbaf22d473605ec5", volume_words),
    ("89ef4a9832379e29", "@post:fast"): ("2414982bac6a965a", blur),
    ("8d9bb218615626f4", "@trans:fast"): ("4c742ecea14f8da5", volume_words),
    ("8f7899bd0536f2c3", "@trans:fast"): ("46a988980a649c40", volume_words),
    ("94ae50713f7a119e", "@trans:fast"): ("1389c683032d5fc0", volume_words),
    ("97b2cd9569be2b6b", "@trans:fast"): ("cb2b27630d434e9f", volume_words),
    ("986e701913e3beef", "@trans:fast"): ("cd56c86e90607d4a", glass_loop),
    ("99d3493ef6586554", "@trans:fast"): ("0a486b5af63d7499", glass_loop),
    ("9b8bfc6736ad857e", "@trans:fast"): ("e65fcf0106344150", volume_words),
    ("a6543eb8cecb50e3", "@trans:fast"): ("2123232d359c656a", volume_words),
    ("a88464d58d72dcae", "@trans:fast"): ("b851bb4b6f944f22", volume_words),
    ("a9913edb5453c6a1", "@trans:fast"): ("1aab032bfcf15216", volume_words),
    ("aeed9c15d4973a7c", "@trans:fast"): ("483969384a85df88", volume_words),
    ("af51f0c7af1230ab", "@trans:fast"): ("1ac3bd5cc7a5646f", volume_words),
    ("b05938d1305ff18f", "@trans:fast"): ("38bc0635be891f78", volume_words),
    ("bce0200999d87d55", "@trans:fast"): ("5ccd35bdf4145e4a", volume_loads),
    ("be490bbcdd2914c3", "@post:fast"): ("740c4e49bdc8d5fa", blur),
    ("bf3a2885cb89f88b", "@trans:fast"): ("1c630c66b6988705", volume_loads),
    ("c12c6229c746a790", "@post:fast"): ("cfef3e426738d622", blur),
    ("c1543d9de2a04a5f", "@post:fast"): ("d9d77f0a310fd8c7", blur),
    ("c1a8648d86a392e2", "@trans:fast"): ("3e02405301e21817", volume_words),
    ("c456d04194900e3e", "@trans:fast"): ("84061fc4e495c680", volume_words),
    ("c53f8fbaec167706", "@trans:fast"): ("877407f3859fb089", volume_loads),
    ("c579d34e8a0cf7f1", "@trans:fast"): ("82e62e72226cf585", volume_words),
    ("c7c9bbc49317a035", "@trans:fast"): ("4c742ecea14f8da5", volume_words),
    ("cb58c0f09724b4ff", "@trans:fast"): ("ce861ed251307aa6", volume_words),
    ("d4f0e54b29062dc2", "@trans:fast"): ("e0231174fbc34689", volume_words),
    ("d6f9b5e1920223cc", "@trans:fast"): ("beb6e242177dbd15", volume_loads),
    ("d9425f3ce388ebd0", "@trans:fast"): ("df3e05939988f80c", volume_words),
    ("de80faa4019bed10", "@trans:fast"): ("b8d8460eb60f8c7b", volume_words),
    ("dfdfede37dab5866", "@reflect:lite"): ("40d9deba7df69965", screen_trace),
    ("e03a43ba486c1ae9", "@reflect:lite"): ("540a6fa9e9b3a245", light_composite),
    ("e085d2f8c8cd6d70", "@trans:fast"): ("11996c13be2c307c", volume_words),
    ("e27b5cb174624857", "@trans:fast"): ("f34d7632ccfd4c37", volume_words),
    ("ec97e89c4500ab59", "@trans:fast"): ("1565a4ef885bbaca", volume_loads),
    ("ed1a98a48bbd1cac", "@trans:fast"): ("64da97f83a79b36c", volume_words),
    ("f4e90032ae408527", "@trans:fast"): ("fbeb96a551e80f61", volume_words),
    ("f789d0e2979469a7", "@post:fast"): ("5631bc24bf702f4f", blur),
    ("fbd4360c4a7ade1e", "@trans:fast"): ("7b1d75abe5e46469", volume_words),
})


def fold_pairs(source):
    return volume_words(material_pairs(source))


# Six-target G-buffer materials. Each input digest pins the translated layout.
RULES.update({
    ("007b66889bd43dea", "@gbuffer:fast"): ("de8757e657f2cbc4", fold_loads),
    ("03872932c82069ce", "@gbuffer:fast"): ("395b67b86fc1d56d", material_pairs),
    ("06a47ac358e44eac", "@gbuffer:fast"): ("d304094b2cea54aa", fold_words),
    ("06d8c2b1a1aea6a4", "@gbuffer:fast"): ("9fd6c8d58e79388f", fold_words),
    ("0751610f8e63d092", "@gbuffer:fast"): ("768237de1ce8ea7a", fold_words),
    ("07cfd4466b63f793", "@gbuffer:fast"): ("2b0afefd65fa3353", fold_words),
    ("08570499753eff3d", "@gbuffer:fast"): ("81ff422efe1c7d8d", fold_words),
    ("087c20a2a8d5b65c", "@gbuffer:fast"): ("e43c95b4507d45e2", fold_words),
    ("0a65f944e263f8c9", "@gbuffer:fast"): ("3b6636ebd0ae2159", fold_words),
    ("0a919d3405fe7b03", "@gbuffer:fast"): ("796eaca93ebc437f", fold_words),
    ("0a9fa4921cee029f", "@gbuffer:fast"): ("b553397b3b399bc5", fold_decal_mask),
    ("0c0fa4b839857d6c", "@gbuffer:fast"): ("5183967424bae6d4", material_pairs),
    ("0c3003c94f11d917", "@gbuffer:fast"): ("afbdb90a2a4a4c87", fold_words),
    ("0d39603f3b30b043", "@gbuffer:fast"): ("a90758b165c271ec", material_pairs),
    ("0d6ca680b95026a2", "@gbuffer:fast"): ("abe4d543dd688278", fold_words),
    ("10d64cb0c08297c6", "@gbuffer:fast"): ("c68ea3927d220141", fold_words),
    ("130b0149b3d8f3eb", "@gbuffer:fast"): ("bbe578b591a24511", material_pairs),
    ("13148e51943a8377", "@gbuffer:fast"): ("8fef6d672bbf21d2", fold_words),
    ("137f699e9c250567", "@gbuffer:fast"): ("ea5908ff1eb7e77d", fold_loads),
    ("1426ca554d1fe3a3", "@gbuffer:fast"): ("6b98d74c212766ce", fold_pairs),
    ("143efe063d842f9b", "@gbuffer:fast"): ("e5b4a74bd4579f20", material_pairs),
    ("159440d0f360f6a4", "@gbuffer:fast"): ("aedaf5396099f29b", material_pairs),
    ("17a07f16123ea90c", "@gbuffer:fast"): ("770b103bee0cb7a7", fold_words),
    ("181841b9c9cf121a", "@gbuffer:fast"): ("4e911710b0778f03", material_pairs),
    ("18d3600aea81988a", "@gbuffer:fast"): ("af1c465a3631c9ae", fold_words),
    ("19500210f03179cf", "@gbuffer:fast"): ("f9ec2a31725afb3c", fold_words),
    ("1b3712baa652fa8d", "@gbuffer:fast"): ("914a1f7d378ee831", material_pairs),
    ("1f08bf7626328e2d", "@gbuffer:fast"): ("277af1c2c8a1cfe1", fold_words),
    ("1fc4fb8766da9c46", "@gbuffer:fast"): ("08bb29e10cc4a2e7", material_pairs),
    ("21d2e829b83b4ea9", "@gbuffer:fast"): ("6baa477b825feb2c", fold_decal_mask),
    ("21eb2449a99bd433", "@gbuffer:fast"): ("fe6a2cb524fda991", fold_words),
    ("22ab0a86990d34fb", "@gbuffer:fast"): ("ffb26e80878e2019", early_material),
    ("238ee24b308f0397", "@gbuffer:fast"): ("c8de33f82faf0807", fold_loads),
    ("255363f26c04ce8a", "@gbuffer:fast"): ("7cae755739c575a6", fold_words),
    ("2574bc56f362e417", "@gbuffer:fast"): ("cafa87cae9f2d205", fold_words),
    ("2576c9f4651b63fa", "@gbuffer:fast"): ("479aeac931eea144", material_pairs),
    ("269610f595d6c836", "@gbuffer:fast"): ("539bb2a9e85c083c", material_pairs),
    ("26c323975af2605a", "@gbuffer:fast"): ("f35b6970cccf0557", fold_words),
    ("2885a3d116704889", "@gbuffer:fast"): ("498decfb532604c2", fold_pairs),
    ("2a0ec27f2a7ddfdb", "@gbuffer:fast"): ("c3f1fc7a2c59af18", fold_words),
    ("2b423e01dee36159", "@gbuffer:fast"): ("78f4d3f5091376ba", fold_loads),
    ("2e55f9d15aae7bde", "@gbuffer:fast"): ("5540b4e3fa4ec6cb", fold_words),
    ("2ea967c1216db09f", "@gbuffer:fast"): ("180b488462b28a35", fold_pairs),
    ("2f1237d30aeab949", "@gbuffer:fast"): ("2606f75d88fe6a34", fold_words),
    ("2f5c41f834349213", "@gbuffer:fast"): ("c567b36b7c07be0a", fold_decal_mask),
    ("300bd983d3792ace", "@gbuffer:fast"): ("9217eb6fd70d527d", fold_loads),
    ("3048a2bfe30abda6", "@gbuffer:fast"): ("1b985dd2b6beb166", fold_loads),
    ("3086d3c8e93958db", "@gbuffer:fast"): ("db200891e3626fb2", material_pairs),
    ("30952eabd2297c23", "@gbuffer:fast"): ("52855cf0b30e42bb", fold_words),
    ("32d9b87c015160b4", "@gbuffer:fast"): ("9f2c705a9c423175", fold_words),
    ("335bf65303428464", "@gbuffer:fast"): ("f4147b6b86f09b9b", fold_loads),
    ("3444e12ad95520b4", "@gbuffer:fast"): ("ee89ef881db62654", fold_words),
    ("36a3b5e74e342360", "@gbuffer:fast"): ("a57d21b3817df13b", fold_decal_mask),
    ("3712315cab68f8ce", "@gbuffer:fast"): ("63ad23abc00968dc", fold_decal_mask),
    ("37762cdccd28dc9e", "@gbuffer:fast"): ("d90ed3b8cce861d9", fold_pairs),
    ("380d809e6c6cb0b5", "@gbuffer:fast"): ("9d6407e30140676e", fold_words),
    ("3967b9a96b1c255d", "@gbuffer:fast"): ("a2aed22ba5e675fd", fold_words),
    ("3bdd581d397ae156", "@gbuffer:fast"): ("3af3bd9c08f688a2", fold_words),
    ("3da4b4e38c4b9af3", "@gbuffer:fast"): ("75c143b3f0ed806b", fold_words),
    ("3f098c8324052ddd", "@gbuffer:fast"): ("64f5916ab4a0a515", fold_words),
    ("3f6646515a5a8325", "@gbuffer:fast"): ("ce7f31cb59af4efb", fold_loads),
    ("4560735560a2d586", "@gbuffer:fast"): ("614b299fb77f812e", material_pairs),
    ("45d8a3a925289443", "@gbuffer:fast"): ("01d576b5f3708d0d", material_pairs),
    ("464b1d1fa1290d0b", "@gbuffer:fast"): ("b735fa4ee9e98c6c", fold_decal_mask),
    ("46c5cbac1fe31ff1", "@gbuffer:fast"): ("bf2a1c89df5639f8", fold_words),
    ("48333feb3558fb3d", "@gbuffer:fast"): ("f88cdc35bd23ad20", fold_loads),
    ("491698c7ef3242bd", "@gbuffer:fast"): ("06e1092a9787ffb5", fold_decal_mask),
    ("49c8ba32f8d3385d", "@gbuffer:fast"): ("8d7934004068b8a3", fold_words),
    ("4a01051a4e23c251", "@gbuffer:fast"): ("7dc726afe5d1329a", material_pairs),
    ("4bb1ad7b19c567b3", "@gbuffer:fast"): ("79c5f3eba9fb76da", material_pairs),
    ("4c30e9091f75b4fb", "@gbuffer:fast"): ("2c379a7c6f187c28", fold_words),
    ("4e5b09a51d1dd9ea", "@gbuffer:fast"): ("76e37eedd1a4ef27", fold_words),
    ("4efc2a95f3678081", "@gbuffer:fast"): ("1e6f6de06729424a", fold_words),
    ("4fbc53c7896f2bc3", "@gbuffer:fast"): ("4a9d42a5fff21d3c", fold_words),
    ("4fe5d4e40db2aeea", "@gbuffer:fast"): ("c05564baf3a21c43", material_pairs),
    ("50251cc59ca592ec", "@gbuffer:fast"): ("1fb1eae9310f9f47", fold_decal_mask),
    ("5121ffbd5ca33e84", "@gbuffer:fast"): ("6b5f1bab65aeb1d9", fold_words),
    ("52636ccf71db821f", "@gbuffer:fast"): ("a6d3bf4d1d16a572", fold_words),
    ("548370bf64d6dcfe", "@gbuffer:fast"): ("f64a5751302fb24e", fold_words),
    ("5498e0f4c12d5709", "@gbuffer:fast"): ("2328536ab7a1eab8", material_pairs),
    ("54ae40a01e638a32", "@gbuffer:fast"): ("846d3e6fabb55040", fold_words),
    ("554a9581fe73c28a", "@gbuffer:fast"): ("a5868141cd75a0c4", material_pairs),
    ("571e50cdba36f531", "@gbuffer:fast"): ("34a93f44d3af7f06", fold_loads),
    ("598ac2f1034d0940", "@gbuffer:fast"): ("adfe87fc9a687e6d", fold_words),
    ("5b5bc10e126f970f", "@gbuffer:fast"): ("8194b5788bb66178", fold_words),
    ("5b94dc93a3d2239b", "@gbuffer:fast"): ("3135eee7c0aea45d", fold_words),
    ("5d190838cd70a13b", "@gbuffer:fast"): ("169e4ae0332adede", fold_words),
    ("5d298f25b17f20b6", "@gbuffer:fast"): ("05d1b2059dc58a32", fold_words),
    ("5e16557459ff5f99", "@gbuffer:fast"): ("5a3b52a60c0a2193", material_pairs),
    ("5e31895ad11df67d", "@gbuffer:fast"): ("e40f2ae855ac0ac9", fold_words),
    ("5f5b6274906fb86c", "@gbuffer:fast"): ("d18365de50559a8e", fold_decal_mask),
    ("6082761fc8a4c89a", "@gbuffer:fast"): ("5fb8650bdf5b3562", fold_words),
    ("61264af1956fc115", "@gbuffer:fast"): ("475050533cf9521c", fold_loads),
    ("61490ae6b19dedb5", "@gbuffer:fast"): ("119445031e455ded", fold_loads),
    ("6151906b7dad0e3d", "@gbuffer:fast"): ("0268123ca5dffce2", material_pairs),
    ("6191e793fdeb24d0", "@gbuffer:fast"): ("5498075fe3521d2a", fold_pairs),
    ("61c98f41a2da8a06", "@gbuffer:fast"): ("891d60970bdb4370", fold_words),
    ("620f86a0518cc446", "@gbuffer:fast"): ("81363255f6d68acd", fold_words),
    ("6325eb29c9132051", "@gbuffer:fast"): ("b3c63b10ec8dcb0d", fold_words),
    ("632ae737befd3882", "@gbuffer:fast"): ("4a839f66b50b81bc", fold_words),
    ("63aeccdb6e90d9aa", "@gbuffer:fast"): ("c700c40508fa18bd", fold_loads),
    ("63d0edeaf35f78ed", "@gbuffer:fast"): ("acc75fc63444177d", fold_words),
    ("63ef1bab9a31cf07", "@gbuffer:fast"): ("71edfa1e8b325059", fold_words),
    ("63f7d637a9b24567", "@gbuffer:fast"): ("85d22676a30bc1e8", fold_words),
    ("641c6fafecfa3352", "@gbuffer:fast"): ("16baf03d318e3056", material_pairs),
    ("643c862fbef7cf4e", "@gbuffer:fast"): ("8f4732cbd93045b7", early_material),
    ("661bac9c20e7ba0b", "@gbuffer:fast"): ("391478e69ea5e8cc", fold_words),
    ("662ddc167fc9c6cf", "@gbuffer:fast"): ("2050c87b33c6a365", fold_words),
    ("66e7af6c12591979", "@gbuffer:fast"): ("a83be4677a02f778", fold_words),
    ("67df0f2858ad3f3a", "@gbuffer:fast"): ("fb4b5104673b352b", fold_words),
    ("69247aa4c48ddebe", "@gbuffer:fast"): ("95fdd8fffe044efe", fold_loads),
    ("6989a5ff6461200b", "@gbuffer:fast"): ("1b7496ed4c5e0d28", fold_loads),
    ("6a31aca0d34b8503", "@gbuffer:fast"): ("bcf49576821e2d52", fold_decal_mask),
    ("6a8662b80032e74d", "@gbuffer:fast"): ("34a8883cbe3f7ab8", fold_loads),
    ("6b26f7309bd176b1", "@gbuffer:fast"): ("7eb2e78f7d5f467d", fold_loads),
    ("6e1893937be341f3", "@gbuffer:fast"): ("f7aa8afa05edbcc3", material_pairs),
    ("6e6728a89cfd981d", "@gbuffer:fast"): ("15fa71d6ebba6530", fold_decal_mask),
    ("6e8c8aa30f90251a", "@gbuffer:fast"): ("72032c1795d5d5a4", material_pairs),
    ("6e8d897ce2706090", "@gbuffer:fast"): ("b2efcac327368bd0", fold_words),
    ("6ff88de94f50c798", "@gbuffer:fast"): ("1249a52b627d226f", fold_words),
    ("7006c9347c9ba568", "@gbuffer:fast"): ("dacab2bc17edb586", fold_loads),
    ("703bef43d2dee6b9", "@gbuffer:fast"): ("a697ca5d938c6851", fold_words),
    ("705f21d1be1e8fc0", "@gbuffer:fast"): ("0837d1f31a9e0423", material_pairs),
    ("7215475faaf8343c", "@gbuffer:fast"): ("0d11dfb7bf18d33f", fold_words),
    ("72489391a0e44e8d", "@gbuffer:fast"): ("f5f92fc2fef94a77", material_pairs),
    ("72f7d0a6772113f1", "@gbuffer:fast"): ("4fe88fd292a9a253", material_pairs),
    ("734ee181a9ba17cc", "@gbuffer:fast"): ("504acfaf622f65fd", fold_words),
    ("739b656e236cb952", "@gbuffer:fast"): ("5dd4259f94697a06", fold_loads),
    ("739d124ecf471974", "@gbuffer:fast"): ("01b3d84fce3ab05c", fold_loads),
    ("73e7707db1fb12f7", "@gbuffer:fast"): ("78bdaded8313aa63", fold_pairs),
    ("767ef678209f6910", "@gbuffer:fast"): ("4eaa1dcc4a4cf9e7", fold_loads),
    ("76cde62df63280d9", "@gbuffer:fast"): ("d54ed3eff69cb684", fold_words),
    ("7716ee5ad74b9c28", "@gbuffer:fast"): ("b91e5ef0658b2520", material_pairs),
    ("776e7d6941431a9b", "@gbuffer:fast"): ("8fe4212104b1ebe3", material_pairs),
    ("78768e1371c304e2", "@gbuffer:fast"): ("5da33031079c7312", fold_pairs),
    ("7af751b3b94c27e1", "@gbuffer:fast"): ("f720fc62b18f247e", material_pairs),
    ("7f6835a606b7d3ac", "@gbuffer:fast"): ("9646c4dd5f766d94", fold_loads),
    ("7f9ab6f271942f0e", "@gbuffer:fast"): ("88e75f3bea9f3b23", fold_loads),
    ("7ffdd90a0910dc74", "@gbuffer:fast"): ("06c6568e02ab6e42", fold_words),
    ("80477f77ee5a85b2", "@gbuffer:fast"): ("06a2e7a96a80704a", fold_loads),
    ("81d7e92b697e7142", "@gbuffer:fast"): ("f957dec0e9265387", fold_pairs),
    ("81fb0677571d884d", "@gbuffer:fast"): ("e20cf8a5c44c6ad7", fold_words),
    ("85d767d070fcd229", "@gbuffer:fast"): ("c8829337dbea5aeb", fold_loads),
    ("860036eb24206c2d", "@gbuffer:fast"): ("8550a7ea9e56be42", material_pairs),
    ("86752b9bb99eb8c3", "@gbuffer:fast"): ("46de2941905490f8", fold_loads),
    ("86e6893d64ed6014", "@gbuffer:fast"): ("706e2a7b6b80d50f", material_pairs),
    ("8736281c74df93d9", "@gbuffer:fast"): ("44ed66975a702c19", fold_pairs),
    ("877de71eb6b98b5b", "@gbuffer:fast"): ("382dd3dd725098b8", material_pairs),
    ("878aa83d690f342b", "@gbuffer:fast"): ("78eaaa725ce39300", fold_words),
    ("88ad50a072779d1b", "@gbuffer:fast"): ("416277ce4608c025", fold_words),
    ("8964b553fce6f254", "@gbuffer:fast"): ("c88647491dca1372", fold_loads),
    ("8a666df467d01ae9", "@gbuffer:fast"): ("919beca77d7bb293", fold_words),
    ("8acf60e755a1ddbd", "@gbuffer:fast"): ("70ee863daff96a21", fold_loads),
    ("8b031874bdd1b4ce", "@gbuffer:fast"): ("c8b7591c985b193c", fold_loads),
    ("8b1c4f86dfe9d1cd", "@gbuffer:fast"): ("c0c04e7f2aad615b", fold_decal_mask),
    ("8b1ccc4dbaa3f5ca", "@gbuffer:fast"): ("2416d17a3ab0f4fc", fold_decal_mask),
    ("8b4e27b2d306b93c", "@gbuffer:fast"): ("8b0d9a8a4fd42977", fold_loads),
    ("8b8fc67a16945eb9", "@gbuffer:fast"): ("a23cf1be32231f7c", fold_words),
    ("8c124bfd571d65be", "@gbuffer:fast"): ("a24e85d92d6603cb", material_pairs),
    ("8d2eb760ef93082d", "@gbuffer:fast"): ("41712eeb96362248", early_material),
    ("8d8d42ed546a7c18", "@gbuffer:fast"): ("f87a3ee59a5318ae", fold_words),
    ("8dda1c5377868493", "@gbuffer:fast"): ("2d8e124f38e76a6b", fold_words),
    ("8e561afcd5999d90", "@gbuffer:fast"): ("08691e8307740a7a", fold_decal_mask),
    ("8eeb31abb182ccf0", "@gbuffer:fast"): ("b4e29589a63af2e7", fold_words),
    ("8f5ac28d943838d5", "@gbuffer:fast"): ("8c431e1c930c993b", material_pairs),
    ("905610926364f6d3", "@gbuffer:fast"): ("ece7ef19e69d76c0", fold_loads),
    ("90999488519277e9", "@gbuffer:fast"): ("693b908660798e52", fold_words),
    ("9125c0e66a52dafe", "@gbuffer:fast"): ("fa34b853ff2f0a89", material_pairs),
    ("928ad5c102e2d123", "@gbuffer:fast"): ("9267e49b281538e8", material_pairs),
    ("93ad16d769ca5632", "@gbuffer:fast"): ("a80b11c5d0801a2a", fold_words),
    ("941d0e08a4987281", "@gbuffer:fast"): ("d2fa538ee2c780d3", fold_words),
    ("95ca73234ee6203d", "@gbuffer:fast"): ("1393f03ca67aac8f", fold_decal_mask),
    ("963c87b93bd5bf29", "@gbuffer:fast"): ("6064faedc137415c", fold_pairs),
    ("969cd47ab2ee0b90", "@gbuffer:fast"): ("d8d05fc875de8863", fold_loads),
    ("97bb28ce9b24921b", "@gbuffer:fast"): ("f97c11d0744ecfe6", fold_pairs),
    ("985c852d9936fcdd", "@gbuffer:fast"): ("fd81459472ace92d", fold_words),
    ("98cf446c87c931d5", "@gbuffer:fast"): ("6de5d23f99a788f9", fold_decal_mask),
    ("9a14f99302997067", "@gbuffer:fast"): ("952795ec5f2d4a31", fold_decal_mask),
    ("9c0fdfcb83348ebd", "@gbuffer:fast"): ("ea45f6f8af3c4067", fold_pairs),
    ("9c7c53ef57541fcb", "@gbuffer:fast"): ("d5bb3a264a9b3c5c", material_pairs),
    ("9ea3502290038991", "@gbuffer:fast"): ("c41166cb4eaa6826", fold_words),
    ("9eae3483abad45e3", "@gbuffer:fast"): ("2d8bf713c4e35a96", fold_loads),
    ("a00dccd80e57cd99", "@gbuffer:fast"): ("a835e6d0a1c28ce2", fold_decal_mask),
    ("a019560463fe95dc", "@gbuffer:fast"): ("096fa3c9cbbbf769", material_pairs),
    ("a08db7ac410a8dd8", "@gbuffer:fast"): ("9043a07355bad0dc", fold_words),
    ("a17bcd4cbab3fc43", "@gbuffer:fast"): ("6b836a66a1ce4f88", fold_words),
    ("a1de844f05b226ff", "@gbuffer:fast"): ("650188ea5d147d27", fold_words),
    ("a1ec332f048c8ba1", "@gbuffer:fast"): ("6249eea59097449b", fold_words),
    ("a305767f98abf02a", "@gbuffer:fast"): ("91af26e609ac65c2", fold_words),
    ("a35da980cc69aaa1", "@gbuffer:fast"): ("90dfcdf148e98b31", fold_loads),
    ("a4203df302d43c9c", "@gbuffer:fast"): ("31ae702d2b62516e", fold_decal_mask),
    ("a50dfb96d83ffeee", "@gbuffer:fast"): ("d6247ddf8bd09352", material_pairs),
    ("a59f5c4add7c1405", "@gbuffer:fast"): ("98189fdcff5b1de2", fold_words),
    ("a6a3b7cf544de68b", "@gbuffer:fast"): ("83b8ead41b08278b", fold_pairs),
    ("a6d69ae2b8fc9a8f", "@gbuffer:fast"): ("ce71e3aab322f3f5", fold_words),
    ("a72f248881013498", "@gbuffer:fast"): ("f1fe310f611c397a", fold_words),
    ("a7da283c0b69e68e", "@gbuffer:fast"): ("4f1f856579dd7401", fold_loads),
    ("a96b1aa52becc3e1", "@gbuffer:fast"): ("fb0abaaaecb4c2c1", fold_loads),
    ("a9795fc1eeb65d0a", "@gbuffer:fast"): ("8fdcc8f0a896e15c", fold_decal_mask),
    ("aa1728e87f893f59", "@gbuffer:fast"): ("3c7ea89126142944", fold_decal_mask),
    ("ab20d5563e991a4b", "@gbuffer:fast"): ("e7f8e5dae46dd4e8", fold_loads),
    ("abdc70878e488305", "@gbuffer:fast"): ("dfccbfbfffa74bee", material_pairs),
    ("ac18715cf30fbc0f", "@gbuffer:fast"): ("ca844a9cdae8005f", fold_words),
    ("ada9dbf5d5e04ed6", "@gbuffer:fast"): ("0db268483b6d4d58", fold_decal_mask),
    ("adc8df951532607a", "@gbuffer:fast"): ("74990aad3f980408", fold_words),
    ("ae5cace5146a0607", "@gbuffer:fast"): ("f109f3a0b94b145a", fold_loads),
    ("b0cabe6c4b736f47", "@gbuffer:fast"): ("9c88b4a126c09c6d", fold_words),
    ("b166a2fbe0326916", "@gbuffer:fast"): ("7f8733f06530acbd", fold_decal_mask),
    ("b20eb03f6397f2aa", "@gbuffer:fast"): ("2d8bf713c4e35a96", fold_loads),
    ("b275ebec25deb627", "@gbuffer:fast"): ("c789e97af44dda5b", fold_words),
    ("b2d348506a6ca91b", "@gbuffer:fast"): ("29fcc261c1a9e20b", fold_words),
    ("b380f397cb3f657e", "@gbuffer:fast"): ("dac6fc89ca094b86", material_pairs),
    ("b3f08923936409db", "@gbuffer:fast"): ("e4955c7e852bb23b", material_pairs),
    ("b661f9635764e43c", "@gbuffer:fast"): ("931613c7b21355ea", fold_loads),
    ("b7766aa56a5f303d", "@gbuffer:fast"): ("d62872ae95abb8fb", fold_words),
    ("b7ae0df4ea66f95d", "@gbuffer:fast"): ("b46057e3a996c415", fold_loads),
    ("b7d6ac7850de9160", "@gbuffer:fast"): ("f83e20d19853580d", fold_words),
    ("b7d757fb260752ca", "@gbuffer:fast"): ("7f5bf1fd5f02786c", fold_decal_mask),
    ("b80a7608fcb1bc9d", "@gbuffer:fast"): ("36818993707f8912", fold_words),
    ("b8808af05cecfb6c", "@gbuffer:fast"): ("3d52f9a3050a17c8", fold_decal_mask),
    ("b8f72eb930d55793", "@gbuffer:fast"): ("ad58b81747c097c0", fold_loads),
    ("b94d52c6bd39943c", "@gbuffer:fast"): ("a2aa5dd60545c2b9", fold_words),
    ("ba446cd2de8dc2e3", "@gbuffer:fast"): ("9a8c9cc7b65c8e95", fold_words),
    ("ba6c5bac169ec08c", "@gbuffer:fast"): ("78103a6fa32403d2", fold_words),
    ("bb4b0ff70147e717", "@gbuffer:fast"): ("50f576d8bd795340", fold_words),
    ("bc13a83f0c937196", "@gbuffer:fast"): ("987b26c56c421fcb", fold_decal_mask),
    ("bd24573af7f46d4c", "@gbuffer:fast"): ("c406a1ce0e90b72e", fold_words),
    ("bd47a6acc5978eca", "@gbuffer:fast"): ("fcf9aad13fa8ff18", fold_loads),
    ("bd5f6775113719a3", "@gbuffer:fast"): ("538c8f72f92f8b0e", fold_words),
    ("be073f11280163b6", "@gbuffer:fast"): ("cc61a1dabacf3504", fold_pairs),
    ("bec8a1feae172acb", "@gbuffer:fast"): ("70d44302bf2f447b", fold_pairs),
    ("bff8460a8e0472dc", "@gbuffer:fast"): ("42a28f0554d48d76", material_pairs),
    ("c029a908f3663d86", "@gbuffer:fast"): ("d1c8208311d3fcf7", fold_decal_mask),
    ("c07e2dafe344a737", "@gbuffer:fast"): ("a491dc9b2cd49c14", material_pairs),
    ("c15fe04c7fce2aad", "@gbuffer:fast"): ("06f28ad1280b6546", fold_loads),
    ("c281a526e0fb7a73", "@gbuffer:fast"): ("b53a5d1509e8a568", fold_words),
    ("c30374864d80d941", "@gbuffer:fast"): ("eaea86841cef804d", material_pairs),
    ("c4cfccb1d2070a1b", "@gbuffer:fast"): ("0450815a8eda65a4", material_pairs),
    ("c5b606e5675e491b", "@gbuffer:fast"): ("bc3d0e8d57bfd5f7", fold_loads),
    ("c5e1d1cb77003015", "@gbuffer:fast"): ("c36e8ce8e8689b94", fold_pairs),
    ("c6b40bb7fc7426e8", "@gbuffer:fast"): ("b33050765c4f6cc5", fold_words),
    ("c74e91e2551681aa", "@gbuffer:fast"): ("fa00ce4f40fe41c5", fold_loads),
    ("c8b4be43424f64a4", "@gbuffer:fast"): ("c4f181b5d5942a6c", fold_words),
    ("cce4244db8615c42", "@gbuffer:fast"): ("0ab075556dec05ec", material_pairs),
    ("ce07ca32ca760320", "@gbuffer:fast"): ("d5fa80694aa1d5c3", fold_loads),
    ("cea0423379bff759", "@gbuffer:fast"): ("9725b1f9717eedd7", fold_words),
    ("cf17288cd7df6007", "@gbuffer:fast"): ("c72fd2234d801440", material_pairs),
    ("cf9d6824ab3535bd", "@gbuffer:fast"): ("4ce0c0ec7bcc533d", fold_words),
    ("cfd2061c909a9203", "@gbuffer:fast"): ("eb98e4bfa9e1bb29", fold_words),
    ("d110a9014f67a1ca", "@gbuffer:fast"): ("d085780845f49594", fold_loads),
    ("d17306ead9f69717", "@gbuffer:fast"): ("1af793c41238ddec", fold_loads),
    ("d1c29ff210833836", "@gbuffer:fast"): ("65360b8e82a6dbbd", fold_decal_mask),
    ("d26791484ff359e8", "@gbuffer:fast"): ("4486dc7872517382", fold_loads),
    ("d3afab7e6f51fb3c", "@gbuffer:fast"): ("c3e6f434f61f2173", fold_decal_mask),
    ("d3c0dbed6e4fa3bc", "@gbuffer:fast"): ("4c04b464628e3ad0", fold_words),
    ("d7187d3f332795b4", "@gbuffer:fast"): ("089fc790bc5b111c", fold_decal_mask),
    ("d72a7f1cef840113", "@gbuffer:fast"): ("bd2514aa33dda6fe", material_pairs),
    ("d8d3cd7d3bf1ebad", "@gbuffer:fast"): ("4cd4ea523000f6a5", fold_words),
    ("d9ae251fdf4db845", "@gbuffer:fast"): ("bc658a5003887dd2", fold_loads),
    ("da2b3c0d147a0ed8", "@gbuffer:fast"): ("7153a979da52a916", material_pairs),
    ("dbf3bc05605ef1b0", "@gbuffer:fast"): ("714e4347ecc335dc", material_pairs),
    ("dc507680d64abed7", "@gbuffer:fast"): ("16ad4afaa1fc423f", fold_words),
    ("dd2af41eadec67de", "@gbuffer:fast"): ("6a9a27e12411d822", fold_words),
    ("dde383b0620bb90f", "@gbuffer:fast"): ("13921db707f2865c", fold_words),
    ("ddeedf0a82c302aa", "@gbuffer:fast"): ("c28448c33bebd516", material_pairs),
    ("de0f1f4ab72f3910", "@gbuffer:fast"): ("a4c929bb42a8e605", fold_words),
    ("deae18a186e264d6", "@gbuffer:fast"): ("73b9643a82df9957", fold_loads),
    ("e0cb48faad63247a", "@gbuffer:fast"): ("e8ee4dc6a7eb12d9", material_pairs),
    ("e1ab4ba786c668c6", "@gbuffer:fast"): ("53f3076b1f9cd093", fold_loads),
    ("e303bf87436cb180", "@gbuffer:fast"): ("d96e51e04d5e86ac", material_pairs),
    ("e308eaa42224f5f5", "@gbuffer:fast"): ("875c562a8207d03c", fold_pairs),
    ("e36123721f369a85", "@gbuffer:fast"): ("b82322ab43867b2d", fold_words),
    ("e37203354bbd9039", "@gbuffer:fast"): ("6a9df4fe1a15858d", fold_loads),
    ("e3f0bad2ed290a5b", "@gbuffer:fast"): ("75d3b3381326380b", fold_pairs),
    ("e437cf8ed223f362", "@gbuffer:fast"): ("b7cfc6a69a8f1d80", material_pairs),
    ("e52867316aa4df7a", "@gbuffer:fast"): ("69a3d4918dc50956", fold_words),
    ("e53a8253f65e3d4e", "@gbuffer:fast"): ("9643b1c2d1bed97d", material_pairs),
    ("e54a0becd9826726", "@gbuffer:fast"): ("893c944946126037", fold_loads),
    ("e55be26225628b44", "@gbuffer:fast"): ("8831f8bba9ef36b6", early_material),
    ("e56c7b7a7e5e3a0a", "@gbuffer:fast"): ("1d92c73a995fce20", fold_loads),
    ("e697078fbf93c6c2", "@gbuffer:fast"): ("b648b60456d8b95a", fold_loads),
    ("e6a4f36a9d71f8a3", "@gbuffer:fast"): ("430d04e97c2baad4", fold_words),
    ("e7b55af87d1d568d", "@gbuffer:fast"): ("aed31df6b425c577", fold_loads),
    ("e7dcbc99133707b4", "@gbuffer:fast"): ("b553397b3b399bc5", fold_decal_mask),
    ("e8b9934e329dd74f", "@gbuffer:fast"): ("84bc97670436a4ca", fold_words),
    ("ea705794c428bb08", "@gbuffer:fast"): ("a23808d69df0c60f", fold_words),
    ("eae2f4b700200d7d", "@gbuffer:fast"): ("56c925e1ae6334e2", fold_loads),
    ("eb13c14d82ef9b9b", "@gbuffer:fast"): ("39c871b955958451", fold_pairs),
    ("eb51d68e680bfdc5", "@gbuffer:fast"): ("591787c9197652e0", fold_words),
    ("ebcc479f3a5d7116", "@gbuffer:fast"): ("95074cc6658fdd3a", fold_decal_mask),
    ("ed85d0616dfdc877", "@gbuffer:fast"): ("26459ba8a28131ee", material_pairs),
    ("ee542ca59f23ce34", "@gbuffer:fast"): ("c37632cbf13c9cff", material_pairs),
    ("eeab8657326102ff", "@gbuffer:fast"): ("0a84fad9ad3623ca", fold_decal_mask),
    ("ef9e813b5e89925c", "@gbuffer:fast"): ("1bd4ae6fda3f52f7", fold_loads),
    ("f00cfb05193cc3e8", "@gbuffer:fast"): ("e97e2744ce740fa4", material_pairs),
    ("f02f9330080280db", "@gbuffer:fast"): ("3bdb222c6de10379", fold_words),
    ("f089a9f80e10b0e6", "@gbuffer:fast"): ("70b987b18d1b08af", fold_loads),
    ("f2365afad3c6c771", "@gbuffer:fast"): ("30a8918b8c278910", material_pairs),
    ("f2566e6234fdea91", "@gbuffer:fast"): ("bb8550a92db8f385", material_pairs),
    ("f31c86d803e32949", "@gbuffer:fast"): ("5c4a519a9d02cb87", fold_loads),
    ("f4dd7ecd085779d6", "@gbuffer:fast"): ("5f2adfb587ac6854", fold_decal_mask),
    ("f6594c900c994522", "@gbuffer:fast"): ("a04501b4a9a2f861", fold_words),
    ("f67c630f911b0719", "@gbuffer:fast"): ("cca7aab2410aa5dd", fold_words),
    ("f71d656a7df59e99", "@gbuffer:fast"): ("a71307ae00ba2cf8", material_pairs),
    ("f8cd194ea9aa19b2", "@gbuffer:fast"): ("859765df20b9c48d", fold_loads),
    ("f9ecf57f920039eb", "@gbuffer:fast"): ("33cb7e5ba7f21230", fold_words),
    ("fb2a3894f81dff00", "@gbuffer:fast"): ("1b72a01e2aa60117", fold_words),
    ("fc03aeebcf666142", "@gbuffer:fast"): ("9ecc66f62c69aa8f", fold_decal_mask),
    ("fcc4e3ab9b0d5f96", "@gbuffer:fast"): ("c89bf036ef1b9d52", material_pairs),
    ("fd483af9e009c019", "@gbuffer:fast"): ("14fe00f5e561ea4c", fold_words),
    ("fd4bd6e216e1302b", "@gbuffer:fast"): ("924b4eb748a23b18", fold_decal_mask),
    ("febe09b3e58b259e", "@gbuffer:fast"): ("db019540c86969e4", fold_decal_mask),
    ("ff73f4f4ed273197", "@gbuffer:fast"): ("0e38ada75c18dab2", material_pairs),
    ("ffa85a9e9e4c7ea3", "@gbuffer:fast"): ("c341a4c641104f58", fold_words),
})


def capture_limit(source):
    """Visit at most two local captures per lobe, retaining the sky fallback."""
    lines = source.copy()
    counts = set()
    for i, line in enumerate(source):
        match = re.fullmatch(r'( *)while \(!\(uint\((temp_\d+)\) >= (temp_\d+)\)\);', line)
        if not match:
            continue
        start = source.index(match[1] + 'do', 0, i)
        body = '\n'.join(source[start:i])
        if 'textureLod(samplerCubeArray(' not in body:
            continue
        if 'texelFetch(samplerBuffer(' not in body or not re.search(rf'{match[2]} = temp_\d+ \+ 1;', body):
            raise ValueError('Unexpected capture iteration')
        counts.add(match[3])
    if len(counts) != 1:
        raise ValueError('Missing shared capture count')
    count, = counts
    index, = [i for i, line in enumerate(source) if line.lstrip().startswith(count + ' = ')]
    lhs, rhs = source[index][:-1].split(' = ')
    fetch = re.match(r'min\(floatBitsToUint\((temp_\d+)\), ', rhs)
    if fetch and not any(s.lstrip().startswith(fetch[1] + ' = texelFetch(samplerBuffer(') for s in source[:index]):
        raise ValueError('Unexpected capture count fetch')
    if (not fetch and 'texelFetch(samplerBuffer(' not in rhs) or not rhs.endswith('.data[0].y))'):
        raise ValueError('Unexpected capture list')
    lines[index] = f'{lhs} = min({rhs}, 2u);'
    return lines


def capture_loads(source):
    return volume_loads(capture_limit(source))


def glass_capture_limit(source):
    """Read the current light directly instead of prefetching past the list."""
    lines = capture_limit(source)
    loop = lines.index('        do')
    end = lines.index('        while (true);', loop)
    fetch, = [i for i in range(loop - 12, loop) if 'floatBitsToInt(texelFetch(samplerBuffer(' in lines[i]]
    name = lines[fetch].split()[0]
    prefetch, = [i for i in range(loop, end) if lines[i].lstrip().startswith(name + ' = ')]
    match = re.search(r' \+ (temp_\d+)\)\.x\);$', lines[prefetch])
    if not match or lines[prefetch].strip().replace(' + ' + match[1], '') != lines[fetch].strip():
        raise ValueError('Unexpected light prefetch')
    counter, = [s.split()[2] for s in lines[loop:prefetch] if s.strip().startswith(match[1] + ' = ') and s.endswith(' + 1;')]
    read, = [i for i in range(loop, prefetch) if lines[i].endswith(' = ' + name + ';')]
    copy, = [i for i in range(loop, prefetch) if lines[i].lstrip().startswith(counter + ' = ')]
    if ' * 6;' not in '\n'.join(lines[max(copy, read) + 1:prefetch]):
        raise ValueError('Unexpected light stride')
    lines[read] = lines[prefetch].replace(name + ' = ', lines[read].split()[0] + ' = ').replace(' + ' + match[1] + ')', ' + ' + counter + ')')
    if copy > read:
        lines[read], lines[copy] = lines[copy], lines[read]
    del lines[prefetch], lines[fetch]
    return lines


def glass_capture_loads(source):
    """Schedule material loads after replacing the light-list prefetch."""
    return volume_loads(glass_capture_limit(source))


def trace_steps(source):
    """Shorten the long trace by two four-tap batches, rescaling its stride."""
    lines = source.copy()
    index, = [i for i, s in enumerate(lines) if s.endswith((' ? 24 : 8);', ' ? 12 : 24);'))]
    count = lines[index].split()[0]
    if not any(f'1.0 / float({count})' in s for s in lines) or not any(
            s.endswith(f'>= {count}));') for s in lines):
        raise ValueError('Unexpected screen trace stride')
    lines[index] = lines[index].replace(' ? 24 :', ' ? 16 :').replace(': 24);', ': 16);')
    return lines


def march_steps(source):
    """Scale the shared sample count before both stride and termination tests."""
    lines = source.copy()
    text = '\n'.join(lines)
    if 'textureGrad(sampler2D(' in text:
        index, = [i for i, s in enumerate(lines) if ' = fma(clamp(0.0 + abs(' in s and ') + 1.0, ' in s]
        count = lines[index].split()[0]
        if f'floor({count}) + 2.0' not in text or f'1.0 / {count};' not in text:
            raise ValueError('Unexpected height trace')
        limit = '16.0'
    else:
        count, = re.findall(r' = 1.0 / floor\((temp_\d+)\);', text)
        index, = [i for i, s in enumerate(lines) if s.lstrip().startswith(count + ' = fma(clamp(')]
        if f' * floor({count}) * (1.0 / {count})' not in text or f' < {count})' not in text:
            raise ValueError('Unexpected integration interval')
        limit = f'max(2.0, {count} * 0.75)'
    indent = lines[index].split(count)[0]
    lines.insert(index + 1, f'{indent}{count} = min({count}, {limit});')
    return lines


def cloud_steps(source):
    """Use at most four normalized steps for the nested cloud shadow march."""
    lines = source.copy()
    index, = [i for i, s in enumerate(lines) if ' = 1.0 / float(floatBitsToInt(' in s and s.endswith('.data[3].w));')]
    step = lines[index].split()[0]
    expr = lines[index].split(' = ')[1][:-1]
    lines[index + 1:] = [s.replace(f' = {expr} + ', f' = {step} + ') for s in lines[index + 1:]]
    if not any(f'{step} <= 1.0' in line for line in lines) or not any(
            f' = {step} + ' in line for line in lines):
        raise ValueError('Unexpected cloud step')
    lines[index] = lines[index].replace('float(floatBitsToInt(', 'float(min(4, floatBitsToInt(')[:-1] + ');'
    return lines


def capture_counters(source):
    """Collapse the two counter-only loops with invariant early exits."""
    lines = source.copy()
    starts = [i for i, line in enumerate(source) if line.strip() == 'do']
    if len(starts) != 2:
        raise ValueError('Expected two counter loops')
    for i in reversed(starts):
        body = [s.strip() for s in source[i:i + 14]]
        if body[11].startswith('while ') and body[5:8] == ['{', 'break;', '}']:
            # These variants never export the count or test result.
            names = {s.split()[0] for s in body[:12] if ' = ' in s}
            if (len(names) != 4 or any(re.search(rf'\b{name}\b', '\n'.join(source[i + 14:])) for name in names)
                    or not all(re.fullmatch(r'temp_\d+ = [!()temp_0-9 .<+]+;', s) for s in body[:12] if ' = ' in s)):
                raise ValueError('Unexpected live counter')
            del lines[i - 1:i + 12]
            continue
        end = re.fullmatch(r'while \(!\(uint\((temp_\d+)\) >= (temp_\d+)\)\);', body[13])
        if not end or body[6:9] != ['{', 'break;', '}']:
            raise ValueError('Unexpected counter limit')
        curr, _, prev = body[2][:-1].split()
        result = body[3].split()[0]
        flag, test = body[4][:-1].split(' = ')
        if (source[i - 1].strip() != f'{prev} = 0;' or body[3] != f'{result} = intBitsToFloat({curr});' or
                body[5] != f'if ({flag})' or not re.fullmatch(r'!\(!\(temp_\d+ < 0\.00100000005\)\)', test) or
                body[9:12] != [f'{end[1]} = {curr} + 1;', f'{prev} = {end[1]};',
                              f'{result} = intBitsToFloat({end[1]});'] or
                source[i + 15].strip() != f'{flag} = false;'):
            raise ValueError('Unexpected counter data flow')
        # A do-while executes once even for an empty list.
        lines[i - 1:i + 14] = [source[i][:-2] + f'{result} = uintBitsToFloat({test} ? 0u : max(1u, {end[2]}));']
    return lines


def filter_rows(source):
    """Stream the first 18 paired taps, leaving the exported tail samples intact."""
    start = source.index('        do')
    stop = source.index('        while (!(!(temp_104 <= 10.0)));')
    if sum('texture(' in s for s in source[start:stop]) != 42:
        raise ValueError('Unexpected filter width')
    first = next(i for i in range(start, stop) if 'temp_43 = texture(' in source[i])
    tail = next(i for i in range(first, stop) if 'temp_91 = fma(' in source[i])
    sums = []
    lines = source.copy()
    for i in range(tail, stop):
        if lines[i].count(' + ') < 20:
            continue
        lhs, rhs = lines[i][:-1].split(' = ')
        prefix, _, terms = rhs.rpartition(' + (')
        parts = terms.rstrip(')').split(' + ')
        if len(parts) != 21:
            raise ValueError('Unexpected filter sum')
        sums.append((lhs.strip(), parts[0], parts[1]))
        rest = ' + '.join([lhs.strip(), *parts[-2:]])
        lines[i] = lhs + ' = ' + (f'{prefix} + ({rest})' if prefix else rest) + ';'
    if len(sums) != 6:
        raise ValueError('Unexpected filter channels')
    body = [f'            {name} = {tap} + {seed};' for name, tap, seed in sums]
    body += ['            for (int row = -9; row <= 7; ++row)', '            {',
             '    ' + source[first - 4].replace('-9.0', 'float(row)'),
             '    ' + source[first], '    ' + source[first + 1]]
    for name, tap, _ in sums:
        sample = tap.replace('temp_41.', 'temp_43.').replace('temp_42.', 'temp_44.')
        body.append(f'                {name} = {name} + {sample};')
    body.append('            }')
    if 'float(row)' not in '\n'.join(body):
        raise ValueError('Unexpected filter coordinate')
    return lines[:first] + body + lines[tail:]


def filter_stride(source):
    """Sample alternate columns including the center and both edges of the box."""
    lines = filter_rows(source)
    # The divider accumulates the number of actual taps, not the box area.
    start = lines.index('        do')
    end = lines.index('        while (!(!(temp_104 <= 10.0)));')
    if '        temp_18 = -10.0;' not in lines[:start] or not any(
            s.strip() == 'temp_105 = temp_36 + 21.0;' for s in lines[start:end]):
        raise ValueError('Unexpected box normalization')
    i = lines.index('            temp_104 = temp_29 + 1.0;', start, end)
    lines[i] = lines[i].replace(' + 1.0;', ' + 2.0;')
    return lines


# Reflection capture lists and screen-space raymarch variants.
RULES.update({
    ("01a52289dedb4716", "@reflect:lite"): ("7d53eab4be6bcaee", march_steps),
    ("047fafa60a328a88", "@reflect:lite"): ("b79824d188e8c99e", capture_limit),
    ("05068fb7b699513e", "@reflect:lite"): ("448892d9108855fb", capture_limit),
    ("07a72387f4d7524f", "@reflect:lite"): ("82f95442443db22d", capture_loads),
    ("0830af137d653f88", "@reflect:lite"): ("6bb631487c830231", capture_limit),
    ("08496630218dae5d", "@reflect:lite"): ("1ca893b2d38052fc", capture_loads),
    ("09f0577bac601b1c", "@reflect:lite"): ("b3d4f7c81b0e0750", capture_limit),
    ("0bfafe428feaaaec", "@reflect:lite"): ("c4519ca759bdba09", capture_limit),
    ("0d5530d32953aa7b", "@reflect:lite"): ("f3ba089ff61c40fe", volume_loads),
    ("0d754d751e06c4b3", "@reflect:lite"): ("b91d6b13b9cac542", capture_limit),
    ("10c4f4ca130eb7f7", "@reflect:lite"): ("6aa90f51395b2ab1", march_steps),
    ("10cd10650c8a7553", "@reflect:lite"): ("586ad7b841fc23d4", march_steps),
    ("10ec521ab0e50a09", "@reflect:lite"): ("1eda87ade508e0ca", march_steps),
    ("12ba49f69cb78df4", "@reflect:lite"): ("5701d612a1c46757", volume_loads),
    ("1355e4d861d994b0", "@reflect:lite"): ("72b417e466e99707", volume_loads),
    ("144fe0cf9b76ce91", "@reflect:lite"): ("71127570d048a657", capture_limit),
    ("16cae7f3bf2ddad7", "@trans:fast"): ("90559c5e13b2f509", capture_loads),
    ("184664ee11409c5f", "@reflect:lite"): ("c1f3296a11fe0f27", capture_loads),
    ("1954c35d4789e5da", "@trans:fast"): ("17670578ccd6cf2b", capture_limit),
    ("196a0ea7ee49276c", "@reflect:lite"): ("0616e30966d0cf45", march_steps),
    ("1ad9cc52d4c0bce5", "@trans:fast"): ("825d67006569332f", capture_loads),
    ("1b155e2e6b17050c", "@reflect:lite"): ("7a6689e267060200", trace_steps),
    ("1b54fe37112361a1", "@reflect:lite"): ("861d2512a03c503b", capture_limit),
    ("1b7e13a9c3ac64f9", "@reflect:lite"): ("e8582fcb5f160e31", capture_loads),
    ("1b8fef878fa5cc99", "@trans:fast"): ("860ec14e7ebfd31c", glass_capture_limit),
    ("1d3c7a19c320c139", "@reflect:lite"): ("c6fa8f8f8b0e76d5", capture_limit),
    ("1db4734422c3b26b", "@reflect:lite"): ("b77b63a2bf0ee5ad", march_steps),
    ("1de06762ba7cba8e", "@reflect:lite"): ("df68d4bb67741ad8", march_steps),
    ("1e88103cb954fd5f", "@reflect:lite"): ("47316ea8c0a960fd", capture_loads),
    ("1e9fd69d75989c68", "@reflect:lite"): ("358bfe7504fe1244", volume_loads),
    ("1f64ec8c2645f11a", "@reflect:lite"): ("17dd53d159ff391e", capture_limit),
    ("1ff4a16d1ef33949", "@reflect:lite"): ("85d21858a811f057", march_steps),
    ("1ffa00ed22381d54", "@reflect:lite"): ("4703b28c4cae813e", filter_stride),
    ("201fe2d7422d52a8", "@trans:fast"): ("fab4243abac014c6", capture_limit),
    ("230092ad53406895", "@reflect:lite"): ("597bf5b4f9059bb9", march_steps),
    ("237ef6d1e2b2785b", "@reflect:lite"): ("757d86999d3411df", march_steps),
    ("245eafdca61edd42", "@reflect:lite"): ("0bc32406b6fa8c14", capture_limit),
    ("253fe6f14ec8d6fe", "@reflect:lite"): ("b731f3085b5d0cf7", march_steps),
    ("25775113c15eea6a", "@reflect:lite"): ("239c43d3b7f71d83", capture_limit),
    ("2718f30f34dde1b7", "@reflect:lite"): ("ac7b29a3adfc4d5b", march_steps),
    ("28524adec3fb816a", "@reflect:lite"): ("2b05069ba7e2c173", capture_limit),
    ("293a28b50815d0d2", "@reflect:lite"): ("93e87ceb51832e49", capture_limit),
    ("297c6195c6cd091c", "@reflect:lite"): ("6ba8396c2abcc246", capture_loads),
    ("29cd55ea92217b03", "@reflect:lite"): ("d8493269d663b046", capture_loads),
    ("2a49528a2cb4fd2f", "@reflect:lite"): ("3316395ff1363f6b", volume_loads),
    ("2ae9fd99947d3bec", "@reflect:lite"): ("22d32dc2035a6e77", march_steps),
    ("2b4875db95b8aee9", "@reflect:lite"): ("ddbc1dd4f39581bb", capture_limit),
    ("2cab311b0869e9fe", "@reflect:lite"): ("336852975ca53544", capture_loads),
    ("2fb41d173ce2dfe1", "@reflect:lite"): ("239c43d3b7f71d83", capture_limit),
    ("3234f5f096ceba7c", "@reflect:lite"): ("3248a84de0d8d429", capture_limit),
    ("3496ed2f4cae60c0", "@reflect:lite"): ("21ab28c86ceba9a0", capture_limit),
    ("34b8ff330f2ce7a6", "@reflect:lite"): ("516d8fceb9c244a0", march_steps),
    ("34e5561e179ee7ee", "@reflect:lite"): ("1111249a0b8b2da2", march_steps),
    ("38b2d1d4ad4e958b", "@reflect:lite"): ("6887f989a864512b", capture_limit),
    ("38b3f64889973b9c", "@reflect:lite"): ("278960927f4a51d4", march_steps),
    ("393e386e509401aa", "@reflect:lite"): ("e9cb7a9831e15ec1", capture_loads),
    ("396e6ec6d4672a77", "@reflect:lite"): ("90ee9277d71ed5ec", capture_loads),
    ("3a9e3c608f4aa918", "@reflect:lite"): ("f4dd10a7027882b3", march_steps),
    ("3ae53ee2da54a15b", "@reflect:lite"): ("10eb9403c100e25c", capture_limit),
    ("3be72b55178ab234", "@reflect:lite"): ("da3e99f0e93903b2", march_steps),
    ("3d074062f2a16495", "@reflect:lite"): ("db2832c7311686a6", volume_loads),
    ("3d210132093ee7a0", "@reflect:lite"): ("034101469aef8427", capture_limit),
    ("3eaccbce6dba640a", "@reflect:lite"): ("87955bbb8fe2ed58", capture_limit),
    ("40e7e1da35a8bba6", "@reflect:lite"): ("241fdd00afefddef", march_steps),
    ("42f83c8c11a4e256", "@reflect:lite"): ("98d3ed322269867a", capture_limit),
    ("430a91721ce53823", "@reflect:lite"): ("023fa350b2e6459b", capture_limit),
    ("43dd35c055a7d744", "@reflect:lite"): ("03fea888e5bcbe0c", capture_limit),
    ("45edd96d43b78350", "@reflect:lite"): ("6bf60d42f5c9306b", march_steps),
    ("47f23da2e2d5003e", "@reflect:lite"): ("cc78dc46b861ed84", march_steps),
    ("485ab4538b553b23", "@reflect:lite"): ("45d08a709da09a2f", march_steps),
    ("4b1f490fa0067ebf", "@reflect:lite"): ("e5422884abc79152", march_steps),
    ("4c20b5d6275eddcc", "@reflect:lite"): ("204c67c042442ea2", capture_limit),
    ("4cb9d7e2e89aa8a9", "@reflect:lite"): ("b3c5ea84f7ee7eef", capture_loads),
    ("4cfa80c19b93bdfa", "@reflect:lite"): ("32818af951be45b8", capture_limit),
    ("4d1b29f8c773cdde", "@reflect:lite"): ("42b93f58bcf5c2ce", trace_steps),
    ("4ec85dd1bb1042c1", "@reflect:lite"): ("82c90a7137782e58", capture_limit),
    ("4f0604df9877d1e5", "@reflect:lite"): ("6f3fdcf4f7baa3dd", capture_limit),
    ("51c7813050f9120b", "@trans:fast"): ("bf4d95accaa4ac69", capture_loads),
    ("534a24d71f0a9b4d", "@reflect:lite"): ("8b7ef942fa9bc703", capture_loads),
    ("552442f6d86efe47", "@trans:fast"): ("022d9c76c913f025", glass_capture_limit),
    ("596ee2de9c7a63a6", "@reflect:lite"): ("7d50304d4224069e", capture_loads),
    ("5ad0fa0a38a73313", "@reflect:lite"): ("ddbc1dd4f39581bb", capture_limit),
    ("5ad96e8677053c43", "@reflect:lite"): ("d1d0a1430ff4d263", march_steps),
    ("5b34d11f2bf482d2", "@reflect:lite"): ("03fea888e5bcbe0c", capture_limit),
    ("5ded793fc172c6cb", "@reflect:lite"): ("7b5fe7074ec757cc", capture_loads),
    ("5f1a87ff780a93f9", "@trans:fast"): ("055aab845dea3e45", capture_limit),
    ("608f192e84d9cc6b", "@reflect:lite"): ("2c5b19a3b4ec2fda", volume_loads),
    ("64a17600502ca9fa", "@reflect:lite"): ("d04d9526ec57e369", capture_limit),
    ("666a614b8eac063f", "@reflect:lite"): ("d1c95a72e6b450a4", march_steps),
    ("66c4f1f2f8144121", "@reflect:lite"): ("d7e7b3281d3c7bfe", capture_limit),
    ("6779e7f7e4a9e124", "@reflect:lite"): ("927facafefe4c44a", march_steps),
    ("67e412e3eafa640f", "@trans:fast"): ("58ecbd8c224f94d6", capture_loads),
    ("68cd708be8df3441", "@trans:fast"): ("c7917bae1210a52c", capture_loads),
    ("698ba924da321063", "@trans:fast"): ("4df4661ed3538cf9", capture_limit),
    ("6aa0a09b4fa5e625", "@reflect:lite"): ("562a6f91226bd096", march_steps),
    ("6b60211dd92e0d5a", "@trans:fast"): ("055aab845dea3e45", capture_limit),
    ("6c4ce758137bc985", "@reflect:lite"): ("a2e0d013cf460e4a", capture_counters),
    ("6cf365ecfeffc8eb", "@trans:fast"): ("c7917bae1210a52c", capture_loads),
    ("6d50553ed77ac760", "@reflect:lite"): ("9d45e2da1550efbb", march_steps),
    ("6d739d69a3dccb63", "@reflect:lite"): ("3d510f2a83ffcaf3", capture_counters),
    ("70a71054c952e1f1", "@reflect:lite"): ("0451cac8c55abdc1", capture_loads),
    ("70ae0c74853472d7", "@reflect:lite"): ("36cf09a804eb80b9", march_steps),
    ("70da0fb2023a0129", "@reflect:lite"): ("5351961cb248c346", capture_limit),
    ("7471a33872cdc2b2", "@reflect:lite"): ("e631ce65f81f8921", march_steps),
    ("749113a48912adc0", "@reflect:lite"): ("e262acf96a62f93a", cloud_steps),
    ("759778c7149553b7", "@trans:fast"): ("4d1de39309ab3c2d", glass_capture_limit),
    ("7738686cf135e572", "@trans:fast"): ("faa75231c61c6e88", glass_capture_limit),
    ("77cbc47a391ba5c9", "@reflect:lite"): ("5e95de070e7a9e22", capture_limit),
    ("77e22788aad1c45d", "@reflect:lite"): ("a8bc41226117772a", capture_loads),
    ("79799ddbd9c6ab4a", "@reflect:lite"): ("cb77ea4f681ad819", march_steps),
    ("7abd1eb6a7f7d290", "@reflect:lite"): ("34c19338f84113c6", capture_limit),
    ("7bbb83bd70c07661", "@reflect:lite"): ("0cffb8be4b552363", march_steps),
    ("7c26c72fd4045659", "@trans:fast"): ("faa75231c61c6e88", glass_capture_limit),
    ("7e7ea9183e3d42d4", "@reflect:lite"): ("45fb6c4fc052be28", capture_loads),
    ("7ede3d01d082e939", "@trans:fast"): ("58ecbd8c224f94d6", capture_loads),
    ("7ff07bf1fc13ef37", "@reflect:lite"): ("17134cb3ed382bc2", capture_limit),
    ("807463075d56fd1b", "@reflect:lite"): ("d622fdc5e0f2c283", march_steps),
    ("84f68aa700d41843", "@reflect:lite"): ("a15de7d21bb8ca7e", capture_limit),
    ("853402ecfc66a832", "@reflect:lite"): ("60823f408ebc156d", capture_limit),
    ("860e92d14b082113", "@reflect:lite"): ("16dbf871ca926023", capture_loads),
    ("8648dcf288386afc", "@reflect:lite"): ("6d5d51d87af9e380", capture_limit),
    ("88ad1fd88176e574", "@reflect:lite"): ("c31c3c8ee300fdfd", march_steps),
    ("89112409e5e9f1eb", "@trans:fast"): ("28f488ec3ea6ff01", capture_loads),
    ("8bf15218dd6036d7", "@reflect:lite"): ("9a588b574b06b975", capture_loads),
    ("8c282d3a8652197e", "@reflect:lite"): ("aeed45051b9f7741", capture_loads),
    ("8da8dcc13fea3543", "@reflect:lite"): ("3e0e586f444af9f7", capture_loads),
    ("8dd254399810c8a4", "@reflect:lite"): ("8be9107ef02eac2a", cloud_steps),
    ("8df8b34008f8d6f1", "@reflect:lite"): ("6d3a03e7436b0289", capture_limit),
    ("8e03f0ee9dff0fb6", "@reflect:lite"): ("8e6bc1d6a5f38bb2", capture_counters),
    ("8f27ed630a6c5270", "@reflect:lite"): ("1589c6af1cfb8422", capture_counters),
    ("8f728ac7ae30b5cc", "@reflect:lite"): ("8653e8b3de334b61", capture_limit),
    ("92a245b577e883d6", "@reflect:lite"): ("dc0f1738fd906bad", capture_limit),
    ("95e2b1249043100f", "@trans:fast"): ("5d5c1b98a1d2d62c", capture_loads),
    ("95e3bb2bd0370b79", "@reflect:lite"): ("67e434e08e21fa47", capture_loads),
    ("98c1161460402e39", "@trans:fast"): ("17670578ccd6cf2b", capture_limit),
    ("98ece73b3064e30e", "@reflect:lite"): ("98ad166535aa9550", volume_loads),
    ("98ee43ee9aa49118", "@reflect:lite"): ("9567b1fda3d5e5f0", march_steps),
    ("99f1b3abde89666f", "@reflect:lite"): ("282ac7b5eb749f82", capture_limit),
    ("9dfb6ab17af1f03c", "@reflect:lite"): ("4163197ad398b275", capture_limit),
    ("9f0aeb0da6953bb5", "@trans:fast"): ("fab4243abac014c6", capture_limit),
    ("9fe6a8118fe23e35", "@reflect:lite"): ("ac9ac5421a84b916", capture_limit),
    ("a3c2bb61cd03f409", "@reflect:lite"): ("cda70980cef1d957", capture_loads),
    ("a4566b5f169b4aa3", "@reflect:lite"): ("473fda57a9514680", march_steps),
    ("a499e805f167d316", "@reflect:lite"): ("6c76a50500e6c5d5", capture_limit),
    ("a66b8a2d304e9ff6", "@reflect:lite"): ("4dddee4fe097fd95", march_steps),
    ("a6dc136100e01cdf", "@reflect:lite"): ("7b9027666f584792", capture_limit),
    ("a9861252110c7d5d", "@reflect:lite"): ("3a741d6ef3e961df", march_steps),
    ("a9a763838d7c9500", "@reflect:lite"): ("d1a9f9b6e3c23ebc", cloud_steps),
    ("adf6f8a8956cadc3", "@reflect:lite"): ("02d01e4fd02899d0", volume_loads),
    ("af192edb936378e3", "@reflect:lite"): ("dbb4e54bf19f008f", capture_loads),
    ("b0eb8ad0c037b41a", "@reflect:lite"): ("f700f16e7a32ae81", capture_limit),
    ("b109227894a3a8e3", "@reflect:lite"): ("c3ccf6fd1b6fc9fa", capture_limit),
    ("b480c15acaf3a146", "@reflect:lite"): ("b0a98343d2495ec6", capture_limit),
    ("b4a87d75428aff67", "@reflect:lite"): ("5e63f288a2051517", capture_limit),
    ("b57bd052a949bdc4", "@reflect:lite"): ("26f0dbf09d808b19", capture_loads),
    ("b72f5daab067355b", "@trans:fast"): ("747a64506a5da25e", capture_limit),
    ("b7321edb6fe23138", "@reflect:lite"): ("6599d1360c663757", capture_limit),
    ("b9e4e1a6abe31eb0", "@reflect:lite"): ("34304e89ee0bc85b", capture_loads),
    ("ba0335b094791f2e", "@reflect:lite"): ("781df1530b041289", capture_limit),
    ("bc3387b109af6b1b", "@trans:fast"): ("cd2ee5f6cb6ea54f", capture_loads),
    ("bd4ed72af691fcde", "@reflect:lite"): ("adeb908cd323d148", march_steps),
    ("bf28c76a7005678b", "@reflect:lite"): ("b6912b47bb9d38cc", capture_limit),
    ("bf346aef57b6f516", "@reflect:lite"): ("1d53001e93cb0117", march_steps),
    ("c0f841d850da5ae7", "@reflect:lite"): ("a7a8bcfb92a49293", volume_loads),
    ("c18d5035dc5cba35", "@trans:fast"): ("825d67006569332f", capture_loads),
    ("c4d25fe787f4fad8", "@reflect:lite"): ("05bfa836ca05df57", trace_steps),
    ("c4e452fbf05a254a", "@trans:fast"): ("4095c4b97e6427ba", capture_loads),
    ("c5b50dd9b2e218e1", "@reflect:lite"): ("264465b700cd5725", capture_limit),
    ("c5fb03ebfd830223", "@reflect:lite"): ("98067e6c3724ecb1", capture_loads),
    ("c83ef6e285375a9e", "@reflect:lite"): ("edf95297793f1740", volume_loads),
    ("c857345a2e6b439b", "@reflect:lite"): ("a33c3a30737e7de3", march_steps),
    ("c8b1f7f66534e7c1", "@reflect:lite"): ("7b5fe7074ec757cc", capture_loads),
    ("c9971e9cf1dc881c", "@reflect:lite"): ("aec0c643260d7c2f", capture_limit),
    ("caa7b21af4d7d832", "@reflect:lite"): ("dbe9cf198fafdb5a", capture_counters),
    ("cb473f03c1759743", "@reflect:lite"): ("2f977fc3f4bc1186", capture_limit),
    ("cc80fe2d9a2972d1", "@reflect:lite"): ("9cca66c6858b3a73", march_steps),
    ("ce37f090e54aae8b", "@reflect:lite"): ("37a68f4c615d867e", capture_loads),
    ("cfbf115dc9d4f7dc", "@reflect:lite"): ("aeed45051b9f7741", capture_loads),
    ("d008654e8ea32a13", "@reflect:lite"): ("9a588b574b06b975", capture_loads),
    ("d239b4be460fa134", "@reflect:lite"): ("14b9bc0ef98b6e06", capture_limit),
    ("d23c1037debca46f", "@reflect:lite"): ("cda70980cef1d957", capture_loads),
    ("d3d785e28e9415d6", "@reflect:lite"): ("57e9a9c5b9cc8181", march_steps),
    ("d465591b57091b58", "@reflect:lite"): ("0f9bb53ba759ca64", capture_limit),
    ("d702f48bfcdae0f3", "@reflect:lite"): ("f2ef9c255d4fac91", capture_counters),
    ("d74fb02b7e1509a3", "@reflect:lite"): ("5f3a53816f3da636", march_steps),
    ("d7837e26438dbda9", "@reflect:lite"): ("049cd34867fb0cda", capture_loads),
    ("d7d7c4fa01b1e60a", "@reflect:lite"): ("80418ae8c354a1a6", trace_steps),
    ("d7e3b6ebb3cdc22a", "@reflect:lite"): ("ed342a884ace78f1", capture_limit),
    ("d7e73b27f7e8de88", "@reflect:lite"): ("f136497b861f0068", capture_limit),
    ("d991c8a0486db7b0", "@reflect:lite"): ("f326b9518f2b2383", capture_loads),
    ("da7403c95ba374dd", "@reflect:lite"): ("a0ede19a8dab86b9", capture_limit),
    ("dc4a2c9e48eac906", "@reflect:lite"): ("b622232c82ca765d", capture_limit),
    ("dcd02d9f844ef6d3", "@trans:fast"): ("c556ffc1e0dd3d60", capture_limit),
    ("def37d17c859eb08", "@reflect:lite"): ("290bb86847f42ddf", capture_limit),
    ("df24d4fe165e9475", "@trans:fast"): ("860ec14e7ebfd31c", glass_capture_limit),
    ("df28fc3e18cec8cd", "@trans:fast"): ("92101a6020a0667d", capture_limit),
    ("dfb31b491d378824", "@reflect:lite"): ("9b89b29b41e81ed7", capture_limit),
    ("dfd7d5ab2a30332d", "@reflect:lite"): ("93915c4dd8c8f01b", capture_loads),
    ("e04d3ee7f6b996b6", "@reflect:lite"): ("3258dbb50fa5b450", capture_counters),
    ("e097dcbffde47740", "@trans:fast"): ("90559c5e13b2f509", capture_loads),
    ("e1e28fb2c217fbc4", "@reflect:lite"): ("0a68055fc8dbff2d", march_steps),
    ("e1e9bdb1564d41a4", "@reflect:lite"): ("a92acfb1cdc9e4ff", capture_limit),
    ("e20456d8367aae56", "@reflect:lite"): ("fa79f3ecf65783e0", capture_limit),
    ("e272effafdd0a30c", "@reflect:lite"): ("69bb05048c253a14", march_steps),
    ("e591379c478f3e45", "@reflect:lite"): ("b39da221e22150c5", capture_limit),
    ("e5e9bc12eca70279", "@reflect:lite"): ("b3e8b1151800b876", capture_limit),
    ("e5f4368f0e2e2a07", "@reflect:lite"): ("d723578eb82b2390", capture_limit),
    ("e737307b60c146f7", "@reflect:lite"): ("c51627ed60945b5c", capture_limit),
    ("e82c0165c0194501", "@reflect:lite"): ("824deb0e24087b6a", march_steps),
    ("e8c57e58e508551d", "@reflect:lite"): ("72d49fd12f77bf2a", volume_loads),
    ("e933a0d1568c107b", "@reflect:lite"): ("d90364f22bf2f746", capture_limit),
    ("e9f7b2d77098e1eb", "@reflect:lite"): ("18b097051247aa5b", capture_limit),
    ("ec1d9e4313347a76", "@reflect:lite"): ("6599d1360c663757", capture_limit),
    ("ecf49d0a640c3f7f", "@reflect:lite"): ("787aa6a771bd3328", capture_loads),
    ("ed5e16a1048244cb", "@trans:fast"): ("4df4661ed3538cf9", capture_limit),
    ("efa20060f1ef935d", "@reflect:lite"): ("75a1729fd59ef78f", capture_limit),
    ("f24ce07b7c42fd56", "@trans:fast"): ("3e801f2e258cb608", glass_capture_limit),
    ("f56834886285f002", "@reflect:lite"): ("d7e7b3281d3c7bfe", capture_limit),
    ("f7e5fb64b3e686af", "@reflect:lite"): ("ee2146cbd900ab88", capture_limit),
    ("f844d34e672adec3", "@reflect:lite"): ("5d9c50b850f452e9", capture_limit),
    ("f9249f927d589c57", "@reflect:lite"): ("a481ed8e4a6410ca", capture_loads),
    ("f97c62200766fb8e", "@reflect:lite"): ("efbb955415341304", capture_limit),
    ("fb4035c5b1f997cb", "@reflect:lite"): ("47316ea8c0a960fd", capture_loads),
    ("fcab7049370b30f8", "@trans:fast"): ("6888e64cffd056e7", capture_limit),
    ("fe908bb7a7fcbe6a", "@trans:fast"): ("4095c4b97e6427ba", capture_loads),
})

# Three-loop forward glass and cloud shadows.
RULES.update({
    ("00104510d959c3ba", "@trans:fast"): ("069da1c739339619", glass_capture_loads),
    ("00715678f702cad0", "@trans:fast"): ("d1cd57d1074fc2c3", glass_capture_limit),
    ("00c8bfb03eb7f5b8", "@trans:fast"): ("9370343ff915281a", glass_capture_limit),
    ("00d248e0049efe9a", "@trans:fast"): ("48b83e1567efc9c3", capture_limit),
    ("02c4d8167a522047", "@trans:fast"): ("740d0dab74eebbbf", glass_capture_limit),
    ("02f1f9c470fe51d9", "@trans:fast"): ("160dc5608a1a59cf", glass_capture_limit),
    ("0384c788548c7f81", "@trans:fast"): ("c76a170f29fb3017", glass_capture_limit),
    ("04ae91269990abc3", "@trans:fast"): ("53ba029d246ea60e", glass_capture_limit),
    ("05460f349136fe3c", "@trans:fast"): ("52e906000998f2fd", glass_capture_loads),
    ("0560b90f825223cc", "@trans:fast"): ("41a9353467ae4b66", glass_capture_limit),
    ("056c1345680f26eb", "@trans:fast"): ("209e76c4ba1f444d", glass_capture_loads),
    ("0595f645813f707d", "@trans:fast"): ("324949fa86af56cd", glass_capture_limit),
    ("06341f269aee57e1", "@trans:fast"): ("6f354c92a2f76653", glass_capture_loads),
    ("06f220e1198ab339", "@trans:fast"): ("06549ca103f8ce9d", glass_capture_limit),
    ("0707668223487a92", "@trans:fast"): ("9c1d4c66a83d7633", glass_capture_limit),
    ("08703ba48ff18ef0", "@trans:fast"): ("bbd302928f3e2023", capture_limit),
    ("08997c780ebdc9be", "@trans:fast"): ("fa44c319b0d981a5", glass_capture_limit),
    ("0904898f87880f2d", "@trans:fast"): ("0a486b5af63d7499", glass_capture_loads),
    ("0978481bb78e6d9c", "@trans:fast"): ("6952914a174412b3", glass_capture_limit),
    ("0a62b273062b9762", "@trans:fast"): ("9d60feeeba8e4536", glass_capture_limit),
    ("0ae2e5a78487d6d8", "@trans:fast"): ("29053b79504645f8", glass_capture_limit),
    ("0ae6e20ff2cffb56", "@trans:fast"): ("324949fa86af56cd", glass_capture_limit),
    ("0ae955d1581821f0", "@trans:fast"): ("594ca8304a7d1446", glass_capture_limit),
    ("0c3089527a84cabe", "@trans:fast"): ("9f7d01a8e271ff0e", glass_capture_limit),
    ("0c84eabd9838353f", "@trans:fast"): ("52e906000998f2fd", glass_capture_loads),
    ("0cfa52a25e3f9310", "@trans:fast"): ("58f22261f32dd1bf", glass_capture_limit),
    ("0d368e70914c05c9", "@trans:fast"): ("27ab11ad1fb116af", glass_capture_limit),
    ("0d645823f2b7ff43", "@trans:fast"): ("3360a714539441c6", glass_capture_limit),
    ("0e7cb85e94a666de", "@trans:fast"): ("bf3f9adbb8fa2996", glass_capture_limit),
    ("0eac1daf73ed6be2", "@trans:fast"): ("4d497b2b90bdbbb1", glass_capture_limit),
    ("0ee19c6689462056", "@trans:fast"): ("e9cb7816da4a2e34", glass_loop),
    ("0f3109a95532da15", "@trans:fast"): ("e5a6a21e00d94fe1", glass_capture_limit),
    ("0f81f82c982da965", "@trans:fast"): ("5c77c1786bbd0a2e", glass_capture_limit),
    ("0fea5efadd1ec967", "@trans:fast"): ("f8e40320b127c70c", glass_capture_limit),
    ("0fec1b2c4b85d377", "@trans:fast"): ("e9c8e9f28eb6aa82", glass_capture_limit),
    ("0fee5e71edb6eb95", "@trans:fast"): ("96ebdd3932bd75e3", glass_capture_limit),
    ("100a6421bc09878c", "@trans:fast"): ("f9c79f87dcbeaa01", glass_capture_limit),
    ("10257a125dc382e8", "@trans:fast"): ("d20f869e97fb4653", glass_capture_limit),
    ("117d449732ae371e", "@trans:fast"): ("29eab14312a31e1c", glass_capture_limit),
    ("119ddc0b0f12fbdf", "@reflect:lite"): ("77a1c9e283d40a62", cloud_steps),
    ("12151f05a332ed24", "@trans:fast"): ("353fc3d0aecc5ea2", glass_capture_limit),
    ("132012e9fe0ed773", "@trans:fast"): ("4b1c8f586b418053", glass_capture_limit),
    ("1362fef7b11d80f5", "@trans:fast"): ("e2a46fc03b27c957", glass_capture_limit),
    ("139934f5b5fe9ca9", "@trans:fast"): ("4b1c8f586b418053", glass_capture_limit),
    ("13be24d3638dedf8", "@trans:fast"): ("1720e4dad42dc3d3", glass_capture_loads),
    ("13c44558eb58a9bb", "@trans:fast"): ("fb00ae073c366987", glass_capture_loads),
    ("13d505577d9dcfcc", "@trans:fast"): ("ae7d7faead03d8de", glass_capture_loads),
    ("13d92aacfd1020dc", "@trans:fast"): ("a2d5854d9f20378b", glass_capture_limit),
    ("13f732b7c53b2846", "@trans:fast"): ("163e6d7666548d57", glass_capture_limit),
    ("14042322a3d105bd", "@trans:fast"): ("7f6fdb357d184790", capture_limit),
    ("1454e23f0ae186e1", "@trans:fast"): ("f3af2d57a9f8748a", glass_capture_loads),
    ("1522f11b12d624fb", "@trans:fast"): ("47426ce165060f46", glass_capture_limit),
    ("16c2b86e9744d400", "@trans:fast"): ("a77909f6b9876028", glass_capture_loads),
    ("16eca20a18e44641", "@trans:fast"): ("a446808b581289dd", glass_capture_loads),
    ("17da1b07a9fd7655", "@trans:fast"): ("e7afbe601a788041", capture_limit),
    ("1804bd462b7b70e7", "@trans:fast"): ("1c9d0d98ebaa663f", glass_capture_limit),
    ("186b6644447aaba5", "@trans:fast"): ("47710228c82292e9", glass_capture_limit),
    ("18b2036373c7640b", "@trans:fast"): ("a83b0438e22052f2", glass_capture_limit),
    ("190d70aa71996a62", "@trans:fast"): ("9370343ff915281a", glass_capture_limit),
    ("1a1919675d8dddb2", "@trans:fast"): ("42d43d0ae3d309ad", glass_capture_limit),
    ("1ac59d681d3edbc3", "@trans:fast"): ("256b3ab436b992d7", capture_limit),
    ("1b0bbbfa1f581689", "@trans:fast"): ("98745fb3f8bb17d2", glass_capture_loads),
    ("1b6a172cd1697129", "@trans:fast"): ("5348b5ccbb3df086", glass_capture_limit),
    ("1b95ca9b482ab871", "@trans:fast"): ("402c6afd512a9c42", glass_capture_loads),
    ("1d508c3b747720d3", "@trans:fast"): ("f8b7affd63eecad2", glass_capture_limit),
    ("1d563f770a6c294b", "@trans:fast"): ("076751b039005844", glass_capture_limit),
    ("1e208df3eab0886f", "@trans:fast"): ("2ed3046e92eb27c9", capture_limit),
    ("1ef5fc86e16609c6", "@trans:fast"): ("e846000be2fa7119", glass_capture_limit),
    ("1f0affebb8778f67", "@trans:fast"): ("d20f869e97fb4653", glass_capture_limit),
    ("1f1754ed08d6c80c", "@trans:fast"): ("1522358ba90df569", capture_limit),
    ("1febe299b769080c", "@trans:fast"): ("27802b799de9276a", glass_capture_loads),
    ("2145a9405e4b812f", "@trans:fast"): ("ff0b19198047de2d", glass_capture_loads),
    ("223ce95acd2cd767", "@trans:fast"): ("b29c239ff6fc2987", glass_capture_loads),
    ("2290666a4804cd9c", "@trans:fast"): ("bf3f9adbb8fa2996", glass_capture_limit),
    ("25069b5edad1fb98", "@trans:fast"): ("6c2ec492d19d975e", glass_capture_limit),
    ("25d742d23af886c5", "@trans:fast"): ("4284198c1ef20813", glass_capture_limit),
    ("2640f36b65a4c2bc", "@trans:fast"): ("6087dca5fa285e39", glass_capture_loads),
    ("267c1726268d8fd1", "@trans:fast"): ("4bcd7210527a0c95", glass_capture_limit),
    ("26bb846d6c1fc4f1", "@trans:fast"): ("6dfb97c4b5b450ba", glass_capture_limit),
    ("282a44f5c9471602", "@trans:fast"): ("1764001b2aa93387", glass_capture_limit),
    ("28d249558a2e3a60", "@trans:fast"): ("65bdfa1613d1b8ab", glass_capture_limit),
    ("28daeff6917a3570", "@trans:fast"): ("9e806c629518c2b5", glass_capture_limit),
    ("2904bdd9bbbf8283", "@trans:fast"): ("5db0d8836f3c31d1", capture_limit),
    ("2a68a7b85ceae44f", "@trans:fast"): ("08e0b49b38a5c6d3", glass_capture_limit),
    ("2b3cbda818ee73d1", "@trans:fast"): ("e307b8df708a1230", glass_capture_limit),
    ("2b4dbe47cdbbeff7", "@trans:fast"): ("b93b7ffe898749d8", glass_capture_limit),
    ("2b7af91fa0c65c6d", "@trans:fast"): ("733a5519da0bc25b", glass_capture_limit),
    ("2bab9b4c5092eab5", "@trans:fast"): ("71e6bcddd8c71398", glass_capture_limit),
    ("2bae03ff5b05ad30", "@trans:fast"): ("733a5519da0bc25b", glass_capture_limit),
    ("2bcc6e77e4d42642", "@trans:fast"): ("253ed238212d4369", glass_capture_loads),
    ("2d903be413dbcb55", "@trans:fast"): ("60e9f021de8a6947", glass_capture_limit),
    ("2e3c5356a911a36e", "@trans:fast"): ("5c7f2df418f126d7", glass_capture_limit),
    ("2e3ea61ab3001399", "@trans:fast"): ("4a8b0e1f1e176a92", glass_capture_limit),
    ("2e6f6b8ee7f26af8", "@trans:fast"): ("4a8b0e1f1e176a92", glass_capture_limit),
    ("2e8af984c3cde06b", "@trans:fast"): ("d1e7f1c2446969c2", glass_capture_limit),
    ("2e98da12ae79cf1b", "@trans:fast"): ("77f5c84c1c684f23", capture_limit),
    ("2fe75a068d7b6a89", "@trans:fast"): ("c7e1b48afaedf5a6", glass_capture_limit),
    ("2fe99b3b688b3fc6", "@trans:fast"): ("669c09ebd785a9e0", glass_capture_limit),
    ("307e64ca112cd26b", "@trans:fast"): ("a446808b581289dd", glass_capture_loads),
    ("30f76d6c7490ab09", "@trans:fast"): ("59b6aa45108495dc", glass_capture_limit),
    ("31592b56772de572", "@trans:fast"): ("63fa1dabcbdf85a9", glass_capture_limit),
    ("315c150600ab3700", "@trans:fast"): ("342898bd77ecdd47", glass_capture_limit),
    ("32d19018a3c52ce8", "@trans:fast"): ("95ec6170a2f9318d", glass_capture_loads),
    ("32d7b66101970348", "@trans:fast"): ("e84222bf54cd63e8", glass_capture_limit),
    ("33cce557e951b4b1", "@trans:fast"): ("a66fcedf759194eb", glass_capture_loads),
    ("359d5a28b2ad3bf1", "@trans:fast"): ("ae7d7faead03d8de", glass_capture_loads),
    ("35ae1f983ba87249", "@trans:fast"): ("e05995a79c110555", glass_capture_limit),
    ("35b0f7888819e5d3", "@trans:fast"): ("039abb3cf0724069", glass_capture_limit),
    ("3637b88ba8abd0a2", "@trans:fast"): ("8f974654e85d9f9b", glass_capture_limit),
    ("36b49616e13d8357", "@trans:fast"): ("c9db0eea531ab461", glass_capture_limit),
    ("37251b52d4dac4de", "@trans:fast"): ("6dfb97c4b5b450ba", glass_capture_limit),
    ("3759beb6089a4f91", "@trans:fast"): ("5f819e799ffa6fd5", glass_capture_limit),
    ("38b15e3460794d1f", "@trans:fast"): ("ad4083a261f32571", glass_capture_limit),
    ("3aee5744db2d4d21", "@trans:fast"): ("f19468c080e88595", glass_capture_limit),
    ("3d2e55575c63f982", "@trans:fast"): ("151dd6012131878d", capture_loads),
    ("3daa4c3445c118a7", "@trans:fast"): ("ec1cb7e45e507b96", glass_capture_loads),
    ("3dcd7fde470e24b2", "@trans:fast"): ("87cc9c1e378784c2", glass_capture_limit),
    ("3e5b748ce66687a3", "@trans:fast"): ("7c59bc8b3f875b23", glass_capture_limit),
    ("3f2488551be91e56", "@trans:fast"): ("47710228c82292e9", glass_capture_limit),
    ("3f6b48377d62498a", "@trans:fast"): ("81ed113a653c86dc", glass_capture_loads),
    ("4029f523964e0ba6", "@trans:fast"): ("f783c1e8a01cac0e", capture_limit),
    ("417ba1aff40a835e", "@trans:fast"): ("324faefad813d542", glass_capture_limit),
    ("425699b8ecb8c61e", "@trans:fast"): ("3dd6bb83fdb8e227", glass_capture_loads),
    ("432e389fcf82da7a", "@trans:fast"): ("90a2482ace25379f", glass_capture_limit),
    ("433fbcba47bbf2fe", "@trans:fast"): ("09d0a70c841c1962", glass_capture_limit),
    ("4410f1dd9a2fa75b", "@trans:fast"): ("272a0a562208bfc5", glass_capture_loads),
    ("44620f724706c95e", "@trans:fast"): ("690e62c04cd2ec59", glass_capture_limit),
    ("448189f26648c8b5", "@trans:fast"): ("3fce592a3e1fac8a", glass_capture_limit),
    ("4a07c73d911b85db", "@trans:fast"): ("90a2482ace25379f", glass_capture_limit),
    ("4b756d38f42ab182", "@trans:fast"): ("076751b039005844", glass_capture_limit),
    ("4beeabdd6bc882b6", "@trans:fast"): ("99847cc9f0ce7183", glass_capture_limit),
    ("4cacbbd257ba2a77", "@trans:fast"): ("25864cb5de91d8bf", capture_limit),
    ("4db73a2713e973cd", "@trans:fast"): ("5276e4b0037489f2", capture_limit),
    ("4de20a2baece6eae", "@trans:fast"): ("9d544429f99e1431", glass_capture_loads),
    ("4f5393816f1a4276", "@trans:fast"): ("87bfa8cd5596d1f4", glass_capture_loads),
    ("4f63b7d24f7329f1", "@trans:fast"): ("610f018e8df172b3", glass_capture_limit),
    ("50723236c0a9bc33", "@trans:fast"): ("053a4a7464fc67f0", glass_capture_limit),
    ("50ff8a2a083bb229", "@trans:fast"): ("54ecf887da8d0e94", glass_capture_limit),
    ("533ede49b0e5716d", "@trans:fast"): ("07fbb584a1283a99", glass_capture_limit),
    ("536ab5f48a7d171b", "@trans:fast"): ("db4de9407fa05bd4", glass_capture_loads),
    ("54165b1baf0ae18f", "@trans:fast"): ("075787d782e367c4", glass_capture_limit),
    ("54b8a3a66331d17b", "@trans:fast"): ("e953f7a073e961cd", glass_capture_loads),
    ("5522c51b54842d68", "@trans:fast"): ("5276e4b0037489f2", capture_limit),
    ("55453114a653c7f1", "@trans:fast"): ("a6c6508719f7712b", glass_capture_limit),
    ("5560e0f21373ac9f", "@trans:fast"): ("6087dca5fa285e39", glass_capture_loads),
    ("556e1984419b3f1c", "@trans:fast"): ("f0b0a1ae40fb788d", glass_capture_loads),
    ("55b43de5aa65c5a5", "@trans:fast"): ("00c4db5612cfa54d", glass_capture_limit),
    ("585d18b88f55a923", "@trans:fast"): ("09d0a70c841c1962", glass_capture_limit),
    ("58d75c9083ac531b", "@trans:fast"): ("95ec6170a2f9318d", glass_capture_loads),
    ("59cc026ea39fae5d", "@trans:fast"): ("1b45b87b88d4414c", glass_capture_limit),
    ("59ee21cc0dfb471b", "@trans:fast"): ("60e9f021de8a6947", glass_capture_limit),
    ("5ad77f4d219268d3", "@trans:fast"): ("1ed7dbfda8d9c6b8", glass_capture_limit),
    ("5ad790a40051abb6", "@trans:fast"): ("88d4ef1a5d7d6d92", glass_capture_loads),
    ("5ca4b4b71d5dd48c", "@trans:fast"): ("0dc684559a7c06bc", capture_limit),
    ("5d2b350fba436e14", "@trans:fast"): ("02d9b890e032952b", glass_capture_loads),
    ("5d976db4adf3d67a", "@trans:fast"): ("4b261c77b945695b", glass_capture_limit),
    ("5ddbd865a84e1698", "@trans:fast"): ("c9a4b3785adc59fb", glass_capture_limit),
    ("5e28ec190739d720", "@trans:fast"): ("f9c79f87dcbeaa01", glass_capture_limit),
    ("5f71011bdd9cc779", "@trans:fast"): ("fbe08eeaedbcc3d3", glass_capture_limit),
    ("5faa66e57eafd277", "@trans:fast"): ("68fd517426fc2186", glass_capture_limit),
    ("5fac08f441bdcfe6", "@trans:fast"): ("610f018e8df172b3", glass_capture_limit),
    ("5fe5e5a7d33c295b", "@trans:fast"): ("b93b7ffe898749d8", glass_capture_limit),
    ("6039453d9d1fd98e", "@trans:fast"): ("7e9ea7a72a639b54", glass_capture_limit),
    ("6080e0cf7935d57f", "@trans:fast"): ("a0b4a8e49fc94d99", glass_capture_loads),
    ("60d0686174e12660", "@trans:fast"): ("c39865dfb0414371", glass_capture_limit),
    ("6210ed5d01c7cf09", "@trans:fast"): ("d8b6d1ef7cd0d3ef", glass_capture_limit),
    ("621750816cc11565", "@reflect:lite"): ("4d5ff5c3f5ae77f4", cloud_steps),
    ("6269f5fc4ed97340", "@trans:fast"): ("99a0a58e037fdc33", glass_capture_limit),
    ("6282dc4ec9703bd6", "@trans:fast"): ("79a9780898e5d3b9", capture_loads),
    ("6419bbf158eebc57", "@trans:fast"): ("0179a91cdb8b54f7", glass_capture_loads),
    ("660c6badc3d8d0ae", "@trans:fast"): ("0179a91cdb8b54f7", glass_capture_loads),
    ("6736676d83a03422", "@trans:fast"): ("dc271c511e9c39e9", glass_capture_limit),
    ("69fa1e64e3b8ceb9", "@trans:fast"): ("5db5892f5a82c05d", capture_loads),
    ("6aa321ca790d35ce", "@trans:fast"): ("4750905275f95fbf", glass_capture_limit),
    ("6ab30981b98c4a42", "@trans:fast"): ("699c87c45b8f4bd3", glass_capture_limit),
    ("6b6372c8a7b8df0d", "@trans:fast"): ("99be52854cdce1ba", glass_capture_loads),
    ("6cc49ca5685b5b56", "@trans:fast"): ("3fce592a3e1fac8a", glass_capture_limit),
    ("6cf0f94c646f96f0", "@trans:fast"): ("11e9c6c4249f858c", capture_limit),
    ("6d34a6b38df57123", "@trans:fast"): ("48b64b8dc1096060", glass_capture_limit),
    ("6dc23422c17d60cb", "@trans:fast"): ("80fb293e8e0253fa", glass_capture_limit),
    ("6dd1b1aa85ea6690", "@trans:fast"): ("afd365e9a2b3aa6b", glass_capture_loads),
    ("6e33455d42bdefbe", "@trans:fast"): ("caf58f5877aee668", glass_capture_limit),
    ("6e98a7624191930b", "@trans:fast"): ("5407e9aa36bde91a", glass_capture_limit),
    ("6e9b0e1360ee9d5e", "@trans:fast"): ("e9ea16d130d04f07", glass_capture_limit),
    ("6ffd3b25bc03dd11", "@trans:fast"): ("3dce6162894a6d76", glass_capture_limit),
    ("701f490ff505540f", "@trans:fast"): ("de5f5d559a005c94", glass_capture_limit),
    ("7085970f2e4c6575", "@trans:fast"): ("3dce6162894a6d76", glass_capture_limit),
    ("7101177bef8b63b3", "@trans:fast"): ("96ebdd3932bd75e3", glass_capture_limit),
    ("715941290debe0de", "@trans:fast"): ("bd962a6e485821f3", glass_capture_limit),
    ("71fe02a9f7a618f8", "@trans:fast"): ("d10f8909d2ef88ff", glass_capture_loads),
    ("7203ae7986347071", "@trans:fast"): ("f573bb7bde86ddb6", glass_capture_limit),
    ("72422c4ca21ac3c3", "@trans:fast"): ("1764001b2aa93387", glass_capture_limit),
    ("727c33ceaf26bfdf", "@trans:fast"): ("c86bfd793dcda998", glass_capture_limit),
    ("739efa62d524f13b", "@trans:fast"): ("89905f218f370f8a", glass_capture_loads),
    ("73f4ce6496ef1671", "@trans:fast"): ("99be52854cdce1ba", glass_capture_loads),
    ("73fcf0c3f6a9c678", "@trans:fast"): ("fb00ae073c366987", glass_capture_loads),
    ("7540eaa0dde55786", "@trans:fast"): ("93b375f9a069236f", capture_limit),
    ("75a8082272fa90bb", "@trans:fast"): ("40e213c89e7c7e81", glass_capture_loads),
    ("75ddf1355ce8bb7e", "@trans:fast"): ("24a0ce88c41801e9", capture_limit),
    ("7625501815780ddd", "@trans:fast"): ("669c09ebd785a9e0", glass_capture_limit),
    ("774a7abed8c5054c", "@trans:fast"): ("1b45b87b88d4414c", glass_capture_limit),
    ("77a3d1c314ca9553", "@trans:fast"): ("0f73cfece4b404d5", glass_capture_limit),
    ("7893a5347fa9cbb1", "@trans:fast"): ("fa566e0c912a419c", capture_loads),
    ("7a641d727b132bf4", "@trans:fast"): ("e3d95bdd32c9bd7d", capture_limit),
    ("7a9e1c9ae7a8d722", "@trans:fast"): ("53ba029d246ea60e", glass_capture_limit),
    ("7aaa69bf551366a7", "@trans:fast"): ("3360a714539441c6", glass_capture_limit),
    ("7ac88598edef8e72", "@trans:fast"): ("fe80fc7ff7b272b1", glass_capture_limit),
    ("7bb1e6577e3c51af", "@trans:fast"): ("d61eb2e8c0e82c8d", glass_capture_loads),
    ("7c5ac4f6580915fc", "@trans:fast"): ("0f73cfece4b404d5", glass_capture_limit),
    ("7cede561f298a905", "@trans:fast"): ("f3af2d57a9f8748a", glass_capture_loads),
    ("7d1a654581ad18df", "@trans:fast"): ("dea249ff2f9f5445", glass_capture_limit),
    ("7e008612ae4e5739", "@trans:fast"): ("a77909f6b9876028", glass_capture_loads),
    ("7e2394b70474fc9f", "@trans:fast"): ("2eee68ee3e60bdd5", glass_capture_loads),
    ("7f08b1710761a095", "@trans:fast"): ("075787d782e367c4", glass_capture_limit),
    ("803f41114833d196", "@trans:fast"): ("ec1cb7e45e507b96", glass_capture_loads),
    ("8079a95955528d99", "@trans:fast"): ("36721f8a0b729d7b", glass_capture_limit),
    ("808e1373f358f3a6", "@trans:fast"): ("9f7d01a8e271ff0e", glass_capture_limit),
    ("80c2aeb52a7b9882", "@trans:fast"): ("f8ea593a28528fc9", glass_capture_limit),
    ("8130d2374083a43a", "@trans:fast"): ("1489615b650af05e", glass_capture_limit),
    ("81ec44c713208bcb", "@trans:fast"): ("8c5cdb915dc2589d", capture_limit),
    ("82a5297892454702", "@trans:fast"): ("c814c411f8964d9b", glass_capture_limit),
    ("82db08061fef539b", "@trans:fast"): ("44a3c493f5b124f2", capture_limit),
    ("840d6f16e755e1a8", "@trans:fast"): ("5db5892f5a82c05d", capture_loads),
    ("84610449fe0ae5b3", "@trans:fast"): ("e9f03fea87ffc249", glass_capture_limit),
    ("84a62297194b7ead", "@trans:fast"): ("20dd6d84c97d8d38", glass_capture_limit),
    ("858d8ea1768d236a", "@trans:fast"): ("df1cbfead1fdc6a1", glass_capture_limit),
    ("85b8c128ff414c14", "@trans:fast"): ("c8820550faf149d3", glass_capture_loads),
    ("866b43a4fe65d717", "@trans:fast"): ("c814c411f8964d9b", glass_capture_limit),
    ("86f633cbd83c974f", "@trans:fast"): ("699c87c45b8f4bd3", glass_capture_limit),
    ("88a0e41257429b69", "@trans:fast"): ("f783c1e8a01cac0e", capture_limit),
    ("8960b198f48e2c0b", "@trans:fast"): ("5380753ce69cb5de", glass_capture_loads),
    ("899890a54a975243", "@trans:fast"): ("20dd6d84c97d8d38", glass_capture_limit),
    ("89aac31b23683f9f", "@trans:fast"): ("06549ca103f8ce9d", glass_capture_limit),
    ("89c3c3cf180e8779", "@trans:fast"): ("1d8f3d15e547c1a8", glass_capture_loads),
    ("89e9efd005014370", "@trans:fast"): ("f0ea4460014bed0d", glass_capture_limit),
    ("89fa7b21f2b9c763", "@trans:fast"): ("00c4db5612cfa54d", glass_capture_limit),
    ("8ae37ea7fc95f196", "@trans:fast"): ("1842236a7ddd83f0", capture_limit),
    ("8cc9798511e6b7f6", "@trans:fast"): ("31633447bb1f0b0a", glass_capture_limit),
    ("8dc88a6cc7bb5a45", "@reflect:lite"): ("2a0eb35050305a1c", cloud_steps),
    ("8e37bfb30672241b", "@trans:fast"): ("71e6bcddd8c71398", glass_capture_limit),
    ("8e77711c33c035ff", "@trans:fast"): ("e3d95bdd32c9bd7d", capture_limit),
    ("8e80b5eaa28eee97", "@trans:fast"): ("b04219fa2b387513", capture_limit),
    ("8fb899bb0ed27aa7", "@trans:fast"): ("0dc684559a7c06bc", capture_limit),
    ("8fe4650aceedfc8b", "@trans:fast"): ("0daa8f14ce42954a", glass_capture_limit),
    ("9029cb5864ce9d97", "@trans:fast"): ("5380753ce69cb5de", glass_capture_loads),
    ("9064c1f2a96db104", "@trans:fast"): ("d8b6d1ef7cd0d3ef", glass_capture_limit),
    ("925d046ae1914d45", "@trans:fast"): ("a83b0438e22052f2", glass_capture_limit),
    ("92eaad32aafb6511", "@trans:fast"): ("f0b0a1ae40fb788d", glass_capture_loads),
    ("935acb24474f76a9", "@trans:fast"): ("4284198c1ef20813", glass_capture_limit),
    ("951d0ec73d00f7e2", "@trans:fast"): ("fa7e7c51510438d0", glass_capture_limit),
    ("95438990adae1775", "@trans:fast"): ("ad73688a03e5db5d", glass_capture_limit),
    ("95e6f15a7c3b5dab", "@trans:fast"): ("11e9c6c4249f858c", capture_limit),
    ("964d3de2632d3b0a", "@trans:fast"): ("fe80fc7ff7b272b1", glass_capture_limit),
    ("9675c5f3d5c42698", "@trans:fast"): ("a9f4449bc909bfec", glass_capture_limit),
    ("96daef728fc1381f", "@trans:fast"): ("272a0a562208bfc5", glass_capture_loads),
    ("96f65b3aee572db0", "@trans:fast"): ("7f6fdb357d184790", capture_limit),
    ("97220335b76134b0", "@trans:fast"): ("87cc9c1e378784c2", glass_capture_limit),
    ("9795425af36034b9", "@trans:fast"): ("58b009faa3c48593", glass_capture_limit),
    ("98021d5e9e952fbd", "@trans:fast"): ("5350fc6e90e1f301", glass_capture_limit),
    ("9831d548df62a335", "@trans:fast"): ("9b85f6126ff02f7d", glass_capture_limit),
    ("987308baf0ee3545", "@trans:fast"): ("36d299768875ce4d", glass_capture_limit),
    ("991e9bf6b2806514", "@trans:fast"): ("d40d1b575743ada0", glass_capture_limit),
    ("9f8774d0a6edd45d", "@trans:fast"): ("c5f805f5f3ba056b", glass_capture_limit),
    ("a04df7c779e1a92a", "@trans:fast"): ("069da1c739339619", glass_capture_loads),
    ("a0b5df3c4ee28040", "@trans:fast"): ("0daa8f14ce42954a", glass_capture_limit),
    ("a0eca285a09b3196", "@trans:fast"): ("e953f7a073e961cd", glass_capture_loads),
    ("a16fd392a1d1a212", "@trans:fast"): ("a6c6508719f7712b", glass_capture_limit),
    ("a2eb9feeedf94443", "@trans:fast"): ("b29c239ff6fc2987", glass_capture_loads),
    ("a3107e536804121b", "@trans:fast"): ("ad4083a261f32571", glass_capture_limit),
    ("a3568ef60f840e19", "@trans:fast"): ("e9c8e9f28eb6aa82", glass_capture_limit),
    ("a38f977187616e86", "@trans:fast"): ("54ecf887da8d0e94", glass_capture_limit),
    ("a3a1db8e392485f5", "@trans:fast"): ("40e213c89e7c7e81", glass_capture_loads),
    ("a3e12fd75a7f2b8f", "@trans:fast"): ("c39865dfb0414371", glass_capture_limit),
    ("a70bee3f1147cb01", "@trans:fast"): ("31633447bb1f0b0a", glass_capture_limit),
    ("a7486a5bcec690e4", "@trans:fast"): ("99a0a58e037fdc33", glass_capture_limit),
    ("a787ba2045abbe51", "@trans:fast"): ("053a4a7464fc67f0", glass_capture_limit),
    ("a81facd0af6d5c57", "@trans:fast"): ("89905f218f370f8a", glass_capture_loads),
    ("a9386a50807fc477", "@trans:fast"): ("e9f03fea87ffc249", glass_capture_limit),
    ("a9de0bce49429a32", "@trans:fast"): ("c76a170f29fb3017", glass_capture_limit),
    ("aa75cd835806143f", "@trans:fast"): ("fa7e7c51510438d0", glass_capture_limit),
    ("aa8ffa7d4808cef0", "@trans:fast"): ("89a9f80572fd87a5", glass_capture_loads),
    ("ac7040a0c7a11175", "@trans:fast"): ("b4e077b46b2fdb40", glass_capture_limit),
    ("acf6fd27f2b15d8d", "@trans:fast"): ("a66fcedf759194eb", glass_capture_loads),
    ("aded8f71b860b75e", "@trans:fast"): ("5348b5ccbb3df086", glass_capture_limit),
    ("b0312d65b0fc46ec", "@trans:fast"): ("bbd302928f3e2023", capture_limit),
    ("b06ecca786090f2f", "@trans:fast"): ("32504efafdd7fddf", glass_capture_limit),
    ("b09bd507eb983cd3", "@trans:fast"): ("bd962a6e485821f3", glass_capture_limit),
    ("b2a7938926aedbaa", "@trans:fast"): ("253ed238212d4369", glass_capture_loads),
    ("b2d928820fae0dd3", "@trans:fast"): ("a2d5854d9f20378b", glass_capture_limit),
    ("b4135255394a3496", "@trans:fast"): ("c838e78386408c6a", glass_capture_limit),
    ("b476d36c31057f33", "@trans:fast"): ("c8820550faf149d3", glass_capture_loads),
    ("b494ee00b7f70dfb", "@trans:fast"): ("256b3ab436b992d7", capture_limit),
    ("b4ca4f3a89c8eb38", "@trans:fast"): ("8c5cdb915dc2589d", capture_limit),
    ("b5488764a8d96597", "@trans:fast"): ("07fbb584a1283a99", glass_capture_limit),
    ("b635d73d9a644c01", "@trans:fast"): ("b4e077b46b2fdb40", glass_capture_limit),
    ("b778894dc3267eab", "@trans:fast"): ("63fa1dabcbdf85a9", glass_capture_limit),
    ("b786c85473f2748f", "@trans:fast"): ("5c77c1786bbd0a2e", glass_capture_limit),
    ("b795bde683ad3eac", "@trans:fast"): ("5d1bf4b3c5fb8f65", glass_capture_limit),
    ("b81b8dc91a695864", "@trans:fast"): ("c957691871c10a08", glass_capture_limit),
    ("b8792882d540d929", "@trans:fast"): ("edc9d20ebb814f92", glass_capture_limit),
    ("b8d28d0fa09d07a9", "@trans:fast"): ("e9ea16d130d04f07", glass_capture_limit),
    ("ba03e32676e19f69", "@trans:fast"): ("6952914a174412b3", glass_capture_limit),
    ("ba0bd1982c38e875", "@trans:fast"): ("27802b799de9276a", glass_capture_loads),
    ("ba45dd0270a44095", "@trans:fast"): ("08e0b49b38a5c6d3", glass_capture_limit),
    ("baee3b9dc8c5a194", "@trans:fast"): ("4fb1516d115ebe27", glass_capture_limit),
    ("bb2d107fb94bb1fe", "@trans:fast"): ("89a9f80572fd87a5", glass_capture_loads),
    ("bb3a15c17d9bcd85", "@reflect:lite"): ("f5a896744f380bf3", cloud_steps),
    ("bc1d85e32a74504b", "@trans:fast"): ("80fb293e8e0253fa", glass_capture_limit),
    ("bd4dc6f49675ba30", "@trans:fast"): ("de5f5d559a005c94", glass_capture_limit),
    ("bd63372f9f566389", "@trans:fast"): ("b02e4ec6d78432d5", glass_capture_limit),
    ("bdbb72b11be02575", "@trans:fast"): ("690e62c04cd2ec59", glass_capture_limit),
    ("bdd2e0ac4788b3f2", "@trans:fast"): ("f19468c080e88595", glass_capture_limit),
    ("be293f4aa53db6fe", "@trans:fast"): ("4750905275f95fbf", glass_capture_limit),
    ("beef4306e37d7044", "@trans:fast"): ("88d4ef1a5d7d6d92", glass_capture_loads),
    ("bf5905b7ad038630", "@trans:fast"): ("a6790aa8130a5260", glass_capture_limit),
    ("c0d8e7e55c7b2dde", "@trans:fast"): ("8377feb5ec231caf", glass_capture_limit),
    ("c1738f850b49337e", "@trans:fast"): ("48b83e1567efc9c3", capture_limit),
    ("c27e791c741cc450", "@trans:fast"): ("c7e1b48afaedf5a6", glass_capture_limit),
    ("c3650bfdfc9349cd", "@trans:fast"): ("e5a6a21e00d94fe1", glass_capture_limit),
    ("c3dab21c70ca2984", "@trans:fast"): ("3dd6bb83fdb8e227", glass_capture_loads),
    ("c597ae1d10b62067", "@trans:fast"): ("740d0dab74eebbbf", glass_capture_limit),
    ("c598a82f30cd9fb3", "@trans:fast"): ("68fd517426fc2186", glass_capture_limit),
    ("c61888c548dc3d3a", "@trans:fast"): ("5f7eb26ed2e3edd3", glass_capture_limit),
    ("c67c59c9b08f8175", "@trans:fast"): ("160dc5608a1a59cf", glass_capture_limit),
    ("c6ebc3431e89331d", "@trans:fast"): ("857485ab2da69a7e", glass_capture_limit),
    ("c75d3aab643ca839", "@trans:fast"): ("99847cc9f0ce7183", glass_capture_limit),
    ("c7da23a9e14a3098", "@trans:fast"): ("24a0ce88c41801e9", capture_limit),
    ("c824ebe3bb5cf91d", "@trans:fast"): ("e846000be2fa7119", glass_capture_limit),
    ("c8775f05a4b53719", "@trans:fast"): ("e05995a79c110555", glass_capture_limit),
    ("c8bc0b7b56606aa2", "@trans:fast"): ("87bfa8cd5596d1f4", glass_capture_loads),
    ("c8bffede1d68d110", "@trans:fast"): ("cc4ef6b6056e7086", glass_capture_limit),
    ("c998ea4314dd66c2", "@trans:fast"): ("bda1ac57ae3e0bbd", glass_capture_limit),
    ("c9a770717453b04c", "@trans:fast"): ("e307b8df708a1230", glass_capture_limit),
    ("ca46a2444a1250ce", "@trans:fast"): ("9b85f6126ff02f7d", glass_capture_limit),
    ("ca95e93e9f0ac859", "@trans:fast"): ("9d544429f99e1431", glass_capture_loads),
    ("cadb059238ea1e5a", "@trans:fast"): ("3c07204ea47314e9", capture_limit),
    ("cbc8e202f363336b", "@trans:fast"): ("6195d242ff982905", capture_limit),
    ("cc4272bd1d000966", "@trans:fast"): ("c86bfd793dcda998", glass_capture_limit),
    ("cff34f97bc3ecb5d", "@trans:fast"): ("107213dcbc3dd5fe", glass_capture_limit),
    ("d0015b51b2e16388", "@trans:fast"): ("4bcd7210527a0c95", glass_capture_limit),
    ("d1d5f3d5248b193c", "@trans:fast"): ("4d497b2b90bdbbb1", glass_capture_limit),
    ("d1e34dbe94880f39", "@trans:fast"): ("ad23dd34501eed5b", glass_capture_limit),
    ("d20e8fd4d03061c9", "@trans:fast"): ("2279343fa38c6106", glass_capture_limit),
    ("d462ba2bb8e00ddb", "@trans:fast"): ("1d8f3d15e547c1a8", glass_capture_loads),
    ("d48a24e8245d8ea7", "@trans:fast"): ("2279343fa38c6106", glass_capture_limit),
    ("d4c520fe3f3066be", "@trans:fast"): ("a0b4a8e49fc94d99", glass_capture_loads),
    ("d545e2ddbf7f4785", "@trans:fast"): ("2b6778ac36ee2df5", glass_capture_limit),
    ("d5e9735e70a934ed", "@trans:fast"): ("b3b4dfc94c25d6c7", glass_capture_limit),
    ("d6ac7ad1cc6abe4e", "@trans:fast"): ("d40d1b575743ada0", glass_capture_limit),
    ("d6d05352f617a3cf", "@trans:fast"): ("0af18f2b3c4455d1", capture_limit),
    ("d77f27c3f28d16b4", "@trans:fast"): ("58b009faa3c48593", glass_capture_limit),
    ("d7f9573562a307a4", "@trans:fast"): ("5d1bf4b3c5fb8f65", glass_capture_limit),
    ("d85601d0d2c6e946", "@trans:fast"): ("ad73688a03e5db5d", glass_capture_limit),
    ("d8d618038c5e0bdc", "@trans:fast"): ("f8ea593a28528fc9", glass_capture_limit),
    ("d99c44dad4e7f4c3", "@trans:fast"): ("594ca8304a7d1446", glass_capture_limit),
    ("db32073ca39ed7f9", "@trans:fast"): ("209e76c4ba1f444d", glass_capture_loads),
    ("db5b1feddb13259d", "@trans:fast"): ("36d299768875ce4d", glass_capture_limit),
    ("dc29af97fbf8759c", "@trans:fast"): ("96961b8a2ca5df06", glass_capture_limit),
    ("dce11493048fffcd", "@trans:fast"): ("686ce793afd4e3db", glass_capture_limit),
    ("dd62eafbeb6154b4", "@trans:fast"): ("98745fb3f8bb17d2", glass_capture_loads),
    ("dfc4c219ad6f88cb", "@trans:fast"): ("bda1ac57ae3e0bbd", glass_capture_limit),
    ("e15ef884fe8149cd", "@trans:fast"): ("dea249ff2f9f5445", glass_capture_limit),
    ("e18c286772d8228b", "@trans:fast"): ("5350fc6e90e1f301", glass_capture_limit),
    ("e1ee769232d66d2b", "@trans:fast"): ("c9db0eea531ab461", glass_capture_limit),
    ("e350064ef0b214f8", "@trans:fast"): ("180de384e03d6510", glass_capture_limit),
    ("e4afef68e2729e9b", "@trans:fast"): ("caf58f5877aee668", glass_capture_limit),
    ("e5f793260411d9eb", "@trans:fast"): ("36721f8a0b729d7b", glass_capture_limit),
    ("e6b2d280880c572e", "@trans:fast"): ("97d95ee7db68fb7c", glass_capture_limit),
    ("e7511288ce11840c", "@trans:fast"): ("857485ab2da69a7e", glass_capture_limit),
    ("e78624500f8752b5", "@trans:fast"): ("e7afbe601a788041", capture_limit),
    ("e86632f6485947ba", "@trans:fast"): ("fa6cec2cfd17865a", glass_capture_limit),
    ("e8f5a7f4d595e8fa", "@trans:fast"): ("56613a38bc49b5db", glass_capture_limit),
    ("e9276499d8614b49", "@trans:fast"): ("44a3c493f5b124f2", capture_limit),
    ("e974be0171a7f8f3", "@trans:fast"): ("32504efafdd7fddf", glass_capture_limit),
    ("e9c499e289b1410e", "@trans:fast"): ("07756d7959127d59", glass_capture_limit),
    ("eaf363fd0a485c68", "@trans:fast"): ("cfa153b6d4ab1ee5", glass_capture_loads),
    ("eba9f60dc042903d", "@trans:fast"): ("42d43d0ae3d309ad", glass_capture_limit),
    ("ebe204535a98c39d", "@trans:fast"): ("6812558aea36d546", glass_capture_limit),
    ("ec7b56b9c4ffb1b5", "@trans:fast"): ("afd365e9a2b3aa6b", glass_capture_loads),
    ("ec90e724c79d8b41", "@trans:fast"): ("c957691871c10a08", glass_capture_limit),
    ("eca17dbcc629fd27", "@trans:fast"): ("324faefad813d542", glass_capture_limit),
    ("ed9a98ab4fa1e572", "@trans:fast"): ("b3b4dfc94c25d6c7", glass_capture_limit),
    ("edfea5fb838f1879", "@trans:fast"): ("02d9b890e032952b", glass_capture_loads),
    ("f2a4846f46016af0", "@trans:fast"): ("5d6842c208049bfc", capture_limit),
    ("f2af341d08212ffe", "@trans:fast"): ("eb533b85dda86721", glass_capture_loads),
    ("f30d16b086b3fe50", "@trans:fast"): ("5d27f0aec81627de", glass_capture_limit),
    ("f50a8511e394f497", "@trans:fast"): ("d61eb2e8c0e82c8d", glass_capture_loads),
    ("f918e422783d9a62", "@trans:fast"): ("db4de9407fa05bd4", glass_capture_loads),
    ("f91993e79c3f7641", "@trans:fast"): ("f9996b0b64ac6b3d", capture_loads),
    ("f948556e695f99f5", "@trans:fast"): ("25864cb5de91d8bf", capture_limit),
    ("f9636d3d86f9a9ef", "@trans:fast"): ("ff0b19198047de2d", glass_capture_loads),
    ("facc6ccfb1577f88", "@trans:fast"): ("4fb1516d115ebe27", glass_capture_limit),
    ("fb57c898d3647fea", "@trans:fast"): ("1ed7dbfda8d9c6b8", glass_capture_limit),
    ("fbb31ae9218abefe", "@trans:fast"): ("27ab11ad1fb116af", glass_capture_limit),
    ("fc0c2bc5d3932b5b", "@trans:fast"): ("8e058370ad67e9be", capture_limit),
    ("fc375645912960a3", "@trans:fast"): ("eb4d221b3cf1ad0f", glass_capture_limit),
    ("fc657325d2f1a5ad", "@trans:fast"): ("eb4d221b3cf1ad0f", glass_capture_limit),
    ("fdfb32f9f7f83b95", "@trans:fast"): ("cfa153b6d4ab1ee5", glass_capture_loads),
    ("fe2e13d3c7410e58", "@trans:fast"): ("b4bcb8fa7b4387f8", glass_capture_limit),
    ("ff25f6d097380652", "@trans:fast"): ("58f22261f32dd1bf", glass_capture_limit),
})

RULES.update({
    ("03ee0bf256d0af59", "@contact:off"): ("876ab4ba931e00f8", contact_rays_off),
    ("2cecd3713ed40d0e", "@reflect:lite"): ("e617f52f72a85f27", capture_counters),
    ("303d938a000d27b2", "@contact:off"): ("adcb318c4ad924b6", contact_rays_off),
    ("459f971342243063", "@post:fast"): ("c35bec28e247c32b", blur),
    ("4826a775e9347a9a", "@post:fast"): ("08546cff4345804c", bilateral_filter),
    ("5176d9cdefb37ef7", "@contact:off"): ("436d7ede8db88ada", contact_rays_off),
    ("616a66f936515160", "@contact:off"): ("6b262197eb1ccde8", contact_rays_off),
    ("67a3883f4727cb1d", "@contact:off"): ("bf77ae7c1b69ceb6", contact_rays_off),
    ("809cb0e8a084b196", "@contact:off"): ("3f29a083ccc0df6a", contact_rays_off),
    ("838a8df9c2c7e7ed", "@contact:off"): ("b31d048159edc9bc", contact_rays_off),
    ("9051efb0668bfc98", "@contact:off"): ("474bca426143abdf", contact_rays_off),
    ("95df410f496f5407", "@contact:off"): ("38e92cb6e48c0427", contact_rays_off),
    ("aa656bae4b945c53", "@contact:off"): ("7380b05021ee1182", contact_rays_off),
    ("b41bb26b89d7da37", "@contact:off"): ("895cc7398dfd94f1", contact_rays_off),
    ("b9587794e4da6321", "@trans:fast"): ("96961b8a2ca5df06", glass_capture_loads),
    ("bc114458e8dc403e", "@contact:off"): ("90996c7dd7fca372", contact_rays_off),
    ("cce67b2a2a1b33f3", "@contact:off"): ("881c061fe6b89d1a", contact_rays_off),
    ("d0224783e192009a", "@contact:off"): ("55d44b31ae537776", contact_rays_off),
    ("dd465e48fddc073c", "@post:fast"): ("457d9401145e0649", blur),
    ("e1afd7857bb79cb4", "@contact:off"): ("b2fe633b6e2ca164", contact_rays_off),
    ("f167ee2fa96eaed4", "@trans:fast"): ("9c1d4c66a83d7633", glass_capture_loads),
    ("f2a616cbe66d65e0", "@post:fast"): ("052e5e6628770953", tiled_lighting),
    ("f77d25e1884a1dab", "@post:fast"): ("1d614c067c5e3b3a", bilateral_filter),
})


BALANCED = {
    ("b25df37e5a665e42", "@gbuffer:fast"),
    ("845378df624ba9e5", "@gbuffer:fast"),
    ("bb0e9357d643c653", "@gbuffer:fast"),
    ("732187dbbef6367d", "@gbuffer:fast"),
    ("871b30ec40a639db", "@reflect:lite"),
    ("48a869d61415829c", "@contact:off"),
    ("b5e69936ea0d1a5f", "@outline:game"),
    ("df531fba14a47082", "@ao:fast"),
    ("da326343f500e654", "@reflect:lite"),
    ("b6e377d0c80a4e27", "@reflect:lite"),
    ("41eca7f508872a91", "@gbuffer:fast"),
    ("d8cae68d225424eb", "@gbuffer:fast"),
    ("ff38f585d7516289", "@gbuffer:fast"),
    ("1a9b4e0c47a5b2be", "@gbuffer:fast"),
    ("1d0189ca6055f8c3", "@contact:off"),
    ("5199e5f62b777c76", "@post:fast"),
    ("0b0dcd934d3ee178", "@outline:game"),
}

# Both reflection layouts produce the same pinned replacements.
NATIVE_LITE = {
    "da326343f500e654": "936579632b775f2b",
    "b6e377d0c80a4e27": "120c438c613b403b",
}


RULES.update({
    ("44a60258fce4d0b2", "@mblur:off"): ("7daa235bdcdf397d", velocity_off_vs),
    ("7726c4e66b80330d", "@mblur:off"): ("ae20dd3bf2ebe04f", velocity_off_vs),
    ("13bb8eaa7d639cd4", "@mblur:off"): ("4ee46da401b466b7", velocity_off_vs),
    ("072cb2b5d9f18573", "@pshadow:off"): ("83b7945626c4f1a5", point_shadow_gs_off),
    ("080bfb9f59db6e70", "@pshadow:off"): ("e81f2eb1ff72ea8a", point_shadow_gs_off),
    ("13155dd64b3c2b43", "@pshadow:off"): ("d137a1d38615ebc9", point_shadow_gs_off),
    ("1b751e2e68d15b75", "@pshadow:off"): ("f26249e8fe29a9ca", point_shadow_gs_off),
    ("22a592bad4354045", "@pshadow:off"): ("83b7945626c4f1a5", point_shadow_gs_off),
    ("2361b16752f01198", "@pshadow:off"): ("83b7945626c4f1a5", point_shadow_gs_off),
    ("2e916beb1b0f20e6", "@pshadow:off"): ("72e3c7d443755fef", point_shadow_gs_off),
    ("3026d3b25586faaa", "@pshadow:off"): ("e81f2eb1ff72ea8a", point_shadow_gs_off),
    ("306aa20333e10d90", "@pshadow:off"): ("d7dea5739f14bacd", point_shadow_gs_off),
    ("349d52107cbc13f7", "@pshadow:off"): ("2e390b667ffc5b45", point_shadow_gs_off),
    ("37038dd8582fe43e", "@pshadow:off"): ("92fc7d2c282780f6", point_shadow_gs_off),
    ("3744f0c81d205623", "@pshadow:off"): ("a413257a1a6010c1", point_shadow_gs_off),
    ("3784788cc13e5e23", "@pshadow:off"): ("47b4a41d8cf613d2", point_shadow_gs_off),
    ("3ab083e25628ad0f", "@pshadow:off"): ("92fc7d2c282780f6", point_shadow_gs_off),
    ("4068315d3bf4a013", "@pshadow:off"): ("e476603caa092d20", point_shadow_gs_off),
    ("438382da3dd74257", "@pshadow:off"): ("83b7945626c4f1a5", point_shadow_gs_off),
    ("475f8386d20b41d2", "@pshadow:off"): ("47b4a41d8cf613d2", point_shadow_gs_off),
    ("4b2457ee328fa780", "@pshadow:off"): ("83b7945626c4f1a5", point_shadow_gs_off),
    ("4ed8af8d7f431838", "@pshadow:off"): ("62f567c60338ad06", point_shadow_gs_off),
    ("507a1cb53c3f00bd", "@pshadow:off"): ("7b47b26ae446af65", point_shadow_gs_off),
    ("53aa09d35b829c0f", "@pshadow:off"): ("47b4a41d8cf613d2", point_shadow_gs_off),
    ("5440dfb431aca275", "@pshadow:off"): ("0868558b445df8a7", point_shadow_gs_off),
    ("54c7cb11260200a5", "@pshadow:off"): ("5ae5df44d3412434", point_shadow_gs_off),
    ("561e214e0bd048e4", "@pshadow:off"): ("ebabc43f51128631", point_shadow_gs_off),
    ("589f77c7d03585a3", "@pshadow:off"): ("2e390b667ffc5b45", point_shadow_gs_off),
    ("590ffc0107b0a502", "@pshadow:off"): ("7b47b26ae446af65", point_shadow_gs_off),
    ("5cdb4a65c8b95e3d", "@pshadow:off"): ("863f5cfa1ad83cbf", point_shadow_gs_off),
    ("68bb478b53d312d9", "@pshadow:off"): ("47b4a41d8cf613d2", point_shadow_gs_off),
    ("6b8f4e0d84a445f4", "@pshadow:off"): ("d137a1d38615ebc9", point_shadow_gs_off),
    ("72bc8ff8f6511d69", "@pshadow:off"): ("47b4a41d8cf613d2", point_shadow_gs_off),
    ("7533215598f9453a", "@pshadow:off"): ("e9c223b9e83499ae", point_shadow_gs_off),
    ("76950b7cc36ae192", "@pshadow:off"): ("0868558b445df8a7", point_shadow_gs_off),
    ("7db40eac7785ddcd", "@pshadow:off"): ("863f5cfa1ad83cbf", point_shadow_gs_off),
    ("8081be7554e34a06", "@pshadow:off"): ("ebabc43f51128631", point_shadow_gs_off),
    ("80b9f422e2564120", "@pshadow:off"): ("e534c8845460453a", point_shadow_gs_off),
    ("85ac2d10c5589f07", "@pshadow:off"): ("ebabc43f51128631", point_shadow_gs_off),
    ("87e85961774f42b2", "@pshadow:off"): ("5ae5df44d3412434", point_shadow_gs_off),
    ("8b940d8abc08b5a0", "@pshadow:off"): ("04baba2a6842bbf1", point_shadow_gs_off),
    ("8c2c8ce1e27011f5", "@pshadow:off"): ("5ae5df44d3412434", point_shadow_gs_off),
    ("8ed4ab618038bc10", "@pshadow:off"): ("8ec321c2c815dbae", point_shadow_gs_off),
    ("9523e36f1928f948", "@pshadow:off"): ("e476603caa092d20", point_shadow_gs_off),
    ("9c0209dad90fe366", "@pshadow:off"): ("ebabc43f51128631", point_shadow_gs_off),
    ("a1bb538cad506b4a", "@pshadow:off"): ("2dab24e4deb042b0", point_shadow_gs_off),
    ("a590aa54200a6c11", "@pshadow:off"): ("1b62c1ea1674d032", point_shadow_gs_off),
    ("a5983016d929244f", "@pshadow:off"): ("e805c9791bcd1799", point_shadow_gs_off),
    ("a81c5fab5e01f5c0", "@pshadow:off"): ("83b7945626c4f1a5", point_shadow_gs_off),
    ("ae8997f5cbc80c99", "@pshadow:off"): ("e81f2eb1ff72ea8a", point_shadow_gs_off),
    ("b0580b4a5dbece7a", "@pshadow:off"): ("123594beeb7a506b", point_shadow_gs_off),
    ("b0a5a5d092720b39", "@pshadow:off"): ("d137a1d38615ebc9", point_shadow_gs_off),
    ("b147efe188235be3", "@pshadow:off"): ("ebabc43f51128631", point_shadow_gs_off),
    ("b326858c278f71ba", "@pshadow:off"): ("fcac255f0bef6ad5", point_shadow_gs_off),
    ("b60d2e4e922e1611", "@pshadow:off"): ("47b4a41d8cf613d2", point_shadow_gs_off),
    ("b9bf8116f3752a85", "@pshadow:off"): ("fcac255f0bef6ad5", point_shadow_gs_off),
    ("bd83035c9bd391b5", "@pshadow:off"): ("47b4a41d8cf613d2", point_shadow_gs_off),
    ("c5164c5bb3cbef64", "@pshadow:off"): ("2e390b667ffc5b45", point_shadow_gs_off),
    ("c5efcd931f46b789", "@pshadow:off"): ("8d0fd9ad0ee60fd8", point_shadow_gs_off),
    ("c93140f9f6f7f69c", "@pshadow:off"): ("d137a1d38615ebc9", point_shadow_gs_off),
    ("d18ebb2705a702b3", "@pshadow:off"): ("2431e6cc7e37303c", point_shadow_gs_off),
    ("d6cd365d28dfc456", "@pshadow:off"): ("2e390b667ffc5b45", point_shadow_gs_off),
    ("d7c3c17e9ea573ac", "@pshadow:off"): ("863f5cfa1ad83cbf", point_shadow_gs_off),
    ("d8d9e3a56e1c1a52", "@pshadow:off"): ("e81f2eb1ff72ea8a", point_shadow_gs_off),
    ("dc18a9c55e8eaae3", "@pshadow:off"): ("e9c223b9e83499ae", point_shadow_gs_off),
    ("dc30795bc019a9d4", "@pshadow:off"): ("fcac255f0bef6ad5", point_shadow_gs_off),
    ("e07e2e3f8977d56c", "@pshadow:off"): ("7b47b26ae446af65", point_shadow_gs_off),
    ("e4927f584d8686a5", "@pshadow:off"): ("d5cb0306238689dd", point_shadow_gs_off),
    ("ed66740cade49102", "@pshadow:off"): ("54664920c077ff23", point_shadow_gs_off),
    ("f33f6acbc16a7520", "@pshadow:off"): ("47b4a41d8cf613d2", point_shadow_gs_off),
    ("96c502615018e980", "@pshadow:off"): ("65fd76156e00015d", point_shadow_vs_off),
    ("ed0797f7f12ddf85", "@pshadow:off"): ("b1bf4ebcd377767d", point_shadow_vs_off),
    ("564b9b49a4dc182f", "@pshadow:off"): ("6ee9e3de8425530e", point_shadow_vs_off),
    ("a40a3bd2d9222702", "@pshadow:off"): ("3eb7013a2ae05f45", point_shadow_vs_off),
})


RULES.update({
    ("340ae88bf58bb08a", "@pshadow:off"): ("e14cd865fb7e3dc0", point_shadow_projection_off),
    ("da7de4c2495cd922", "@pshadow:off"): ("2ae9cce08d1a6ce2", point_shadow_lighting_off),
    ("e90ef4c1ed5be35d", "@pshadow:off"): ("0e5ccc639e00570a", point_shadow_lighting_off),
    ("044d32ed27dea51e", "@contact:off"): ("ab59c1868048b6b6", deferred_contact_off),
    ("08dc9fd2ed6a0ebc", "@contact:off"): ("efcbbce10aea6a72", deferred_contact_off),
    ("0d495619ba90aafb", "@contact:off"): ("073b009c4ce4c83b", deferred_contact_off),
    ("0dae808ab4c71044", "@contact:off"): ("a93853a127fa4d22", deferred_contact_off),
    ("47881f7b5b71dd8a", "@contact:off"): ("036d2de2cdc8efb7", deferred_contact_off),
    ("8cd85f038492bc45", "@contact:off"): ("67afab299918a971", deferred_contact_off),
    ("94fb779958f0876f", "@contact:off"): ("6c18a64b2838bd8c", deferred_contact_off),
    ("9e955aedc6c1e056", "@contact:off"): ("2df07b7e00548d56", deferred_contact_off),
    ("ac878e50ec57a577", "@contact:off"): ("ef03a9c8c451694f", deferred_contact_off),
    ("b45e21eae057cfcc", "@contact:off"): ("cd97da164c518c7b", deferred_contact_off),
    ("dfe45db140cfcde7", "@contact:off"): ("c4c5d87eb43ba3cb", deferred_contact_off),
    ("f9394b2088ffe9e5", "@contact:off"): ("428869c5e6b75208", deferred_contact_off),
})


# Native input layouts for legacy recipes that schedule their own word loads.
# Match both the source key and the recipe before applying one of these offsets.
NATIVE_LAYOUTS = {
    environment_fast: NativeLayout(
        spans=(
            (655, 932, 160), (932, 935, 176), (935, 937, 184), (937, 1032, 213),
            (1032, 1047, 252), (1047, 1171, 266), (1171, 1172, 290), (1172, 1173, 305),
            (1174, 1743, 318),
        ),
        temps=(
            (1, 174, 0), (190, 193, 0), (201, 203, 0), (232, 299, 0), (338, 348, 0),
            (362, 417, 0), (441, 442, 0), (457, 458, 0), (469, 470, -11), (472, 753, 0),
        ),
        float_aliases=(469,),
    ),
    capture_fast: NativeLayout(
        spans=(
            (850, 1092, 160), (1092, 1096, 184), (1096, 1181, 213), (1181, 1338, 268),
            (1338, 1340, 292), (1344, 1352, 319), (1353, 2242, 319),
        ),
        temps=(
            (1, 153, 0), (177, 181, 0), (210, 274, 0), (329, 407, 0), (431, 433, 0),
            (439, 440, -6), (447, 448, -13), (460, 461, -25), (462, 463, -26), (464, 943, 0),
        ),
        float_aliases=(439, 447, 460, 462),
    ),
    decal_normal: NativeLayout(
        spans=(
            (316, 330, 55), (330, 331, 63), (331, 714, 68), (714, 715, 69), (715, 719, 88),
            (719, 722, 110), (722, 775, 112),
        ),
        temps=(
            (1, 15, 0), (23, 24, 0), (29, 228, 0), (229, 230, 0), (249, 253, 0), (275, 278, 0),
            (280, 298, 0),
        ),
    ),
    decal_volume: NativeLayout(
        spans=(
            (423, 446, 71), (446, 448, 79), (453, 471, 106), (471, 474, 114), (474, 475, 122),
            (475, 510, 130), (510, 511, 132), (511, 944, 137), (944, 989, 139),
        ),
        temps=(
            (1, 20, 0), (28, 30, 0), (43, 45, -13), (51, 54, -19), (62, 80, 0), (88, 91, 0),
            (99, 100, 0), (108, 143, 0), (145, 146, 0), (151, 399, 0), (401, 420, 0),
        ),
        float_aliases=(43, 44, 51, 52, 53),
    ),
    lightmap_variant: NativeLayout(
        spans=(
            (321, 331, 58), (331, 332, 61), (332, 333, 69), (333, 716, 74), (716, 717, 75),
            (717, 721, 94), (721, 752, 116), (752, 782, 118),
        ),
        temps=(
            (1, 11, 0), (14, 15, 0), (23, 24, 0), (29, 234, 0), (235, 236, 0), (255, 259, 0),
            (281, 300, 0), (302, 306, 0),
        ),
    ),
    lightmap_a: NativeLayout(
        spans=(
            (312, 315, 55), (315, 325, 63), (325, 693, 68), (693, 694, 70), (694, 698, 88),
            (698, 729, 110), (729, 759, 112),
        ),
        temps=(
            (1, 4, 0), (12, 22, 0), (27, 222, 0), (224, 225, 0), (243, 247, 0), (269, 288, 0),
            (290, 294, 0),
        ),
    ),
    lightmap_b: NativeLayout(
        spans=(
            (320, 323, 55), (323, 333, 63), (333, 711, 68), (711, 712, 70), (712, 716, 88),
            (716, 747, 110), (747, 777, 112),
        ),
        temps=(
            (1, 4, 0), (12, 22, 0), (27, 230, 0), (232, 233, 0), (251, 255, 0), (277, 296, 0),
            (298, 302, 0),
        ),
    ),
    volume_mask: NativeLayout(
        spans=(
            (396, 408, 40), (413, 417, 51), (418, 426, 68), (426, 427, 70), (427, 911, 75),
            (911, 942, 77),
        ),
        temps=(
            (1, 9, 0), (14, 16, -5), (22, 25, -11), (25, 29, 0), (37, 38, -8), (47, 55, 0),
            (57, 58, 0), (63, 353, 0), (355, 360, 0),
        ),
        float_aliases=(14, 15, 22, 23, 24, 37),
    ),
    volume_mask_variant: NativeLayout(
        spans=(
            (459, 480, 62), (480, 490, 78), (490, 521, 86), (524, 535, 91), (540, 543, 102),
            (549, 586, 112), (586, 587, 114), (587, 1016, 119), (1016, 1061, 121),
        ),
        temps=(
            (1, 18, 0), (34, 44, 0), (52, 83, 0), (88, 91, -5), (91, 102, 0), (107, 110, -5),
            (115, 117, -10), (118, 121, 0), (126, 129, -5), (134, 137, -10), (137, 174, 0),
            (176, 177, -2), (182, 426, 0), (428, 447, 0),
        ),
        float_aliases=(88, 89, 90, 107, 108, 109, 115, 116, 126, 127, 128, 134, 135, 136),
    ),
    lightmap_c: NativeLayout(
        spans=(
            (329, 352, 55), (352, 353, 63), (353, 722, 68), (722, 723, 69), (723, 726, 70),
            (726, 728, 88), (728, 789, 112),
        ),
        temps=(
            (1, 20, 0), (28, 29, 0), (34, 230, 0), (231, 232, 0), (233, 236, 0), (254, 256, 0),
            (280, 303, 0),
        ),
    ),
    decals_a: NativeLayout(
        spans=(
            (330, 332, 57), (332, 333, 60), (333, 343, 68), (344, 739, 72), (739, 740, 74),
            (740, 744, 92), (744, 775, 114), (775, 805, 116),
        ),
        temps=(
            (1, 3, -1), (6, 7, -4), (15, 25, -12), (28, 29, -15), (30, 242, -16), (244, 245, -18),
            (263, 267, -36), (289, 308, -58), (310, 314, -60),
        ),
        float_aliases=(28,),
        material_rows=(
            (5, 2, 1, [(64, 12)]), (12, 2, 2, [(), (4,), (8,)]), (29, 2, 12, [(4,)]),
            (248, 3, 225, [(), (4,), (8,), (12,)]), (259, 3, 226, [(), (4,), (8,), (12,)]),
            (274, 3, 230, [(), (4,), (8,), (12,)]), (285, 3, 229, [(), (4,), (8,), (12,)]),
        ),
        material_flag=(309, 0),
        material_alias=(343, 13, 12),
    ),
    decals_b: NativeLayout(
        spans=(
            (333, 344, 55), (344, 376, 63), (376, 745, 68), (745, 746, 69), (746, 748, 81),
            (748, 750, 88), (750, 781, 110), (781, 811, 112),
        ),
        temps=(
            (1, 8, -1), (16, 48, -9), (53, 242, -14), (243, 244, -15), (256, 258, -27),
            (265, 267, -34), (289, 308, -56), (310, 314, -58),
        ),
        material_rows=(
            (13, 2, 6, [(), (4,), (8,)]), (51, 2, 38, [(), (4,)]),
            (252, 3, 228, [(), (4,), (8,), (12,)]), (261, 3, 227, [(), (4,), (8,), (12,)]),
            (274, 3, 232, [(), (4,), (8,), (12,)]), (285, 3, 231, [(), (4,), (8,), (12,)]),
        ),
        material_flag=(309, 3),
    ),
    decals_c: NativeLayout(
        spans=(
            (348, 385, 55), (385, 401, 63), (401, 760, 68), (760, 762, 70), (762, 765, 88),
            (765, 766, 99), (766, 797, 110), (797, 827, 112),
        ),
        temps=(
            (1, 38, -1), (46, 62, -9), (67, 255, -14), (257, 259, -16), (277, 280, -34),
            (291, 292, -45), (303, 322, -56), (324, 328, -58),
        ),
        material_rows=(
            (43, 2, 33, [(), (4,), (8,)]), (65, 2, 51, [(), (4,)]),
            (262, 3, 240, [(), (4,), (8,), (12,)]), (273, 3, 241, [(), (4,), (8,), (12,)]),
            (287, 3, 245, [(), (4,), (8,), (12,)]), (299, 3, 246, [(), (4,), (8,), (12,)]),
        ),
        material_flag=(323, None),
    ),
    forward: NativeLayout(
        spans=(
            (1028, 1043, 88), (1043, 1044, 91), (1044, 1045, 92), (1045, 1047, 107),
            (1047, 1081, 115), (1081, 1147, 148), (1149, 1150, 178), (1150, 1177, 184),
            (1178, 1198, 186), (1199, 1202, 186), (1203, 1447, 186), (1448, 2011, 186),
            (2012, 2555, 186),
        ),
        temps=(
            (1, 11, 0), (14, 15, 0), (16, 17, 0), (32, 34, 0), (42, 69, 0), (102, 149, 0),
            (154, 155, -5), (156, 157, 62), (181, 182, 0), (188, 215, 0), (218, 219, 4),
            (219, 1036, 0),
        ),
        float_aliases=(154, 156),
    ),
    forward_variant: NativeLayout(
        spans=(
            (1028, 1041, 85), (1041, 1042, 92), (1042, 1043, 100), (1043, 1044, 101),
            (1044, 1076, 109), (1076, 1147, 142), (1149, 1150, 172), (1150, 1177, 178),
            (1178, 1198, 180), (1199, 1202, 180), (1203, 1447, 180), (1448, 2011, 180),
            (2012, 2555, 180),
        ),
        temps=(
            (1, 9, 0), (16, 17, 0), (25, 26, 0), (27, 28, 0), (36, 61, 0), (94, 146, 0),
            (151, 152, -5), (153, 154, 62), (178, 179, 0), (185, 212, 0), (215, 216, 4),
            (216, 1033, 0),
        ),
        float_aliases=(151, 153),
    ),
}


NATIVE_SWAP_PINS = {
    ('da326343f500e654', environment_fast): '936579632b775f2b',
    ('b6e377d0c80a4e27', capture_fast): '120c438c613b403b',
    ('afd5f7755056f439', decal_normal): 'd005b65e52ef37c0',
    ('63a2433aa3299044', decal_volume): 'd45186d25aa405b6',
    ('1fee3621379f1074', lightmap_variant): '3ab78b45ce71a060',
    ('37de5f8398d4ac8d', lightmap_a): '92f5aea29037b230',
    ('3c04dd85381b16e2', lightmap_b): 'b2042a699f05a533',
    ('4f095a9c1b333a0e', lightmap_a): '029edc590b48a8ec',
    ('98b0d332a52a8156', volume_mask): '2a631e612397def0',
    ('da3524bca28f4d39', volume_mask_variant): '39af77474cd6443d',
    ('d2de59fe949baf3b', lightmap_c): '2f42249c3f687348',
    ('709da21456d34456', decals_a): 'b5ed08bb0c26a1e3',
    ('2d765114092d72c5', decals_b): '6205cb5cf9a7adba',
    ('da8c17ddd43b565e', decals_c): '05ddbc74360f73d2',
    ('15a98045e53ece7a', forward): '635ebba3a944c156',
    ('58d85cfb7568f846', forward_variant): 'a8b3db22c72bc88d',
}


def swaps(delta_only=False, balanced=False):
    """Use the profile as the sole authority for destination hashes."""
    skin_pins = None
    for path in sorted((PROFILE / "patches").glob("*.ini")):
        if "37" <= path.name[:2] <= "45":
            for line in path.read_text(encoding="utf-8").splitlines():
                if line.lstrip().startswith("shader_swap"):
                    option, key, destination = line.split("=", 1)[1].split()[:3]
                    if balanced and (key, option) not in BALANCED:
                        continue
                    if option == "@gbuffer:fast" and key in GBUFFER_DELTA:
                        expected, transform = GBUFFER_DELTA[key]
                    elif delta_only:
                        continue
                    elif option == "@skin:4bone":
                        if skin_pins is None:
                            skin_pins = {key: spec[0] for key, spec in stock_specs().items()}
                            # This sibling has no original-key override in stock.tsv.
                            skin_pins["2c9526e9d88643ec"] = "358b02bc0b42adb7"
                        expected, transform = skin_pins[key], four_bone_skin
                    else:
                        expected, transform = RULES[key, option]
                    yield key, expected, transform, destination


def translation_digests(data):
    """Keep exact cache hits and accept the same GLSL from either .NET platform."""
    lf = data.replace(b"\r\n", b"\n")
    crlf = lf.replace(b"\n", b"\r\n")
    variants = {data, lf, crlf}
    # Declarations.AppendHelperFunction inserts LF resources verbatim inside
    # Windows CRLF output, including the light volume shader's MultiplyHighU32.
    if b" Helper_" in crlf:
        variants.add(re.sub(rb"(?ms)^\w+ Helper_\w+\([^\r\n]*\)\r\n\{.*?^\}",
                            lambda m: m[0].replace(b"\r\n", b"\n"), crlf))
    return {digest(variant) for variant in variants}


def translated_source(folder, key):
    path = folder / (key + ".glsl.gz")
    if path.is_file():
        return gzip.decompress(path.read_bytes())
    return (folder / (key + ".glsl")).read_bytes()


STOCK_TRANSFORMS = {
    "cube": reuse_cube_lod,
    "geometry": point_cubemap_sequential,
    "overlays": guarded_post_overlays,
    "secondary": secondary_normal_taps,
    "skin": sequential_skin_rows,
    "shadow_skin": wave5_shadow_skin,
}


def stock_specs():
    specs = {}
    for line in (PROFILE / "stock.tsv").read_text(encoding="ascii").splitlines():
        key, expected, target, transform, _ = line.split()
        specs[key] = expected, target, STOCK_TRANSFORMS[transform]
    return specs


def prepare_stock(folder, out, keys):
    """Reproduce verified original-key entries from the pinned translations."""
    specs = stock_specs()
    keys = keys or sorted(specs)
    generated = {}
    for key in keys:
        expected, target, transform = specs[key]
        data = translated_source(folder, key)
        if expected not in translation_digests(data):
            raise ValueError(f"Unexpected translation for stock {key}: {digest(data)}")
        lines = transform(data.decode("utf-8").splitlines())
        result = ("\n".join(lines) + "\n").encode("utf-8")
        if digest(result) != target:
            raise ValueError(f"Stock {key} expected {target}, got {digest(result)}")
        generated[key] = result
    out.mkdir(parents=True, exist_ok=True)
    for key, result in generated.items():
        (out / (key + ".glsl")).write_bytes(result)
    print(f"Prepared {len(generated)} original-key shaders in {out}")


def swap_transform(key, expected, transform, pins):
    if expected in pins:
        return transform
    native = NATIVE_SWAP_PINS.get((key, transform))
    if native in pins:
        return partial(transform, layout=NATIVE_LAYOUTS[transform])
    if transform in (environment_lite, capture_lite, environment_hot, capture_hot,
                     environment_diffuse, capture_diffuse) and NATIVE_LITE.get(key) in pins:
        return transform
    return None


def prepare(folder, out, delta_only=False, balanced=False):
    pairs = []
    pending = {}
    for key, expected, transform, destination in swaps(delta_only, balanced):
        path = folder / (key + ".glsl.gz")
        try:
            data = translated_source(folder, key)
        except FileNotFoundError:
            # Partial dumps can still reproduce the manifest from pinned outputs.
            data = None
        if data is not None:
            transform = swap_transform(key, expected, transform, translation_digests(data))
        if data is None or transform is None:
            # Reuse only the exact pinned output if a translation is missing or
            # comes from a different translator revision.
            cached = PROFILE / "custom_shaders" / (destination + ".glsl")
            if not cached.is_file():
                cached = out / cached.name
            if not cached.is_file():
                if data is None:
                    print(f"Skipping missing translation {path.name}")
                    continue
                raise ValueError(f"Unexpected translation for {key}, expected {expected}, got {digest(data)}")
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
    group.add_argument("--stock-only", nargs="*", metavar="KEY",
                       help="Prepare pinned original-key shaders, or all when keys are omitted")
    group.add_argument("--balanced-only", action="store_true",
                       help="Build the balanced v262144 delta and write delta.tsv in --out")
    group.add_argument("--delta-only", action="store_true",
                        help="Prepare only the v262144 G-buffer expansion and write "
                             "delta.tsv (original and replacement keys, no header) in --out")
    args = parser.parse_args()
    if (args.delta_only or args.balanced_only or args.stock_only is not None) and args.out is None:
        parser.error("incremental builds require --out")
    if args.stock_only is not None:
        prepare_stock(args.glsl_dir, args.out, args.stock_only)
    else:
        prepare(args.glsl_dir, args.out or PROFILE / "custom_shaders", args.delta_only, args.balanced_only)


if __name__ == "__main__":
    main()
