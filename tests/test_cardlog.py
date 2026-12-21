"""Build and run the portable swap-slot allocator tests."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from _c_sanitizers import can_link_sanitizer

ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc')


@unittest.skipUnless(shutil.which(CC), 'host C compiler required')
class CardLog(unittest.TestCase):
    def build_and_run(self, *flags):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / ('cardlog.exe' if os.name == 'nt' else 'cardlog')
            subprocess.run([CC, '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                            *flags, '-I', str(ROOT / 'include'), str(ROOT / 'tests/cardlog.c'),
                            '-o', str(binary)], check=True, timeout=60)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('cardlog passed', result.stdout)

    def test_slot_allocation(self):
        self.build_and_run()

    def test_with_sanitizers(self):
        flag = '-fsanitize=address,undefined'
        if not can_link_sanitizer(CC, flag):
            self.skipTest(f'{CC} cannot link with {flag}')
        self.build_and_run(flag, '-fno-omit-frame-pointer')


if __name__ == '__main__':
    unittest.main()
