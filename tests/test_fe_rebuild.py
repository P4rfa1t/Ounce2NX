"""Centered presets on synthetic GLSL. A private translation directory is optional."""
import gzip
import hashlib
import importlib.util
import math
import os
from pathlib import Path
import re
import random
import struct
import subprocess
import sys
import tempfile
import unittest


PROFILE = Path(__file__).resolve().parents[1] / 'games/fire-emblem-fortune-s-weave'
SCRIPT = PROFILE / 'prepare_shaders.py'
SPEC = importlib.util.spec_from_file_location('fe_rebuild', SCRIPT)
fe = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(fe)


def mappings():
    return [(opt[1:], key, dest) for path in (PROFILE / 'patches').glob('*.ini')
            for line in path.read_text(encoding='utf-8').splitlines()
            if line.startswith('shader_swap = ') for opt, key, dest in [line.split()[2:5]]]


class RebuildTests(unittest.TestCase):
    def test_rules(self):
        rows = mappings()
        self.assertEqual(len(rows), 466)
        self.assertEqual(len({(o, k) for o, k, _ in rows}), len(rows))
        self.assertEqual(len({v for _, _, v in rows}), 434)
        covered = set(fe.CENTERED_FORWARD) | set(fe.CENTERED_DEFERRED)
        self.assertEqual(len(covered), 55)
        for mode in ('fast', 'perf2'):
            self.assertEqual(covered, {k for o, k, _ in rows if o == 'spcf:' + mode and
                                       k != 'd3ed7186284839cb' and k not in set(fe.FORWARD) - {'5743b0078253f3ed'}})
        by_opt = {(o, k): v for o, k, v in rows}
        options = {line.split()[2]: line.split()[3]
                   for line in (PROFILE / "patches/21-shadow-filter.ini").read_text().splitlines()
                   if line.startswith("option = ")}
        self.assertEqual(options["spcf:ultra"], "on")
        self.assertEqual(options["spcf:perf2"], "off")
        self.assertEqual(options["spcf:noshadow"], "off")
        no_shadow = {k for o, k, _ in rows if o == "spcf:noshadow"}
        self.assertEqual(no_shadow, fe.NOSHADOW_KEYS)
        self.assertEqual(len(no_shadow), 149)
        self.assertTrue(set(fe.CENTERED_DEFERRED) <= no_shadow)
        self.assertTrue({k for o, k, _ in rows if o == "spcf:perf2"} <= no_shadow)
        self.assertEqual(by_opt['spcf:ultra', '35d12d6f98fa05e2'], 'dcea0d498851806c')
        self.assertEqual(by_opt['spcf:noshadow', '1eb211a364c3cb36'], '21eedc23af7513a1')
        self.assertEqual(no_shadow, {k for o, k, _ in rows if o == "spcf:ultra"})
        for key in fe.CENTERED_DEFERRED:
            if key != fe.DEFERRED:
                self.assertEqual(by_opt['spcf:perf2', key], by_opt['spcf:ultra', key])

    def test_separate_branches_and_reversed_radius(self):
        sampler = 'sampler2D(uvec2(floatBitsToUint(temp_1), 0u))'
        lines = [f'    temp_2 = 1.0 / float(textureSize({sampler}, 0).r);']
        for block in (10, 20):
            lines.append('{')
            for i in range(block, block + 5):
                u = f'fma(temp_2, fma(temp_3, {i}.0, temp_5), temp_6)'
                v = f'fma(temp_3, temp_2, temp_7)'
                lines.append(f'    temp_{i} = texture({sampler}, vec2({u}, {v})).x;')
            lines.append('}')
        groups = fe.shadow_groups(lines, True)
        self.assertEqual(len(groups), 2)
        for fast, count in ((True, 8), (False, 2)):
            result = fe.centered_filter(lines, groups, fast, True)
            self.assertEqual(result.count('texture('), count)
            self.assertIn('temp_24 = temp_20;', result)
        del lines[2]
        with self.assertRaises(ValueError):
            fe.shadow_groups(lines, True)

    def test_bad_input_rejected(self):
        with tempfile.TemporaryDirectory() as folder:
            key, pin = next(iter(fe.CENTERED_FORWARD.items()))
            (Path(folder) / (key + '.glsl.gz')).write_bytes(gzip.compress(b'wrong input'))
            with self.assertRaisesRegex(ValueError, key):
                fe.source(Path(folder), key, pin)
            for key in ("c683452aca957fc6", "8f207704e19fce85", "201664085efbfcce",
                        "ee2444c53652b5a0", "a0c632d8b5fa925b"):
                path = Path(folder) / (key + ".glsl.gz")
                path.write_bytes(gzip.compress(b"wrong compute translation"))
                with self.assertRaisesRegex(ValueError, key):
                    list(fe.compute_variants(Path(folder)))
                path.unlink()
        with self.assertRaises(ValueError):
            fe.temporal_motion('')
        with self.assertRaises(ValueError):
            fe.three_tap_ao('')
        with self.assertRaises(ValueError):
            fe.deinterleave_off('void main() {}')
        with self.assertRaisesRegex(ValueError, 'three-layer G-buffer layout'):
            fe.compact_layered_material('void main() {}')
        with self.assertRaisesRegex(ValueError, 'G-buffer cutout exports'):
            fe.compact_cutout_normal('void main() {}')
        with self.assertRaisesRegex(ValueError, 'ultra deferred cascade layout'):
            fe.shared_deferred_cascades('void main() {}')
        for key in ('57293ab4de10f6a9', '5743b0078253f3ed'):
            with self.assertRaisesRegex(ValueError, key):
                fe.compact_global_forward('void main() {}', key)

    def test_diffuse_hemisphere_projection(self):
        def dot(a, b):
            return sum(x * y for x, y in zip(a, b))

        def unit(v):
            length = math.sqrt(dot(v, v))
            return tuple(x / length for x in v)

        def cross(a, b):
            return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
                    a[0] * b[1] - a[1] * b[0])

        def cube(v):
            scale = max(map(abs, v))
            return tuple(x / scale for x in v)

        # Cover ordinary directions and both pole branches of the tangent
        # frame. The unit-vector normalization cancels in cube projection,
        # and the PDF's cosine is the hemisphere sample's Z coordinate.
        rng = random.Random(42)
        normals = [(0, 0, 1), (0, 0, -1), (1, 0, 0), (0.001, 0.002, 1)]
        normals += [tuple(rng.uniform(-1, 1) for _ in range(3)) for _ in range(20)]
        for samples in (64, 128):
            radial = set()
            for i in range(samples):
                reverse = int(f"{i:032b}"[::-1], 2) / 2**32
                radial.add(reverse)
                z = math.sqrt(1 - reverse)
                angle = 2 * math.pi * i / samples
                x, y = math.sqrt(reverse) * math.cos(angle), math.sqrt(reverse) * math.sin(angle)
                for normal in normals:
                    n = unit(normal)
                    up = (1, 0, 0) if abs(n[2]) >= 0.999000013 else (0, 0, 1)
                    tangent = unit(cross(up, n))
                    bitangent = cross(n, tangent)
                    rotated = tuple(x * t + y * b + z * k for t, b, k in zip(tangent, bitangent, n))
                    self.assertAlmostEqual(dot(unit(rotated), n), z, places=12)
                    for stock, compact in zip(cube(unit(rotated)), cube(rotated)):
                        self.assertAlmostEqual(stock, compact, places=12)
            self.assertEqual(radial, {i / samples for i in range(samples)})

    def test_histogram_reduction(self):
        rng = random.Random(42)
        for counts in ([0] * 256, [1] * 256, [0xffffffff] * 256,
                       [3 if i in (0, 31, 32, 127, 255) else 0 for i in range(256)],
                       [rng.randrange(2**32) if rng.random() < 0.3 else 0 for _ in range(256)]):
            active = [i for i in range(1, 256) if counts[i]]
            expected = (min([255] + active), max([1] + active),
                        sum(counts[i] for i in active) & 0xffffffff)
            low, high, total = 255, 1, 0
            for base in range(0, 256, 32):
                values = [counts[i] if i else 0 for i in range(base, base + 32)]
                ballot = sum(1 << lane for lane, count in enumerate(values) if count)
                if ballot:
                    low = min(low, base + (ballot & -ballot).bit_length() - 1)
                    high = max(high, base + ballot.bit_length() - 1)
                    total = (total + sum(values)) & 0xffffffff
            self.assertEqual((low, high, total), expected)

    def test_gbuffer_packing_equivalence(self):
        def f32(value):
            return struct.unpack('<f', struct.pack('<f', value))[0]

        scale = f32(0.00392156886)
        for base in (0, 2):
            for emissive in (0, 16):
                packed = f32((base | emissive) * scale)
                split = f32((f32(0.00784313772) if base else 0.0) +
                            (f32(0.06274510176) if emissive else 0.0))
                self.assertEqual(packed, split)

        # The translated linear dither address selects bits 1 and 2 of
        # each coordinate, including the wrapped integer representation.
        for x in range(-16, 16):
            for y in range(-16, 16):
                packed = (12 & ((y & 0xffffffff) >> 1) << 2 |
                          -13 & ((x & 0xffffffff) >> 1) & 3)
                self.assertEqual((packed >> 2, packed & 3), ((y >> 1) & 3, (x >> 1) & 3))

        # Multiplication and the shift both operate in uint32 in the
        # original address calculation. The compact index retains all
        # 28 address bits even when the 48-byte stride wraps.
        limits = (0, 1, 2, 0x05555555, 0x05555556, 0x0fffffff,
                  0x10000000, 0x7fffffff, 0x80000000, 0xffffffff)
        for instance in limits:
            for offset in limits:
                old = ((instance + offset) * 48 & 0xffffffff) >> 4
                new = ((instance + offset) * 3) & 0x0fffffff
                self.assertEqual(old, new)

    def test_forward_global_environment(self):
        # Synthetic empty-list branches, including a separately initialized
        # direct-light term that must survive removal of the local loops.
        lines = ['void main()', '{', '    temp_20 = 0.5;']
        for first, count, sample in ((0, 7, 'textureLod(samplerCube(handle), direction, 0.0).x'),
                                     (7, 3, 'uintBitsToFloat(fp_s2.data[record])')):
            lines += ['    if (enabled)', '    {', '        do', '        {',
                      f'            temp_{first} = {sample};',
                      '        }', '        while (enabled);', '    }', '    else', '    {']
            lines += [f'        temp_{n} = 0.0;' for n in range(first, first + count)]
            lines += ['    }']
        lines += ['    out_attr0.x = temp_20 + ' + ' + '.join(f'temp_{n}' for n in range(10)) + ';',
                  '    out_attr0.w = 0.5;', '}']
        source = '\n'.join(lines)
        result = fe.forward_global_environment(source)
        self.assertNotIn('while', result)
        self.assertNotIn('samplerCube', result)
        self.assertNotIn('fp_s2.data', result)
        for n in range(10):
            self.assertIn(f'    temp_{n} = 0.0;', result)
        self.assertIn('temp_20 = 0.5;', result)
        self.assertIn('out_attr0.w = 0.5;', result)
        with self.assertRaises(ValueError):
            fe.forward_global_environment(source.replace('temp_0 = 0.0;', 'temp_0 = 1.0;'))
        with self.assertRaises(ValueError):
            fe.forward_global_environment(source.replace('while (enabled);', 'discard;'))

    def test_broad_forward_specular(self):
        source = ('    temp_0 = fma(temp_1, temp_2, temp_3);\n'
                  '    out_attr0.x = temp_4 + min(temp_0 * temp_5, 16.0);\n')
        result = fe.broad_forward_specular(source, 1)
        self.assertEqual(result, '    out_attr0.x = temp_4 + (temp_3 * 0.318309963);\n')
        with self.assertRaises(ValueError):
            fe.broad_forward_specular(source, 2)
        with self.assertRaises(ValueError):
            fe.broad_forward_specular(source.replace('fma(temp_1, temp_2, temp_3)', 'temp_1'), 1)
        dielectric = ('    out_attr0.x = temp_4 * '
                      'min(fma(temp_1, 0.959999979, 0.0399999991) * (temp_2 * temp_3), 16.0);\n')
        self.assertEqual(fe.broad_forward_specular(dielectric, 1),
                         '    out_attr0.x = temp_4 * (0.0399999991 * 0.318309963);\n')
        with self.assertRaises(ValueError):
            fe.broad_forward_specular(dielectric.replace('0.0399999991', '0.02'), 1)

    @unittest.skipUnless(os.environ.get('O2N_FE_TEST_GLSL'), 'requires local FE translations')
    def test_clean_rebuild(self):
        inputs = Path(os.environ['O2N_FE_TEST_GLSL'])
        expected = {(o, k): h for o, k, h in mappings()}
        entries = [(o, k, fe.digest(fe.clean(text))) for o, k, text in fe.variants(inputs)]
        self.assertCountEqual(entries, mappings())
        with tempfile.TemporaryDirectory() as folder:
            full, delta = Path(folder) / 'full', Path(folder) / 'delta'
            def generate(path, *args):
                return subprocess.check_output([sys.executable, '-I', '-B', SCRIPT, inputs,
                                                '--out', path, *args]).decode().splitlines()
            generate(full)
            for h in set(expected.values()):
                data = (full / (h + '.glsl')).read_bytes()
                self.assertEqual(hashlib.sha256(data).hexdigest()[:16], h)
            stocks = {'b379732fd2d58b51', '56298d779c82cf9f', 'e8c6740ddc1bbd9e',
                      'ab3eb3a6cadd4881'}
            self.assertTrue(all((full / (key + '.glsl')).is_file() for key in stocks))
            declarations = re.compile(r'(?ms)^layout [^;{]*(?:\{[^}]*\}[^;]*)?;')
            hotspots = {
                fe.DEFERRED: (1846, 88, 20, 19),
                '57293ab4de10f6a9': (1367, 88, 20, 19),
                '5743b0078253f3ed': (1507, 96, 20, 21),
            }
            compute_rows = [(opt, key, dest) for opt, key, dest in mappings()
                            if opt.startswith('ibl:') or key == 'a0c632d8b5fa925b']
            for opt, key, dest in compute_rows:
                with gzip.open(inputs / (key + '.glsl.gz'), 'rt', encoding='utf-8') as f:
                    original = f.read()
                replacement = (full / (dest + '.glsl')).read_text(encoding='utf-8')
                self.assertEqual(declarations.findall(original), declarations.findall(replacement))
                self.assertEqual(original.count('textureLod('), replacement.count('textureLod('))
                self.assertEqual(original.count('imageStore('), replacement.count('imageStore('))
                if key == 'c683452aca957fc6':
                    samples = 128 if opt == 'ibl:full' else 64
                    self.assertIn(f'i < {samples}u', replacement)
                    self.assertIn(f'1.0 / {samples}.0', replacement)
                    self.assertIn('bitfieldReverse(i)', replacement)
                    self.assertIn('pdf = fma(sampleCos,', replacement)
                    self.assertEqual(replacement.count('inversesqrt('), 2)
                elif key == '8f207704e19fce85':
                    self.assertIn('i < 128u', replacement)
                    self.assertIn('weight += temp_60;', replacement)
                    for sample in re.findall(r'textureLod\(.*?\.xyz;', original):
                        self.assertIn(sample, replacement)
                elif key == '201664085efbfcce':
                    self.assertNotIn('fun1(', replacement)
                    self.assertIn('temp_53 >= 4', replacement)
                    self.assertIn('sqrt(max(0.0, temp_61))', replacement)
                    assignments = r'^ +(temp_9[078] = .*;)$'
                    self.assertEqual(re.findall(assignments, original, re.M),
                                     re.findall(assignments, replacement, re.M))
                elif key == 'ee2444c53652b5a0':
                    self.assertCountEqual(original.splitlines(), replacement.splitlines())
                else:
                    self.assertIn('ballotARB(count != 0u)', replacement)
                    self.assertEqual(replacement.count('readInvocationARB('), 34)
                    self.assertEqual(original.count('barrier();'), replacement.count('barrier();'))
                    self.assertEqual(re.findall(r'^ +imageStore\(.*;$', original, re.M),
                                     re.findall(r'^ +imageStore\(.*;$', replacement, re.M))
                    marker = '    temp_288 ='
                    # The percentile scan and exposure adaptation are kept.
                    self.assertEqual(fe.clean(original)[fe.clean(original).index(marker):],
                                     replacement[replacement.index(marker):])
            uam = os.environ.get('O2N_FE_TEST_UAM')
            if uam:
                caps = dict(line.split() for line in (PROFILE / 'maxregs.txt').read_text().splitlines()
                            if line and not line.startswith('#'))
                for dest in {dest for _, _, dest in compute_rows}:
                    module = full / (dest + '.dksh')
                    env = dict(os.environ)
                    env.pop('O2N_UAM_MAXREG', None)
                    if dest in caps:
                        env['O2N_UAM_MAXREG'] = caps[dest]
                    subprocess.run([uam, '-s', 'comp', '-o', module, full / (dest + '.glsl')],
                                   env=env, check=True, capture_output=True)
                    data = module.read_bytes()
                    offset = struct.unpack_from('<I', data, 16)[0]
                    stage, _, gprs, _, _, scratch = struct.unpack_from('<6I', data, offset)
                    local_pos, local_neg, crs = struct.unpack_from('<3I', data, offset + 40)
                    self.assertEqual(stage, 5)
                    self.assertLessEqual(gprs, 32)
                    self.assertEqual((local_pos, local_neg), (0, 0))
                    self.assertEqual(scratch, crs)
                spec = importlib.util.spec_from_file_location(
                    'o2n_shbuild', PROFILE.parents[1] / 'tools/shaders/o2n_shbuild.py')
                shbuild = importlib.util.module_from_spec(spec)
                spec.loader.exec_module(shbuild)
                lighting = [('spcf:ultra', key, limits) for key, limits in hotspots.items()]
                lighting.append(('spcf:noshadow', fe.DEFERRED, (1585, 88, 20, 17)))
                for option, key, (instructions, gprs, warps, textures) in lighting:
                    dest = expected[option, key]
                    module = full / (dest + '.dksh')
                    env = dict(os.environ)
                    env.pop('O2N_UAM_MAXREG', None)
                    if dest in caps:
                        env['O2N_UAM_MAXREG'] = caps[dest]
                    subprocess.run([uam, '-s', 'frag', '-o', module, full / (dest + '.glsl')],
                                   env=env, check=True, capture_output=True)
                    metrics = shbuild.dksh_metrics(module)
                    with self.subTest(option=option, shader=key):
                        self.assertEqual(metrics.scratch, 0)
                        self.assertEqual(metrics.textures, textures)
                        self.assertLessEqual(metrics.instructions, instructions)
                        self.assertLessEqual(metrics.gprs, gprs)
                        self.assertGreaterEqual(metrics.warps, warps)
            layered = {'6125d3ebdbf8ca8b': 8, '517a48c05d196125': 8, '205fa2418b443bb4': 7}
            for key, dest in ((fe.DEFERRED, expected['spcf:ultra', fe.DEFERRED]),
                              ('4667d1ae128f4173', expected['gbuf:fast', '4667d1ae128f4173']),
                              ('445a848a654aa02a', expected['gbuf:fast', '445a848a654aa02a']),
                              *((key, expected['gbuf:fast', key]) for key in fe.GBUFFER_VERTEX),
                              ('41b4df634989248b', expected['gbuf:fast', '41b4df634989248b']),
                              ('52843aad17b9608c', expected['gbuf:fast', '52843aad17b9608c']),
                              ('c283b5dd97822fe2', expected['ao:off', 'c283b5dd97822fe2']),
                              ('b6726be4afc44691', expected['ao:off', 'b6726be4afc44691']),
                              *((key, expected['gbuf:fast', key]) for key in layered),
                              *((key, expected['spcf:ultra', key]) for key in sorted(fe.GLOBAL_FORWARD_KEYS)),
                              ('ab3eb3a6cadd4881', 'ab3eb3a6cadd4881')):
                with gzip.open(inputs / (key + '.glsl.gz'), 'rt', encoding='utf-8') as f:
                    original = f.read()
                replacement = (full / (dest + '.glsl')).read_text(encoding='utf-8')
                self.assertEqual(declarations.findall(original), declarations.findall(replacement))
                if key == fe.DEFERRED:
                    self.assertEqual(replacement.count('floatBitsToUint(shadowHandle)'), 1)
                    self.assertIn('if (shadowPass == 1 && !(temp_130 > 0.0)) break;', replacement)
                    self.assertIn('fma(visible - temp_569, temp_130, temp_569)', replacement)
                    self.assertEqual(replacement.count('textureLod(samplerCube'), 5)
                    for kind in ('0x8390', '0x9220', '0x9E00'):
                        self.assertIn(f'kind == {kind}', replacement)
                elif key in fe.GBUFFER_VERTEX:
                    # Only independent assignments move. Undo the exact
                    # modular address substitution before comparing every line.
                    if key == '442fa9b224505bfb':
                        replacement = replacement.replace(
                            'int(((uint(gl_InstanceID) + floatBitsToUint(vp_c0.data[100].y))'
                            ' * 3u) & 0x0fffffffu)',
                            '(gl_InstanceID + floatBitsToInt(vp_c0.data[100].y)) * 48')
                        replacement = re.sub(r'\btemp_7\b(?!;| =)', 'int(uint(temp_7) >> 4)',
                                             replacement)
                    self.assertCountEqual(original.splitlines(), replacement.splitlines())
                elif key in ('4667d1ae128f4173', '445a848a654aa02a'):
                    self.assertEqual(re.findall(r'^#pragma .*$', original, re.M),
                                     re.findall(r'^#pragma .*$', replacement, re.M))
                    self.assertEqual(re.findall(r'out vec4 (out_attr\d);', replacement),
                                     [f'out_attr{i}' for i in range(5)])
                    outputs = r'^ *out_attr\d\.\w = (?!intBitsToFloat\(undef\)).*;$'
                    if key == '4667d1ae128f4173':
                        outputs = r'^ *out_attr(?!2\.w)\d\.\w = .*;$'
                        self.assertIn('out_attr2.w = bits;', replacement)
                        self.assertIn('if (!temp_38)', replacement)
                    else:
                        self.assertIn('if (temp_42 <= 0.0)', replacement)
                        self.assertIn('fp_c1.data[(int(gl_FragCoord.y) >> 1) & 3]'
                                      '[(int(gl_FragCoord.x) >> 1) & 3]', replacement)
                        for temp in (0, 6, 7, 8, 13):
                            predicate = rf'^ +temp_{temp} = .*;$'
                            self.assertEqual(re.findall(predicate, original, re.M),
                                             re.findall(predicate, replacement, re.M))
                    self.assertCountEqual(re.findall(outputs, original, re.M),
                                          re.findall(outputs, replacement, re.M))
                    samples = r'^    temp_\d+ = texture\(.*;$'
                    self.assertEqual(re.findall(samples, replacement, re.M),
                                     [line for line in re.findall(samples, original, re.M)
                                      if 'fp_c7.data[1].x' not in line])
                    self.assertNotIn('in_attr2.', replacement)
                    self.assertNotIn('inversesqrt(', replacement)
                    for index, axis in zip(fe.GBUFFER[key][1], 'xyz'):
                        self.assertIn(f'    temp_{index} = in_attr1.{axis};', replacement)
                    cutout = r'^    if \([^\n]+\)\n    \{\n        discard;\n    \}'
                    self.assertEqual(re.findall(cutout, original, re.M),
                                     re.findall(cutout, replacement, re.M))
                elif key in ('41b4df634989248b', '52843aad17b9608c'):
                    outputs = r'^ *out_attr\d\.\w = (?!intBitsToFloat\(undef\)).*;$'
                    self.assertEqual(re.findall(outputs, original, re.M),
                                     re.findall(outputs, replacement, re.M))
                    self.assertEqual(replacement.count('texture('), original.count('texture(') - 1)
                    self.assertIn('gl_FrontFacing', replacement)
                    self.assertNotIn('in_attr2.', replacement)
                    self.assertEqual(original.count('discard;'), replacement.count('discard;'))
                    if key == '52843aad17b9608c':
                        self.assertIn('temp_3 = !(temp_2.w < 0.5);\n    if (!temp_3)\n'
                                      '    {\n        discard;\n    }', replacement)
                elif key in layered:
                    outputs = r'^    out_attr\d\.\w = .*;$'
                    if key == '205fa2418b443bb4':
                        # The flag encoding selects the same integer values as floats.
                        outputs = r'^    out_attr(?!2\.w)\d\.\w = .*;$'
                        self.assertIn('out_attr2.w = bits * ', replacement)
                        self.assertIn('bits = flags + (temp_90 ? 0.0 : 16.0);', replacement)
                        self.assertEqual(re.findall(r'out vec4 (out_attr\d);', replacement),
                                         [f'out_attr{i}' for i in range(5)])
                        self.assertEqual(re.findall(r'^#pragma .*$', original, re.M),
                                         re.findall(r'^#pragma .*$', replacement, re.M))
                        self.assertNotIn('sqrt(', replacement)
                    self.assertEqual(re.findall(outputs, original, re.M),
                                     re.findall(outputs, replacement, re.M))
                    samples = r'^    temp_\d+ = texture\(.*;$'
                    kept = [line for line in re.findall(samples, original, re.M)
                            if not re.search(r'fp_c7\.data\[(?:3\]\.[xz]|4\]\.x)\b', line)]
                    self.assertEqual(len(kept), layered[key])
                    self.assertEqual(re.findall(samples, replacement, re.M), kept)
                    self.assertNotIn('in_attr2.', replacement)
                    self.assertNotIn('inversesqrt(', replacement)
                    for index, axis in zip(fe.GBUFFER[key][1], 'xyz'):
                        self.assertIn(f'    temp_{index} = in_attr1.{axis};', replacement)
                    cutout = r'^    if \([^\n]+\)\n    \{\n        discard;\n    \}'
                    self.assertEqual(re.findall(cutout, original, re.M),
                                     re.findall(cutout, replacement, re.M))
                elif key == 'c283b5dd97822fe2':
                    self.assertNotIn('textureGather(', replacement)
                    self.assertNotIn('imageStore(', replacement)
                    self.assertIn('discard;', replacement)
                elif key == 'b6726be4afc44691':
                    self.assertNotIn('textureLod(', replacement)
                    self.assertNotIn('texture(', replacement)
                    self.assertEqual(replacement.count('imageStore('), 1)
                    self.assertIn('floatBitsToInt(temp_0)), vec4(1.0, 1.0, 0.0, 0.0)', replacement)
                elif key in fe.GLOBAL_FORWARD_KEYS:
                    self.assertNotIn('        do\n', replacement)
                    for access in ('fp_s1.data[', 'fp_s2.data[', 'fp_c14.data['):
                        self.assertNotIn(access, replacement)
                    self.assertEqual(replacement.count('textureLod(samplerCube'), 3)
                    for handle in ('fp_c6.data[0].x', 'fp_c6.data[0].z', 'fp_c6.data[5].x'):
                        self.assertIn(f'textureLod(samplerCube(uvec2(floatBitsToUint({handle})', replacement)
                    self.assertEqual(replacement.count('texture(sampler2D(uvec2(floatBitsToUint(cascadeHandle)'), 1)
                    self.assertIn('fp_c5.data[22][cascadeIndex]', replacement)
                    self.assertIn('fp_c5.data[23][cascadeIndex]', replacement)
                    outputs = r'^ *out_attr(?:0\.w|[123]\.\w) = .*;$'
                    self.assertEqual(re.findall(outputs, original, re.M),
                                     re.findall(outputs, replacement, re.M))
                    self.assertEqual(original.count('discard;'), replacement.count('discard;'))
                    self.assertEqual(original.count('textureLod(sampler3D'),
                                     replacement.count('textureLod(sampler3D'))
                    if key in fe.FORWARD_SPECULAR_LOBES:
                        self.assertNotIn(', 16.0)', replacement)
                    if key in hotspots:
                        self.assertEqual(len(re.findall(
                            r'textureLod\(samplerCube[^\n]*vec3\(temp_\d+, temp_\d+, -temp_\d+\)',
                            replacement)), 2)
            selected = Path(folder) / 'stock'
            generate(selected, '--stock-only', *sorted(stocks))
            for key in stocks:
                name = key + '.glsl'
                self.assertEqual((selected / name).read_bytes(), (full / name).read_bytes())
            rows = generate(delta, '--delta-only')
            self.assertEqual(len(rows), 87)
            for row in rows:
                key, dest = row.split('\t')
                self.assertIn((key, dest), [(k, h) for (_, k), h in expected.items()])
                name = dest + '.glsl'
                self.assertEqual((delta / name).read_bytes(), (full / name).read_bytes())


if __name__ == '__main__':
    unittest.main()
