import contextlib
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import sdftp


class Deployment(unittest.TestCase):
    def test_fps_high_patch_condition(self):
        lines = [('profile', 'patch = @fps_high main+0x0 0x1 0x2')]
        with patch.object(sdftp, 'profile_lines', return_value=lines):
            self.assertEqual(sdftp.read_patches('.'), ([], ['@fps_high main+0x0 0x1 0x2']))
        for line, message in (
            ('patch = @fps_higher main+0x0 0x1 0x2', 'no option line above declares'),
            ('option = fps_high on High FPS', 'fps_high is a built-in patch condition'),
        ):
            lines = [('profile', line)]
            with self.subTest(line=line), patch.object(sdftp, 'profile_lines', return_value=lines):
                with contextlib.redirect_stderr(io.StringIO()) as err, self.assertRaises(SystemExit):
                    sdftp.read_patches('.')
                self.assertIn(message, err.getvalue())

    def test_optional_and_required(self):
        prof = {'shader_pack': __file__}
        optional = '@fx:on 0000000000000001 0000000000000002'
        present = '0000000000000001 0000000000000003'
        with patch.object(sdftp, 'pack_parts', return_value=[__file__]), \
                patch.object(sdftp, 'pack_keys', return_value={3}), \
                patch.dict('os.environ', O2N_STRICT_SWAPS='0'), \
                contextlib.redirect_stderr(io.StringIO()) as warning:
            self.assertEqual(sdftp.available_swaps('.', prof, [optional, present]), [present])
            self.assertIn('optional', warning.getvalue())
            with self.assertRaises(SystemExit):
                sdftp.available_swaps('.', prof, [optional], strict=True)
            with self.assertRaises(SystemExit):
                sdftp.available_swaps('.', prof, [optional, optional.split(' ', 1)[1]])
            self.assertEqual(sdftp.available_swaps('.', {}, [optional]), [optional])

    def test_all_optional_swaps_missing_from_pack(self):
        with tempfile.TemporaryDirectory() as tmp, patch.dict('os.environ', O2N_STRICT_SWAPS='0'), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as err:
            folder = Path(tmp)
            (folder / 'profile.ini').write_text('name = Test\nfolder = sample\ntitle_id = 1\n')
            pack = folder / 'shaders.pack'
            pack.write_bytes(struct.pack('<8sI4xQII', sdftp.PACK_MAGIC, 1, 1, 32, 4) + b'data')
            (folder / 'local.ini').write_text(f'shader_pack = {pack}\n', encoding='utf-8')
            (folder / 'patches').mkdir()
            patch_file = folder / 'patches' / '37-ambient-occlusion.ini'
            lines = ('option = ao:fast on Fast\noption = ao:off off Off\n'
                     'shader_swap = @ao:fast 0000000000000001 0000000000000002\n'
                     'shader_swap = @ao:off 0000000000000001 0000000000000003\n')
            patch_file.write_text(lines)
            _, data = sdftp.ini_text(tmp)
            self.assertIn('skipping missing optional shader_swap targets', err.getvalue())
            self.assertNotIn(b'shader_swap =', data)
            self.assertIn(b'option = ao:fast on Fast', data)

            patch_file.write_text(lines + 'unhandled_key = on\n')
            with self.assertRaises(SystemExit):
                sdftp.ini_text(tmp)
            self.assertIn('would leave out unhandled_key', err.getvalue())

    def test_fourth_core_ini(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            folder = Path(tmp) / 'sample'
            folder.mkdir()
            for value in (None, 'off', 'on', 'service'):
                line = f'fourth_core = {value}\n' if value else ''
                (folder / 'profile.ini').write_text('name = Test\nfolder = sample\ntitle_id = 1\n' + line)
                data = sdftp.ini_text(str(folder))[1]
                self.assertEqual([s for s in data.splitlines() if s.startswith(b'fourth_core =')],
                                 line.encode().splitlines())

    def test_frame_generation_target_ini(self):
        prof = {'name': 'Test', 'folder': 'sample', 'title_id': 1}
        for value in ('60', '45', '30', 'auto'):
            line = f'frame_generation_target = {value}'
            with self.subTest(value=value), \
                    patch.object(sdftp, 'read_profile', return_value=prof), \
                    patch.object(sdftp, 'profile_lines', return_value=[('profile', line)]), \
                    contextlib.redirect_stdout(io.StringIO()):
                _, data = sdftp.ini_text('.')
                self.assertIn(line.encode() + b'\n', data)
                sdftp.check_all_written('.', data.decode())

    def test_clock_ini(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            folder = Path(tmp) / 'sample'
            folder.mkdir()
            (folder / 'profile.ini').write_text('name = Test\nfolder = sample\ntitle_id = 1\n')
            for value in ('retail', 'system', 'memory_1600'):
                (folder / 'local.ini').write_text('handheld_clocks = ' + value + '\n')
                self.assertIn(('handheld_clocks = ' + value).encode(), sdftp.ini_text(str(folder))[1])
            (folder / 'local.ini').write_text('handheld_clocks = bad/path/system\n')
            with contextlib.redirect_stderr(io.StringIO()) as err, self.assertRaises(SystemExit):
                sdftp.ini_text(str(folder))
            self.assertIn('invalid handheld_clocks', err.getvalue())
