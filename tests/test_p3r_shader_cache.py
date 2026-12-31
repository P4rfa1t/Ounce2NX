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

    def test_translation_pins_accept_lf_and_crlf(self):
        (self.cache / (self.destination + ".glsl")).unlink()
        source = self.folder / (self.key + ".glsl.gz")
        lf = self.source
        crlf = lf.replace(b"\n", b"\r\n")
        destination = prepare.digest(lf)
        out = self.root / "output"
        for pinned, translated in ((lf, crlf), (crlf, lf)):
            with self.subTest(pinned=pinned):
                source.write_bytes(gzip.compress(translated))
                rule = (self.key, prepare.digest(pinned), list, destination)
                with mock.patch.object(prepare, "swaps", return_value=[rule]):
                    self.run_prepare(out)
                self.assertEqual((out / (destination + ".glsl")).read_bytes(), lf)
                (out / (destination + ".glsl")).unlink()

    def test_alternate_layout_pin_accepts_line_endings_but_not_other_changes(self):
        (self.cache / (self.destination + ".glsl")).unlink()
        source = self.folder / (self.key + ".glsl.gz")
        native_pin = prepare.digest(self.source.replace(b"\n", b"\r\n"))
        destination = prepare.digest(self.source)
        rule = (self.key, "different default layout", list, destination)
        with (mock.patch.object(prepare, "environment_lite", list),
              mock.patch.dict(prepare.NATIVE_LITE, {self.key: native_pin}),
              mock.patch.object(prepare, "swaps", return_value=[rule])):
            out = self.root / "output"
            self.run_prepare(out)
            self.assertEqual((out / (destination + ".glsl")).read_bytes(), self.source)
            source.write_bytes(gzip.compress(self.source.replace(b" ", b"  ")))
            with self.assertRaisesRegex(ValueError, "Unexpected translation"):
                self.run_prepare(self.root / "rejected")


class AmbientOcclusionOptionTests(unittest.TestCase):
    def test_opt_in_off_keeps_fast_default_and_uses_unoccluded_output(self):
        patch = (SCRIPT.parent / "patches/37-ambient-occlusion.ini").read_text(encoding="utf-8")
        self.assertIn("option = ao:fast on ", patch)
        self.assertIn("option = ao:off off ", patch)
        self.assertIn("shader_swap = @ao:off df531fba14a47082 e9c085c274d8a6b8 ", patch)
        self.assertIs(prepare.RULES[("df531fba14a47082", "@ao:off")][1], prepare.ao_off)
        source = [f"synthetic line {i}" for i in range(400)]
        result = prepare.ao_off(source)
        self.assertEqual(result[:47], source[:47])
        self.assertEqual(result[47:], ["    // White means unoccluded in the scalar AO target.",
                                       "    out_attr0 = vec4(1.0);", "}"])


if __name__ == "__main__":
    unittest.main()
