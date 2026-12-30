import contextlib
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
FROM = "aaaaaaaaaaaaaaaa"
TO = "bbbbbbbbbbbbbbbb"
OPTIONAL = f"shader_swap = @quality:fast {FROM} {TO} optional\n"
REQUIRED = f"shader_swap = {FROM} {TO} required\n"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, ROOT / path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


sb = load("o2n_shbuild", "tools/shaders/o2n_shbuild.py")
sp = load("o2n_shpack", "tools/host/o2n_shpack.py")


class P3RHotspotSwapTests(unittest.TestCase):
    def test_profile_hotspot_keys_match_generation_and_caps(self):
        prepare = load("p3r_prepare_swaps", "games/persona-3-reload/prepare_shaders.py")
        expected = {
            ("b6e377d0c80a4e27", "@reflect:lite"): ("0c051d42a89f5e8d", None),
            ("da326343f500e654", "@reflect:lite"): ("cf1b1a6ea8c2e857", None),
            ("41eca7f508872a91", "@gbuffer:fast"): ("9bfef14838263319", 48),
            ("d8cae68d225424eb", "@gbuffer:fast"): ("2b8a1d10002e854f", 48),
        }
        rules = {}
        for name in ("38-reflections.ini", "40-gbuffer.ini"):
            for line in (prepare.PROFILE / "patches" / name).read_text(encoding="utf-8").splitlines():
                if line.startswith("shader_swap = "):
                    option, key, dest = line.split()[2:5]
                    self.assertNotIn((key, option), rules)
                    rules[key, option] = dest
        generated = {dest for _, _, _, dest in prepare.swaps()}
        balanced = {dest for _, _, _, dest in prepare.swaps(balanced=True)}
        caps = sb.read_maxregs(prepare.PROFILE / "maxregs.txt")
        for pair, (dest, cap) in expected.items():
            with self.subTest(pair=pair):
                self.assertEqual(rules[pair], dest)
                self.assertIn(dest, generated)
                self.assertIn(dest, balanced)
                self.assertEqual(caps.get(dest), cap)


    def test_614mhz_floor_and_depth_swaps(self):
        prepare = load("p3r_prepare_614mhz", "games/persona-3-reload/prepare_shaders.py")
        profile = prepare.PROFILE
        floor = (profile / "patches" / "10-render-size.ini").read_text(encoding="utf-8")
        self.assertIn("dynamic_floor = 960x540", floor.splitlines())
        expected = {
            "8f081b724f3bd510": "b5269806151dcf89",
            "e2d9beabb484f203": "a77ca949d7b2e512",
            "831b7eb51caf5e7c": "db273463ad6db39c",
            "f66f2bb86f259921": "7f6f2bf31b3faebb",
        }
        for delta_only in (False, True):
            generated = {key: (transform, dest) for key, _, transform, dest
                         in prepare.swaps(delta_only=delta_only)}
            for key, dest in expected.items():
                self.assertEqual(generated[key], (prepare.alpha_dither, dest))
        caps = sb.read_maxregs(profile / "maxregs.txt")
        for key, cap in {
            "ed0797f7f12ddf85": 64,
            "96c502615018e980": 64,
            "04d18ca5b34ea824": 65,
            "bc2bd4ade10e8d12": 66,
            "bb0e9357d643c653": 42,
            "4bfb6e7c1f3af79d": 63,
            "3e0e8f1d32c40252": 67,
        }.items():
            self.assertEqual(caps[key], cap)


class SwapTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.profile = self.root / "profile"
        self.profile.mkdir()
        self.script = self.profile / "prepare_shaders.py"
        self.glsl = self.root / "build" / "glsl"
        self.glsl.mkdir(parents=True)

    def options(self, rules=OPTIONAL, strict=False):
        (self.profile / "profile.ini").write_text(rules, encoding="utf-8")
        flags = ["--strict-swaps"] if strict else []
        return sb.Opts(flags + ["--profile", str(self.profile), "--uam", __file__,
                                "--xlate", __file__, str(self.root / "extract"),
                                str(self.glsl.parent)])

    def test_optional(self):
        opts = self.options()
        with contextlib.redirect_stderr(io.StringIO()) as log:
            sb.prepare_swaps(opts, self.glsl)
        self.assertIn("warning: skipping 1 missing optional", log.getvalue())
        self.assertEqual(opts.swaps, {})
        with self.assertRaisesRegex(SystemExit, TO):
            sb.prepare_swaps(self.options(strict=True), self.glsl)

    def test_required_even_when_shared(self):
        for rules in (REQUIRED, OPTIONAL + REQUIRED, REQUIRED + OPTIONAL):
            opts = self.options(rules)
            with self.assertRaisesRegex(SystemExit, TO):
                sb.prepare_swaps(opts, self.glsl)

    def test_fe_gbuffer_swap_requires_the_current_replacement(self):
        patches = ROOT / "games/fire-emblem-fortune-s-weave/patches/26-gbuffer.ini"
        rules = patches.read_text(encoding="utf-8").splitlines()
        generated = self.root / "custom_shaders"
        generated.mkdir()
        (generated / "4fe4aa5840558f63.glsl").touch()
        (generated / "24a47cea3aefaffc.glsl").touch()
        for source, stage in (("205fa2418b443bb4", "ps"), ("4667d1ae128f4173", "ps"),
                              ("445a848a654aa02a", "ps"), ("7da63118050d544d", "vs"),
                              ("442fa9b224505bfb", "vs"), ("6d00daf1040a2fe1", "vs"),
                              ("71380d42692c8401", "vs"), ("703b25438332dbb4", "vs"),
                              ("4623a8f3ee2e2740", "vs")):
            with self.subTest(source=source):
                rule = next(line for line in rules
                            if line.startswith(f"shader_swap = @gbuf:fast {source} "))
                dest = rule.split()[4]
                opts = self.options(rule + "\n", strict=True)
                with self.assertRaisesRegex(SystemExit, dest):
                    sb.prepare_swaps(opts, self.glsl)

                replacement = generated / (dest + ".glsl")
                replacement.write_bytes(b"fixture")
                opts.load_swaps()
                self.assertEqual(opts.swaps, {dest: ([source], str(replacement))})
                (self.glsl / (source + ".json")).write_text("{}", encoding="utf-8")
                with mock.patch.object(sb, "compile_all") as compile_all:
                    compiled = {source: (0,)}
                    jobs = sb.build_swaps(opts, [{"key": source, "stage": stage}], compiled, {})
                    self.assertEqual(jobs, [{"key": dest, "stage": stage, "swap_of": source}])
                    compile_all.assert_called_once_with(opts, compiled, jobs)

    def test_fe_614mhz_hotspot_mappings_and_caps(self):
        prepare = load("fe_prepare_swaps", "games/fire-emblem-fortune-s-weave/prepare_shaders.py")
        mappings = {}
        for name in ("21-shadow-filter.ini", "26-gbuffer.ini"):
            for line in (prepare.PROFILE / "patches" / name).read_text(encoding="utf-8").splitlines():
                if line.startswith("shader_swap = "):
                    option, key, dest = line.split()[2:5]
                    self.assertNotIn((option, key), mappings)
                    mappings[option, key] = dest
        skinned = {
            "6d00daf1040a2fe1": "9caca86bc1519802",
            "89490faf74ddfb4f": "9caca86bc1519802",
            "71380d42692c8401": "2228f5beabface27",
            "703b25438332dbb4": "5bbda9845fc14e7d",
            "4623a8f3ee2e2740": "e93758dd8e3b4cb0",
        }
        self.assertEqual(set(skinned), set(prepare.SKINNED_VERTEX))
        for key, dest in skinned.items():
            self.assertEqual(mappings["@gbuf:fast", key], dest)
        for key, dest in {
            prepare.DEFERRED: "c55f9b1954451f0d",
            "57293ab4de10f6a9": "1471eb846e64f752",
            "d6b987ec001943e0": "f807c842e848e545",
            "a84dfa51840e36a2": "38e69444c08d18c1",
            "5743b0078253f3ed": "8338dd85533294d8",
            "4d34eaf797fbaa40": "17b6df635f50371d",
        }.items():
            self.assertEqual(mappings["@spcf:perf2", key], dest)
        caps = sb.read_maxregs(prepare.PROFILE / "maxregs.txt")
        for key, cap in {
            "e93758dd8e3b4cb0": 32,
            "17b6df635f50371d": 128,
            "e722a85d4fba8e3b": 64,
            "9d7ac96e5d32c124": 96,
            "7dd7ad93966cfd46": 128,
            "7284749a39bce6b7": 128,
        }.items():
            self.assertEqual(caps[key], cap)

    def test_fe_no_shadow_coverage_and_caps(self):
        prepare = load("fe_prepare_noshadow_swaps", "games/fire-emblem-fortune-s-weave/prepare_shaders.py")
        lines = (prepare.PROFILE / "patches/21-shadow-filter.ini").read_text(encoding="utf-8").splitlines()
        mappings = {(option, key): dest for line in lines if line.startswith("shader_swap = ")
                    for option, key, dest in [line.split()[2:5]]}
        no_shadow = {key for option, key in mappings if option == "@spcf:noshadow"}
        self.assertEqual(no_shadow, prepare.NOSHADOW_KEYS)
        self.assertTrue(set(prepare.CENTERED_DEFERRED) <= no_shadow)
        self.assertTrue({key for option, key in mappings if option == "@spcf:perf2"} <= no_shadow)
        self.assertEqual(mappings["@spcf:ultra", prepare.DEFERRED], "1e2997e8684a7d44")
        self.assertEqual(mappings["@spcf:noshadow", prepare.DEFERRED], "d590ecb810430d29")
        caps = sb.read_maxregs(prepare.PROFILE / "maxregs.txt")
        self.assertEqual(caps["1e2997e8684a7d44"], 88)
        self.assertEqual(caps["d590ecb810430d29"], 88)

    def test_fe_compute_swaps_share_bindings_and_compile_once(self):
        profile = ROOT / "games/fire-emblem-fortune-s-weave"
        rules = [line for line in (profile / "patches/27-ibl.ini").read_text().splitlines()
                 if line.startswith("shader_swap = ")]
        rules += [line for line in (profile / "patches/21-shadow-filter.ini").read_text().splitlines()
                  if line.startswith("shader_swap = @spcf:ultra a0c632d8b5fa925b ")]
        pairs = {line.split()[4]: line.split()[3] for line in rules}
        generated = self.root / "custom_shaders"
        generated.mkdir()
        for old in ("57c41c208a12ad39", "21bd93a2056a1dc1", "53955bef3f1daf71"):
            (generated / (old + ".glsl")).touch()
        (self.profile / "maxregs.txt").write_bytes((profile / "maxregs.txt").read_bytes())
        opts = self.options("\n".join(rules) + "\n", strict=True)
        with self.assertRaisesRegex(SystemExit, "475adac16f7e5c8a"):
            sb.prepare_swaps(opts, self.glsl)
        for dest, source in pairs.items():
            (generated / (dest + ".glsl")).write_bytes(b"fixture")
            bindings = {"key": source, "stage": "cs",
                        "textures": [{"binding": 0, "type": "Texture2D"}],
                        "images": [{"binding": 1, "format": "R8G8B8A8Unorm"}]}
            (self.glsl / (source + ".json")).write_text(json.dumps(bindings), encoding="utf-8")
        opts.load_swaps()
        self.assertEqual(set(opts.swaps), set(pairs))
        self.assertEqual(opts.maxregs["b9f2dc1e535a5ba7"], 32)
        for dest, source in pairs.items():
            self.assertEqual(opts.swaps[dest][0], [source])
        sources = set(pairs.values())
        compiled = {source: (0,) for source in sources}
        with mock.patch.object(sb, "compile_all") as compile_all:
            jobs = sb.build_swaps(opts, [{"key": source, "stage": "cs"} for source in sources],
                                  compiled, {})
            self.assertCountEqual(jobs, [{"key": dest, "stage": "cs", "swap_of": source}
                                         for dest, source in pairs.items()])
            compile_all.assert_called_once_with(opts, compiled, jobs)
        for dest, source in pairs.items():
            original = json.loads((self.glsl / (source + ".json")).read_text())
            replacement = json.loads((self.glsl / (dest + ".json")).read_text())
            self.assertEqual(replacement, dict(original, key=dest))

    def test_version_script_generates_in_gui_work_directory(self):
        version = self.profile / "versions" / "1"
        version.mkdir(parents=True)
        self.script.write_text("raise SystemExit(1)", encoding="utf-8")
        (version / self.script.name).write_text(
            "import sys\nfrom pathlib import Path\n"
            "assert sys.flags.isolated and sys.dont_write_bytecode\n"
            "_, glsl, flag, out = sys.argv\n"
            "assert flag == '--out'\n"
            "Path(out).mkdir(exist_ok=True)\n"
            f"(Path(out) / '{TO}.glsl').write_bytes((Path(glsl) / 'input').read_bytes())\n",
            encoding="utf-8")
        opts = self.options(REQUIRED, strict=True)
        before = set(self.profile.rglob("*"))
        (self.glsl / "input").write_bytes(b"fixture")
        sb.prepare_swaps(opts, self.glsl)
        src = self.root / "custom_shaders" / (TO + ".glsl")
        self.assertEqual(opts.swaps, {TO: ([FROM], str(src))})
        self.assertEqual(src.read_bytes(), b"fixture")
        self.assertEqual(set(self.profile.rglob("*")), before)
        self.assertFalse(opts.missing_swaps)
        (self.glsl / (FROM + ".json")).write_text("{}", encoding="utf-8")
        with mock.patch.object(sb, "compile_all") as compile_all:
            comp = {FROM: (0,)}
            jobs = sb.build_swaps(opts, [{"key": FROM, "stage": "vs"}], comp, {})
            self.assertEqual(jobs, [{"key": TO, "stage": "vs", "swap_of": FROM}])
            compile_all.assert_called_once_with(opts, comp, jobs)

    def test_partial_output_and_fix_pack_survive_failed_script(self):
        packed = "cccccccccccccccc"
        fix = self.root / "shaders.fix.pack"
        sp.write_part(str(fix), [packed], [bytes([sp.DK_STAGE["cs"]])])
        self.script.write_text(
            "import sys\nfrom pathlib import Path\n"
            "out = Path(sys.argv[-1])\nout.mkdir(exist_ok=True)\n"
            f"(out / '{TO}.glsl').touch()\nraise SystemExit(7)\n", encoding="utf-8")
        opts = self.options(REQUIRED + REQUIRED.replace(TO, packed))
        with contextlib.redirect_stderr(io.StringIO()) as log:
            sb.prepare_swaps(opts, self.glsl)
        self.assertIn("warning: prepare_shaders.py failed", log.getvalue())
        self.assertIn(TO, opts.swaps)
        self.assertEqual(opts.from_fix_pack, [packed])
        self.assertFalse(opts.missing_swaps)

    def test_failed_script(self):
        self.script.write_text("raise SystemExit(7)", encoding="utf-8")
        opts = self.options()
        with contextlib.redirect_stderr(io.StringIO()) as log:
            sb.prepare_swaps(opts, self.glsl)
        self.assertIn("warning: prepare_shaders.py failed", log.getvalue())
        self.assertIn("skipping 1 missing optional", log.getvalue())
        self.assertFalse(opts.swaps)
        with self.assertRaisesRegex(SystemExit, "prepare_shaders.py failed"):
            sb.prepare_swaps(self.options(strict=True), self.glsl)

    def test_fix_pack_needs_no_preparation(self):
        self.script.write_text("raise SystemExit(1)", encoding="utf-8")
        fix = self.root / "shaders.fix.pack"
        sp.write_part(str(fix), [TO], [bytes([sp.DK_STAGE["cs"]])])
        opts = self.options(REQUIRED, strict=True)
        sb.prepare_swaps(opts, self.glsl)
        self.assertEqual(opts.from_fix_pack, [TO])
        self.assertEqual(opts.swap_pack, str(fix))
        self.assertEqual(opts.swaps, {})
