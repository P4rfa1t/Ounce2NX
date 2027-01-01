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

    def test_translation_line_endings_preserve_pins_and_output(self):
        helper = b"uint Helper_Test(uint x)\n{\n    return x;\n}"
        lf = b"#version 450\n" + helper + b"\n\nvoid main() {}\n"
        crlf = lf.replace(b"\n", b"\r\n")
        mixed = crlf.replace(helper.replace(b"\n", b"\r\n"), helper)
        output = lf.replace(b"void main() {}", b"void main() { return; }")
        destination = prepare.digest(output)

        def transform(lines):
            self.assertEqual(lines, lf.decode().splitlines())
            return lines[:-1] + ["void main() { return; }"]

        variants = {"LF": lf, "CRLF": crlf, "embedded LF": mixed}
        for pin, pinned in variants.items():
            for layout, data in variants.items():
                rule = (self.key, prepare.digest(pinned), transform, destination)
                with self.subTest(pin=pin, layout=layout), mock.patch.object(prepare, "swaps", return_value=[rule]):
                    (self.folder / (self.key + ".glsl.gz")).write_bytes(gzip.compress(data))
                    out = self.root / pin / layout
                    self.run_prepare(out)
                    self.assertEqual((out / (destination + ".glsl")).read_bytes(), output)

    def test_changed_translation_without_cache_is_rejected(self):
        rule = (self.key, prepare.digest(self.source + b"changed\n"), None, self.destination)
        (self.cache / (self.destination + ".glsl")).unlink()
        with mock.patch.object(prepare, "swaps", return_value=[rule]), \
                self.assertRaisesRegex(ValueError, "Unexpected translation"):
            self.run_prepare(self.root / "output")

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


    def test_native_layout_reuses_the_legacy_recipe_without_cache(self):
        self.cache.rename(self.root / "disabled-cache")
        native = b"""#version 450
void main()
{
    int temp_4;
    precise float temp_5;
    int temp_6;
    temp_4 = LoadMultiNative(0, 0);
    temp_6 = LoadMultiNative(4, 0);
    temp_5 = intBitsToFloat(temp_4) + intBitsToFloat(temp_6);
}
"""
        result = b"""#version 450
void main()
{
    precise float temp_0;
    precise float temp_1;
    int temp_2;
    temp_0 = 1.0;
    temp_2 = 0;
    temp_1 = temp_0 + intBitsToFloat(temp_2);
}
"""
        layout = prepare.NativeLayout(spans=((0, 2, 8),), temps=((4, 6, -4),), float_aliases=(4,))
        destination = prepare.digest(result)

        def recipe(lines, *, layout=None):
            if layout is None:
                self.assertEqual(lines, self.source.decode().splitlines())
                return result.decode().splitlines()
            patch = prepare.Patch(lines, layout=layout)
            patch.add(1, "temp_0 = 1.0;", "temp_2 = 0;")
            patch.bind(0, 1, 2)
            patch.keep(1)
            return patch.finish()

        rule = (self.key, prepare.digest(self.source), recipe, destination)
        with (mock.patch.object(prepare, "swaps", return_value=[rule]),
              mock.patch.dict(prepare.NATIVE_SWAP_PINS, {(self.key, recipe): prepare.digest(native)}),
              mock.patch.dict(prepare.NATIVE_LAYOUTS, {recipe: layout})):
            for number, data in enumerate((self.source, native, native.replace(b"\n", b"\r\n"))):
                with self.subTest(number=number):
                    path = self.folder / (self.key + ".glsl.gz")
                    path.write_bytes(gzip.compress(data))
                    out = self.root / str(number)
                    self.run_prepare(out)
                    self.assertEqual((out / (destination + ".glsl")).read_bytes(), result)
            path.write_bytes(gzip.compress(native.replace(b"4, 0", b"8, 0")))
            with self.assertRaisesRegex(ValueError, "Unexpected translation"):
                self.run_prepare(self.root / "changed")

    def test_four_bone_shader_rebuilds_from_either_line_ending_without_cache(self):
        self.cache.rename(self.root / "disabled-cache")
        bone = "texelFetch(samplerBuffer(uvec2(floatBitsToUint(vp_c16.data[2].x), 0u))"
        primary = [f"    temp_{i} = in_attr3.{lane};" for i, lane in enumerate("xyzw")]
        primary += [f"    temp_{i + 4} = in_attr4.{lane};" for i, lane in enumerate("xyzw")]
        primary += [f"    temp_{i + 8} = {bone}, temp_0).xyzw;" for i in range(12)]
        secondary = [f"        temp_{i + 20} = in_attr{14 + attr}.{lane};"
                     for attr in range(2) for i, lane in enumerate("xyzw", 4 * attr)]
        secondary += [f"        temp_{i + 28} = {bone}, temp_20).xyzw;" for i in range(12)]
        exports = ["    gl_Position = temp_8 * temp_4;", "    out_attr0 = in_attr5;"]
        lines = ["void main()", "{", *primary, "    temp_40 = floatBitsToUint(vp_c3.data[0].x) > 4u;",
                 "    if (!(!temp_40))", "    {", *secondary, "    }", *exports, "}"]
        original = ("\n".join(lines) + "\n").encode()
        optimized = prepare.four_bone_skin(lines)
        replacement = ("\n".join(optimized) + "\n").encode()
        self.assertEqual(optimized[-3:-1], exports)
        self.assertEqual(replacement.count(b"texelFetch("), 12)
        self.assertNotIn(b"in_attr14.", replacement)
        self.assertNotIn(b"in_attr15.", replacement)
        self.assertIn(b"temp_40 = false;", replacement)
        self.assertIn(b"1.0 / max(skinSum, 1e-6)", replacement)
        self.assertIn(b": vec4(1.0, 0.0, 0.0, 0.0)", replacement)
        for i, lane in enumerate("xyzw", 4):
            self.assertIn(f"    temp_{i} = skinWeights.{lane};", optimized)
        destination = prepare.digest(replacement)
        rule = (self.key, prepare.digest(original), prepare.four_bone_skin, destination)
        with mock.patch.object(prepare, "swaps", return_value=[rule]):
            for ending in (b"\n", b"\r\n"):
                with self.subTest(ending=ending):
                    path = self.folder / (self.key + ".glsl.gz")
                    path.write_bytes(gzip.compress(original.replace(b"\n", ending)))
                    out = self.root / ending.hex()
                    self.run_prepare(out)
                    self.assertEqual((out / (destination + ".glsl")).read_bytes(), replacement)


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
