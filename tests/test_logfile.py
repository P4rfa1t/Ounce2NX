"""The log file (src/runtime/logfile.c) on the host: when its lines go to
the card, a forced write, a full buffer, and the move to the pack store's session."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from _c_sanitizers import can_link_sanitizer

ROOT = Path(__file__).resolve().parents[1]


class SanitizerProbe(unittest.TestCase):
    @patch('_c_sanitizers.subprocess.run')
    def test_rejects_runtime_initialization_failure(self, run):
        run.side_effect = [subprocess.CompletedProcess([], 0), subprocess.CompletedProcess([], 1)]
        self.assertFalse(can_link_sanitizer('probe-cc-runtime-failure', '-fsanitize=address'))
        compile_call, runtime_call = run.call_args_list
        self.assertEqual(compile_call.args[0][-1], runtime_call.args[0][0])
        self.assertGreater(compile_call.kwargs['timeout'], 0)
        self.assertGreater(runtime_call.kwargs['timeout'], 0)

    @patch('_c_sanitizers.subprocess.run')
    def test_rejects_compile_and_runtime_timeouts(self, run):
        for phase, preceding in (('compile', []), ('runtime', [subprocess.CompletedProcess([], 0)])):
            with self.subTest(phase=phase):
                run.reset_mock()
                run.side_effect = [*preceding, subprocess.TimeoutExpired([], 1)]
                self.assertFalse(can_link_sanitizer(f'probe-cc-{phase}-timeout', '-fsanitize=address'))
                self.assertEqual(run.call_count, len(preceding) + 1)


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'host C compiler required')
class LogFile(unittest.TestCase):
    def build_and_run(self, flags=()):
        cc = os.environ.get('CC', 'cc')
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'logfile.exe'
            subprocess.run([cc, '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-O1', '-g',
                            '-Wall', '-Wextra', '-Werror', *flags,
                            '-I', str(ROOT / 'tests/logfile'), '-I', str(ROOT / 'include'),
                            str(ROOT / 'tests/logfile.c'), str(ROOT / 'src/runtime/logfile.c'),
                            str(ROOT / 'src/common/logkeep.c'),
                            '-o', str(exe)], check=True)
            work = Path(d) / 'work'
            work.mkdir()
            r = subprocess.run([str(exe), str(work)], capture_output=True, text=True,
                               timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('logfile: ok', r.stdout)

    def test_c11(self):
        self.build_and_run()

    def test_under_address_and_undefined(self):
        cc = os.environ.get('CC', 'cc')
        flag = '-fsanitize=address,undefined'
        if not can_link_sanitizer(cc, flag):
            self.skipTest(f'{cc} cannot build and run a probe with {flag}')
        self.build_and_run((flag,))


if __name__ == '__main__':
    unittest.main()
