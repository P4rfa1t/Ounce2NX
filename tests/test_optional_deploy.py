import contextlib
import io
from pathlib import Path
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
