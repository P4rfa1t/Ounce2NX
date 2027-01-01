import contextlib
import gzip
import importlib.util
import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
BASE = "aaaaaaaaaaaaaaaa"
DEST = "bbbbbbbbbbbbbbbb"
SOURCE = b"#version 450\nvoid main()\n{\n    int x = 0;\n    x += 1;\n}\n"


def load(name, relative):
    spec = importlib.util.spec_from_file_location(name, ROOT / relative)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


sb = load("recipe_shbuild", "tools/shaders/o2n_shbuild.py")
p3r = load("recipe_p3r", "games/persona-3-reload/prepare_shaders.py")


class RecipeTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.profile = self.root / "profile"
        self.recipes = self.profile / "recipes"
        self.recipes.mkdir(parents=True)
        self.path = self.recipes / "sample.txt"
        self.glsl = self.root / "build" / "glsl"
        self.glsl.mkdir(parents=True)

    def recipe(self, body, base=BASE, stage="frag", cap=""):
        self.path.write_text(f"= {DEST} {stage} from {base}{cap}\n{body}\n", encoding="utf-8")
        return sb.read_recipes(self.path)[DEST]

    def options(self, *, required=True, strict=False, flags=()):
        option = "" if required else "@quality:fast "
        (self.profile / "profile.ini").write_text(
            f"shader_swap = {option}{BASE} {DEST}\n", encoding="utf-8")
        argv = ["--strict-swaps"] if strict else []
        return sb.Opts(argv + list(flags) + ["--profile", str(self.profile), "--uam", __file__,
                                             "--xlate", __file__, str(self.root / "extract"),
                                             str(self.glsl.parent)])

    def test_slices_and_insertions(self):
        recipe = self.recipe("# comment\n0 3\n+    int y = 2;\n4 2", cap=" registers 32")
        self.assertEqual(recipe.registers, 32)
        self.assertEqual(recipe.apply(SOURCE), SOURCE.replace(b"int x = 0;", b"int y = 2;"))
        self.assertEqual(recipe.apply(SOURCE.replace(b"\n", b"\r\n")), recipe.apply(SOURCE))

    def test_anchors_and_shifted_source(self):
        recipe = self.recipe("@after void main()\n+// note\n"
                             "@before     x += 1;\n+    x *= 2;\n+\n"
                             "@replace     int x = 0; =>     int x = 5;\n"
                             "@replace     x += 1; =>")
        expected = SOURCE.replace(b"void main()\n", b"void main()\n// note\n")
        expected = expected.replace(b"int x = 0;", b"int x = 5;")
        expected = expected.replace(b"    x += 1;\n", b"    x *= 2;\n\n")
        self.assertEqual(recipe.apply(SOURCE), expected)
        self.assertEqual(recipe.apply(b"// translator update\n" + SOURCE),
                         b"// translator update\n" + expected)

    def test_anchors_after_slices(self):
        recipe = self.recipe("0 6\n@replace     x += 1; =>     x += 2;")
        self.assertEqual(recipe.apply(SOURCE), SOURCE.replace(b"+= 1", b"+= 2"))

    def test_no_base(self):
        recipe = self.recipe("+#version 450\n+void main() {}", base="-", stage="comp")
        self.assertEqual(recipe.apply(None), b"#version 450\nvoid main() {}\n")
        self.assertIsNone(recipe.base)

    def test_apply_errors(self):
        for body, source, error in (
            ("5 2", SOURCE, "out of bounds"),
            ("@before missing\n+x", SOURCE, "missing anchor"),
            ("@after a\n+x", b"a\na\n", "ambiguous anchor"),
            ("0 1", None, "missing base translation"),
        ):
            with self.subTest(body=body), self.assertRaisesRegex(ValueError, error):
                self.recipe(body).apply(source)

    def test_parse_errors(self):
        for body, error in (
            ("0 0", "positive count"),
            ("-1 3", "invalid recipe directive"),
            ("@after foo", "needs at least one"),
            ("@replace foo", "expected @replace"),
            ("@replace foo => bar\n+x", "after @replace"),
            ("@before foo\n+x\n0 1", "precedes anchors"),
            ("", "no directives"),
        ):
            with self.subTest(body=body), self.assertRaisesRegex(ValueError, error):
                self.recipe(body)
        for stage, cap, base, error in (
            ("tess_ctrl", "", BASE, "invalid recipe header"),
            ("frag", " registers 15", BASE, "16..254"),
            ("frag", " registers 255", BASE, "16..254"),
            ("frag", "", DEST, "differ from its base"),
            ("frag", "", "-", "slice requires a base"),
        ):
            with self.subTest(stage=stage, cap=cap, base=base), self.assertRaisesRegex(ValueError, error):
                self.recipe("0 1", base=base, stage=stage, cap=cap)

    def test_duplicate_and_version_override(self):
        self.recipe("0 1")
        self.path.with_name("duplicate.txt").write_bytes(self.path.read_bytes())
        with self.assertRaisesRegex(ValueError, "duplicate recipe"):
            sb.profile_recipes(self.profile)
        self.path.with_name("duplicate.txt").unlink()
        version = self.profile / "versions" / "1" / "recipes"
        version.mkdir(parents=True)
        (version / self.path.name).write_text(f"= {DEST} frag from {BASE}\n0 2\n", encoding="utf-8")
        self.assertEqual(sb.profile_recipes(self.profile)[DEST].apply(SOURCE), b"#version 450\nvoid main()\n")

    def test_compile_cap_and_work_only_generation(self):
        self.recipe("@replace     x += 1; =>     x += 2;", cap=" registers 32")
        (self.glsl / (BASE + ".glsl.gz")).write_bytes(gzip.compress(SOURCE))
        (self.glsl / (BASE + ".json")).write_text(json.dumps({"key": BASE, "stage": "ps"}), encoding="utf-8")
        (self.profile / "maxregs.txt").write_text(f"{DEST} 48\n", encoding="utf-8")
        opts = self.options()
        before = set(self.profile.rglob("*"))
        sb.prepare_swaps(opts, self.glsl)
        self.assertEqual(set(self.profile.rglob("*")), before)
        self.assertEqual(opts.maxregs[DEST], 32)
        self.assertEqual(opts.recipe, sb.shader_recipe(self.profile))
        output = self.root / "custom_shaders" / "recipes" / (DEST + ".glsl")
        self.assertEqual(output.read_bytes(), SOURCE.replace(b"+= 1", b"+= 2"))
        with mock.patch.object(sb, "compile_all") as compile_all:
            comp = {BASE: (0,)}
            jobs = sb.build_swaps(opts, [{"key": BASE, "stage": "ps"}], comp, {})
            self.assertEqual(jobs, [{"key": DEST, "stage": "ps", "swap_of": BASE}])
            compile_all.assert_called_once_with(opts, comp, jobs)
        compiler = sb.Compiler.__new__(sb.Compiler)
        compiler.opts = opts
        compiler.env_options = ()
        compiler.prefix = []
        sig = compiler.signature(jobs[0], "some-digest")
        self.assertEqual(sig[2], 32)
        compiler.env = {}
        with mock.patch.object(sb.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, "", "")) as run:
            self.assertEqual(compiler.run("ps", "unused.dksh", "unused.glsl", sig[2], admitted=True), (0, ""))
            self.assertEqual(run.call_args.kwargs["env"]["O2N_UAM_MAXREG"], "32")
        # Explicit lower ceilings are still respected.
        override = self.root / "caps.txt"
        override.write_text(f"{DEST} 24\n", encoding="utf-8")
        self.assertEqual(self.options(flags=("--maxregs", str(override))).maxregs[DEST], 24)

    def test_regeneration_and_stale_optional_cleanup(self):
        self.recipe("@replace     x += 1; =>     x += 2;")
        base = self.glsl / (BASE + ".glsl")
        base.write_bytes(SOURCE)
        opts = self.options(required=False)
        sb.prepare_swaps(opts, self.glsl)
        output = Path(opts.swaps[DEST][1])
        base.write_bytes(b"// shifted\n" + SOURCE)
        sb.prepare_swaps(opts, self.glsl)
        self.assertTrue(output.read_bytes().startswith(b"// shifted\n"))
        dksh = self.glsl.parent / "dksh" / (DEST + ".dksh")
        dksh.parent.mkdir()
        dksh.write_bytes(b"stale")
        meta = self.glsl / (DEST + ".json")
        meta.touch()
        base.write_bytes(b"invalid base\n")
        with contextlib.redirect_stderr(io.StringIO()) as log:
            sb.prepare_swaps(opts, self.glsl)
        self.assertIn("missing anchor", log.getvalue())
        self.assertEqual(opts.swaps, {})
        self.assertFalse(dksh.exists())
        self.assertFalse(meta.exists())
        self.assertNotEqual(opts.recipe, sb.shader_recipe(self.profile))
        with self.assertRaisesRegex(SystemExit, "missing anchor"):
            sb.prepare_swaps(self.options(strict=True), self.glsl)

    def test_recipe_and_script_coexist(self):
        self.recipe("@replace     x += 1; =>     x += 2;")
        (self.glsl / (BASE + ".glsl")).write_bytes(SOURCE)
        opts = self.options()
        other = "cccccccccccccccc"
        profile = self.profile / "profile.ini"
        with profile.open("a", encoding="utf-8") as f:
            f.write(f"shader_swap = {BASE} {other}\n")
        (self.profile / "prepare_shaders.py").write_text(
            "import sys\nfrom pathlib import Path\n"
            "out = Path(sys.argv[-1])\nout.mkdir(exist_ok=True)\n"
            f"(out / '{DEST}.glsl').write_bytes(b'script output')\n"
            f"(out / '{other}.glsl').write_bytes(b'other output')\n", encoding="utf-8")
        sb.prepare_swaps(opts, self.glsl)
        self.assertEqual(Path(opts.swaps[DEST][1]).read_bytes(), SOURCE.replace(b"+= 1", b"+= 2"))
        self.assertEqual(Path(opts.swaps[other][1]).read_bytes(), b"other output")

    def test_stage_mismatch_and_required_error(self):
        self.recipe("0 1", stage="vert")
        (self.glsl / (BASE + ".glsl")).write_bytes(SOURCE)
        meta = self.glsl / (BASE + ".json")
        meta.write_text('{"stage":"ps"}', encoding="utf-8")
        with self.assertRaisesRegex(SystemExit, "base translation stage"):
            sb.prepare_swaps(self.options(), self.glsl)
        meta.unlink()
        opts = self.options()
        sb.prepare_swaps(opts, self.glsl)
        with self.assertRaisesRegex(SystemExit, "does not match shader_swap stage"):
            sb.build_swaps(opts, [{"key": BASE, "stage": "ps"}], {BASE: (0,)}, {})


class P3RSingleShaderTests(unittest.TestCase):
    def test_early_z_only_dead_discard(self):
        source = ["#version 450", "void main()", "{", "    if (false)", "    {",
                  "        discard;", "    }", "}"]
        self.assertEqual(p3r.early_z(source), source[:3] + ["}"])
        for condition in ("alpha < 0.5", "flag", "true"):
            cutout = source.copy()
            cutout[3] = f"    if ({condition})"
            with self.assertRaises(ValueError):
                p3r.early_z(cutout)
        for extra in ("    gl_FragDepth = 0.5;", "    gl_SampleMask[0] = 0;",
                      "    imageStore(img, ivec2(0), vec4(0));", "    discard;"):
            with self.assertRaises(ValueError):
                p3r.early_z(source[:-1] + [extra, "}"])
        with self.assertRaises(ValueError):
            p3r.early_z(source[:1] + ["layout(location = 0) out vec4 color;"] + source[1:])
        with self.assertRaises(ValueError):
            p3r.early_z(source[:-1] + ["    else", "    {", "        return;", "    }", "}"])

    def test_lean_zero_mask_and_alpha_preservation(self):
        lines = ["void main()", "{", "    int temp_0;", "    bool temp_1;",
                 "    bool temp_2;", "    bool temp_3;", "    bool temp_4;",
                 "    temp_1 = enabled;", "    temp_0 = !temp_1 ? 0 : 7;",
                 "    if (!(!temp_1))", "    {", "        temp_2 = (temp_0 & 1) != 0;",
                 "        temp_3 = (temp_0 & 2) != 0;", "        temp_4 = (temp_0 & 4) != 0;",
                 "        sampleDecal();", "    }", "    if (alpha < 0.5)", "    {",
                 "        discard;", "    }", "}"]
        result = p3r.lean(lines)
        self.assertNotIn("temp_0", "\n".join(result))
        self.assertEqual(result[-7:], lines[-7:])
        self.assertEqual([line for line in result if " = true;" in line],
                         [f"        temp_{i} = true;" for i in (2, 3, 4)])
        for extra in ("    temp_1 = false;", "    consume(temp_0);"):
            with self.assertRaises(ValueError):
                p3r.lean(lines[:9] + [extra] + lines[9:])
        self.assertEqual(lines[8], "    temp_0 = !temp_1 ? 0 : 7;")

    def test_pinned_reflection_off_swaps(self):
        patch = p3r.PROFILE / "patches/38-reflections.ini"
        pairs = [line.split()[3:5] for line in patch.read_text(encoding="utf-8").splitlines()
                 if line.startswith("shader_swap = @reflect:off ")]
        generated = list(p3r.swaps())
        self.assertCountEqual(
            [(key, dest, p3r.RULES[key, "@reflect:off"][1]) for key, dest in pairs],
            [("da326343f500e654", "4ae04b80b2713e7a", p3r.environment_diffuse),
             ("b6e377d0c80a4e27", "d0aaef75100f12d2", p3r.capture_diffuse),
             ("51845d1bc2756cb8", "0763ca9c39d80956", p3r.capture_black),
             ("871b30ec40a639db", "4e22f13327093555", p3r.reflection_off)])
        for key, dest in pairs:
            expected, transform = p3r.RULES[key, "@reflect:off"]
            self.assertIn((key, expected, transform, dest), generated)

    def test_pinned_lean_swaps_and_caps(self):
        generated = {(key, destination): transform
                     for key, expected, transform, destination in p3r.swaps()}
        caps = sb.read_maxregs(p3r.PROFILE / "maxregs.txt")
        for key, destination, cap in (("a4f0c94999a50ea2", "57876cc5eeb33a87", 66),
                                      ("e4b975e7d58e7c8d", "80273409733ca233", None)):
            self.assertIs(generated[key, destination], p3r.lean)
            self.assertEqual(caps.get(destination), cap)
        self.assertEqual(caps["e824c8d27747aad8"], 65)

    def test_four_bone_swaps_take_precedence_over_fast_depth(self):
        profile = load("recipe_profile", "scripts/o2n_profile.py")
        with profile.public_profiles():
            lines = [line for _, line in profile.lines(p3r.PROFILE, "262144")]
        swaps = [line.split()[2:5] for line in lines if line.startswith("shader_swap = @")]
        generated = {(key, dest): fn for key, _, fn, dest in p3r.swaps()}
        for key in ("a65f40f71c693134", "baf892c53fdc5b9e", "89fb681767244949"):
            match = [(opt, dest) for opt, original, dest in swaps if original == key]
            self.assertEqual(match[0][0], "@skin:4bone")
            self.assertIs(generated[key, match[0][1]], p3r.four_bone_skin)
        self.assertIn(["@depth:fast", "89fb681767244949", "346bdaa93e87deff"], swaps)
        self.assertIn("option = skin:game off Skinned vertices: Original (8-bone)", lines)
        self.assertIn("option = skin:4bone on Skinned vertices: Fast (4-bone)", lines)


if __name__ == "__main__":
    unittest.main()
