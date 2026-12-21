"""The shader lists' ring (o2n/linering.h), on the host under sanitizers, the thread
sanitizer's included."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

from _c_sanitizers import can_link_sanitizer

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'host C compiler required')
class LineRing(unittest.TestCase):
    def build_and_run(self, sanitize):
        cc = os.environ.get('CC', 'cc')
        flag = f'-fsanitize={sanitize}'
        if not can_link_sanitizer(cc, flag):
            self.skipTest(f'{cc} cannot link with {flag}')
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'linering'
            subprocess.run([cc, '-std=gnu11', '-O1', '-g', '-Wall',
                            '-Wextra', '-Werror', '-pthread', flag,
                            '-I', str(ROOT / 'include'), str(ROOT / 'tests/linering.c'),
                            '-o', str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('linering: ok', r.stdout)

    def test_under_address_and_undefined(self):
        self.build_and_run('address,undefined')

    def test_under_thread(self):
        self.build_and_run('thread')


if __name__ == '__main__':
    unittest.main()
