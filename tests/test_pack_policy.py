"""Host checks for adaptive memory packing and profile-to-game.ini switches."""

import contextlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC", "cc")
if __name__ == "__main__":
    sys.path.insert(0, str(ROOT / "tests"))

from _c_sanitizers import can_link_sanitizer


@unittest.skipUnless(shutil.which(CC), "host C compiler required")
class PackPolicy(unittest.TestCase):
    def build_and_run(self, flags):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "pack_policy.exe"
            subprocess.run([CC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            *flags, "-I", str(ROOT / "include"),
                            str(ROOT / "tests/pack_policy.c"), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("pack policy passed", result.stdout)

    def test_bursts_back_off_while_packed_chunks_come_back(self):
        self.build_and_run([])

    def test_under_address_and_undefined_sanitizers(self):
        flag = "-fsanitize=address,undefined"
        if not can_link_sanitizer(CC, flag):
            self.skipTest(f"{CC} cannot link with {flag}")
        self.build_and_run([flag, "-fno-omit-frame-pointer"])


class GameIniPackSwitches(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        spec = importlib.util.spec_from_file_location("sdftp", ROOT / "scripts/sdftp.py")
        cls.sdftp = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.sdftp)

    def generate_ini(self, settings):
        with tempfile.TemporaryDirectory() as directory, contextlib.redirect_stdout(io.StringIO()):
            profile = Path(directory) / "profile.ini"
            profile.write_text("name = Pack Policy Test\nfolder = sample\ntitle_id = 1\n" + settings,
                               encoding="utf-8", newline="\n")
            folder, data = self.sdftp.ini_text(profile)
        return folder, data.decode()

    def test_profile_switches_are_written(self):
        expected = {"memory_pack_card_layout": "scatter", "memory_pack_card_read": "page",
                    "memory_pack_card_warm": "off", "memory_pack_card_readahead": "15",
                    "memory_pack_burst": "auto", "log_write_ms": "0", "log_sync_ms": "120000"}
        _, defaults = self.generate_ini("")
        for key in expected:
            self.assertNotIn(key, defaults)
        profile_values = dict(expected, memory_pack_card_readahead="017", log_sync_ms="0x1d4c0")
        folder, ini = self.generate_ini("".join(f"{key} = {value}\n"
                                               for key, value in profile_values.items()))
        self.assertEqual(folder, "sample")
        for key, value in expected.items():
            self.assertEqual(ini.splitlines().count(f"{key} = {value}"), 1)

    def test_invalid_profile_switches_are_rejected(self):
        for key, value in (("memory_pack_card_layout", "flat"), ("memory_pack_card_read", ""),
                           ("memory_pack_card_warm", "1"), ("memory_pack_card_readahead", "16"),
                           ("memory_pack_card_readahead", "08"), ("memory_pack_burst", "4"),
                           ("log_write_ms", "30001"), ("log_sync_ms", "-1")):
            with self.subTest(key=key, value=value), contextlib.redirect_stderr(io.StringIO()) as error:
                with self.assertRaises(SystemExit) as caught:
                    self.generate_ini(f"{key} = {value}\n")
                self.assertEqual(caught.exception.code, 1)
                self.assertIn(key, error.getvalue())


if __name__ == "__main__":
    unittest.main()
