import contextlib
import gzip
import importlib.util
import io
from pathlib import Path
import tempfile
import unittest
from unittest import mock


SCRIPT = Path(__file__).resolve().parents[1] / "games/persona-3-reload/prepare_shaders.py"
spec = importlib.util.spec_from_file_location("p3r_prepare", SCRIPT)
prepare = importlib.util.module_from_spec(spec)
spec.loader.exec_module(prepare)


class ShaderCacheTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.folder = self.root / "input"
        self.folder.mkdir()
        self.profile = self.root / "profile"
        self.cache = self.profile / "custom_shaders"
        self.cache.mkdir(parents=True)
        self.source = b"synthetic source\n"
        self.result = b"synthetic replacement\n"
        self.key = "synthetic"
        self.destination = prepare.digest(self.result)
        (self.folder / (self.key + ".glsl.gz")).write_bytes(gzip.compress(self.source))
        (self.cache / (self.destination + ".glsl")).write_bytes(self.result)
        self.profile_patch = mock.patch.object(prepare, "PROFILE", self.profile)
        self.profile_patch.start()
        self.addCleanup(self.profile_patch.stop)
        self.swap_patch = mock.patch.object(
            prepare, "swaps", return_value=iter([(self.key, "wrong", None, self.destination)]))
        self.swap_patch.start()
        self.addCleanup(self.swap_patch.stop)

    def run_prepare(self, out, **kwargs):
        with contextlib.redirect_stdout(io.StringIO()):
            prepare.prepare(self.folder, out, **kwargs)

    def test_cache_hit_copies_and_records(self):
        out = self.root / "output"
        self.run_prepare(out, delta_only=True)
        self.assertEqual((out / (self.destination + ".glsl")).read_bytes(), self.result)
        self.assertEqual((out / "delta.tsv").read_text(), f"{self.key}\t{self.destination}\n")

    def test_balanced_cache_hit_counts(self):
        with mock.patch.object(prepare, "BALANCED", {(self.key, "option")}):
            self.run_prepare(self.root / "output", balanced=True)
        self.assertEqual((self.root / "output" / "delta.tsv").read_text(),
                         f"{self.key}\t{self.destination}\n")

    def test_cache_output_does_not_rewrite_shader(self):
        target = self.cache / (self.destination + ".glsl")
        with mock.patch.object(Path, "write_bytes", autospec=True, wraps=Path.write_bytes) as write:
            self.run_prepare(self.cache)
            write.assert_not_called()
        self.assertEqual(target.read_bytes(), self.result)

    def test_corrupt_cache_rejected_without_output(self):
        (self.cache / (self.destination + ".glsl")).write_bytes(b"corrupt\n")
        out = self.root / "output"
        with self.assertRaisesRegex(ValueError, "Corrupt local replacement"):
            self.run_prepare(out, delta_only=True)
        self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
