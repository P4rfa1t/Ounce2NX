"""When the log's lines go to the SD card (o2n/logflush.h), on the host under sanitizers."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

from _c_sanitizers import can_link_sanitizer

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'host C compiler required')
class LogFlush(unittest.TestCase):
    def build_and_run(self, flags=()):
        cc = os.environ.get('CC', 'cc')
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'logflush.exe'
            subprocess.run([cc, '-std=c11', '-O1', '-g', '-Wall',
                            '-Wextra', '-Werror', *flags,
                            '-I', str(ROOT / 'include'), str(ROOT / 'tests/logflush.c'),
                            '-o', str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('logflush: ok', r.stdout)

    def test_c11(self):
        self.build_and_run()

    def test_under_address_and_undefined(self):
        cc = os.environ.get('CC', 'cc')
        flag = '-fsanitize=address,undefined'
        if not can_link_sanitizer(cc, flag):
            self.skipTest(f'{cc} cannot link with {flag}')
        self.build_and_run((flag,))


if __name__ == '__main__':
    unittest.main()
