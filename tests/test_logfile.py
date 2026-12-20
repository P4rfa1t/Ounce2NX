"""The log file (src/runtime/logfile.c) on the host, under sanitizers: when its lines go to
the card, a forced write, a full buffer, and the move to the pack store's session."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'host C compiler required')
class LogFile(unittest.TestCase):
    def test_under_address_and_undefined(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'logfile'
            subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O1', '-g', '-Wall',
                            '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I', str(ROOT / 'tests/logfile'), '-I', str(ROOT / 'include'),
                            str(ROOT / 'tests/logfile.c'), str(ROOT / 'src/runtime/logfile.c'),
                            '-o', str(exe)], check=True)
            work = Path(d) / 'work'
            work.mkdir()
            r = subprocess.run([str(exe), str(work)], capture_output=True, text=True,
                               timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('logfile: ok', r.stdout)


if __name__ == '__main__':
    unittest.main()
