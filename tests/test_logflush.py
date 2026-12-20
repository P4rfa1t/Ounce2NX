"""When the log's lines go to the SD card (o2n/logflush.h), on the host under sanitizers."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'host C compiler required')
class LogFlush(unittest.TestCase):
    def build_and_run(self, sanitize):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'logflush'
            subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O1', '-g', '-Wall',
                            '-Wextra', '-Werror', '-pthread', f'-fsanitize={sanitize}',
                            '-I', str(ROOT / 'include'), str(ROOT / 'tests/logflush.c'),
                            '-o', str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('logflush: ok', r.stdout)

    def test_under_address_and_undefined(self):
        self.build_and_run('address,undefined')


if __name__ == '__main__':
    unittest.main()
