"""The SD card's reads against the pack store's writes (o2n/cardq.h), on the host under
sanitizers."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

from _c_sanitizers import can_link_sanitizer

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'host C compiler required')
class CardQueue(unittest.TestCase):
    def build_and_run(self, flags=()):
        cc = os.environ.get('CC', 'cc')
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'cardq.exe'
            subprocess.run([cc, '-std=c11', '-O1', '-g', '-Wall',
                            '-Wextra', '-Werror', *flags,
                            '-I', str(ROOT / 'include'), str(ROOT / 'tests/cardq.c'),
                            '-o', str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('cardq: ok', r.stdout)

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
