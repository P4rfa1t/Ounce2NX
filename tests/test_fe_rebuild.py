"""Centered presets on synthetic GLSL. A private translation directory is optional."""
import gzip
import hashlib
import importlib.util
import os
from pathlib import Path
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
        self.assertEqual(len(rows), 385)
        self.assertEqual(len({(o, k) for o, k, _ in rows}), len(rows))
        self.assertEqual(len({v for _, _, v in rows}), 296)
        covered = set(fe.CENTERED_FORWARD) | set(fe.CENTERED_DEFERRED)
        self.assertEqual(len(covered), 55)
        for mode in ('fast', 'sharp', 'perf', 'perf2'):
            self.assertEqual(covered, {k for o, k, _ in rows if o == 'spcf:' + mode and
                                       k != 'd3ed7186284839cb' and k not in set(fe.FORWARD) - {'5743b0078253f3ed'}})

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
        with self.assertRaises(ValueError):
            fe.temporal_motion('', True)
        with self.assertRaises(ValueError):
            fe.three_tap_ao('')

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
            stocks = {'b379732fd2d58b51', '56298d779c82cf9f', 'e8c6740ddc1bbd9e'}
            self.assertTrue(all((full / (key + '.glsl')).is_file() for key in stocks))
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
