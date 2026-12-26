"""Regression tests for shader tool checks, wrapper inputs and local clocks."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'scripts'), str(ROOT / 'tools/engine')]
import o2n_engine as engine

spec = importlib.util.spec_from_file_location('review_pack_game', ROOT / 'scripts/pack-game.py')
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)


class ReviewTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def test_toolkit_manifest_checks_translator_and_dependencies(self):
        xlate = self.root / 'external/xlate/o2n_xlate.dll'
        dep = self.root / 'external/xlate/dependency.dll'
        uam = self.root / 'external/bin/o2n-uam'
        for path in (xlate, dep, uam):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(path.name.encode())
        files = {p.relative_to(self.root).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                 for p in (xlate, dep, uam)}
        (self.root / 'external/toolkit.json').write_text(json.dumps({'files': files}))
        with patch.object(engine, 'REPO', str(self.root)):
            self.assertTrue(engine.shader_tools_current(str(uam), str(xlate))[0])
            dep.write_bytes(b'old')
            self.assertFalse(engine.shader_tools_current(str(uam), str(xlate))[0])

    def test_source_stamp_detects_old_and_changed_sources(self):
        for path in ('tools/shaders/xlate/code.cs', 'third_party/ryujinx-shader/dep.cs'):
            p = self.root / path
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(path.encode())
        build = self.root / 'scripts/build-shader-tools.sh'
        build.parent.mkdir()
        build.write_text('UAM_COMMIT=abcdef\n')
        out = self.root / 'external/xlate'
        out.mkdir(parents=True)
        h = hashlib.sha256(b'abcdef\n')
        for name in sorted(('tools/shaders/xlate/code.cs', 'third_party/ryujinx-shader/dep.cs')):
            digest = hashlib.sha256((self.root / name).read_bytes()).hexdigest()
            h.update((digest + '  ' + name + '\n').encode())
        stamp = out / '.o2n-stamp'
        with patch.object(engine, 'REPO', str(self.root)):
            stamp.write_text(h.hexdigest()[:16] + '-sc1-win-x64\n')
            self.assertFalse(engine.shader_tools_current('', str(out / 'o2n_xlate.dll'))[0])
            stamp.write_text(h.hexdigest()[:16] + '-sc1-map-nolink-win-x64\n')
            self.assertTrue(engine.shader_tools_current('', str(out / 'o2n_xlate.dll'))[0])
            (self.root / 'third_party/ryujinx-shader/dep.cs').write_bytes(b'changed')
            self.assertFalse(engine.shader_tools_current('', str(out / 'o2n_xlate.dll'))[0])

    def test_wrapper_inputs_track_metadata_template_and_fix(self):
        template = self.root / 'config/game.npdm.json'
        template.parent.mkdir()
        template.write_text('{}')
        fix = self.root / 'fix.pack'
        fix.write_bytes(b'first')
        prof = {'name': 'Example', 'folder': 'example', 'title_id': 1}
        with patch.object(pack, 'REPO', str(self.root)), patch.object(pack, 'runtime_version', return_value='1'), patch.dict(os.environ, {'O2N_WRAPPER_SHADER_FIX': str(fix)}):
            initial = pack.wrapper_inputs(prof)
            for key, value in (('author', 'New'), ('display_version', '2'), ('game_version', '3.2.0'),
                               ('gpu_mapped_buffers', 'on'), ('name.ja', 'New'),
                               ('save_size', 16384)):
                self.assertNotEqual(initial, pack.wrapper_inputs(dict(prof, **{key: value})))
            fix.write_bytes(b'second')
            changed = pack.wrapper_inputs(prof)
            self.assertNotEqual(initial, changed)
            template.write_text('{"changed": true}')
            self.assertNotEqual(changed, pack.wrapper_inputs(prof))

    def test_clock_values_are_not_paths_and_invalid_rejected(self):
        profile = self.root / 'games/example'
        profile.mkdir(parents=True)
        (profile / 'profile.ini').write_text('name = Example\nfolder = example\n')
        (profile / 'local.ini').write_text('handheld_clocks = retail\n')
        with patch.object(engine, 'REPO', str(self.root)):
            for value in ('retail', 'memory_1600', 'system'):
                engine.cmd_set_local(['example', 'handheld_clocks=' + value])
                self.assertIn('handheld_clocks = ' + value, (profile / 'local.ini').read_text())
            with self.assertRaises(engine.Failure):
                engine.cmd_set_local(['example', 'handheld_clocks=invalid'])
            self.assertIn('handheld_clocks = system', (profile / 'local.ini').read_text())


if __name__ == '__main__':
    unittest.main()
