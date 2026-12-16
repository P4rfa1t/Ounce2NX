import contextlib
import importlib.util
import io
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
