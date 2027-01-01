"""Synthetic DKSH modules and GLSL for the optional register sweep."""
import contextlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/shaders"))
import o2n_maxregs as regs
import o2n_shbuild as build


def module(gprs, scratch=0, code=4096, stage="ps", offset=48):
    data = bytearray(256 + code)
    struct.pack_into("<6I", data, 0, 0x48534B44, 24, 256, code, offset, 1)
    struct.pack_into("<6I", data, offset, build.DKSH_PROGRAM_TYPE[stage], 0, gprs, 0, 0, scratch)
    return bytes(data)


class MaxregsTests(unittest.TestCase):
    def test_maxwell_boundaries(self):
        previous = 0
        for ceiling, count in [(32, 64), (40, 48), (48, 40), (56, 36), (64, 32), (72, 28),
                               (80, 24), (96, 20), (128, 16), (168, 12), (255, 8)]:
            self.assertEqual(regs.maxwell_warps(previous + 1), count)
            self.assertEqual(regs.maxwell_warps(ceiling), count)
            previous = ceiling

    def test_ladder(self):
        self.assertEqual(regs.candidate_caps(192), [128, 96, 80, 72, 64, 56, 48, 40, 32])
        self.assertEqual(regs.candidate_caps(128), [96, 80, 72, 64, 56, 48, 40, 32])
        self.assertEqual(regs.candidate_caps(65), [64, 56, 48, 40, 32])
        self.assertEqual(regs.candidate_caps(64), [56, 48, 40, 32])
        self.assertEqual(regs.candidate_caps(32), [])

    def test_dynamic_program_offset_and_authoritative_scratch(self):
        shader = module(83, 4321, 3328, offset=112)
        self.assertEqual(regs.dksh_gpr_code_scratch(shader), (83, 3328, 4321))
        with mock.patch.object(regs.o2n_shpack, "scratch_of", return_value=7) as scratch:
            self.assertEqual(regs.dksh_gpr_code_scratch(shader), (83, 3328, 7))
            scratch.assert_called_once_with(shader)

    def test_invalid_headers_never_supply_a_zero_scratch_win(self):
        bad = bytearray(module(48))
        struct.pack_into("<I", bad, 16, len(bad) + 1)
        for data in (b"", bytes(512), module(48)[:-1], module(0), module(256), module(48, offset=240), bad):
            with self.assertRaises(ValueError):
                regs.dksh_gpr_code_scratch(data)
            compile_fn = mock.Mock(return_value=data)
            self.assertIsNone(regs.auto_cap_shader(compile_fn, "ps", module(64)))
            self.assertIsNone(regs.auto_cap_shader(compile_fn, "ps", data))

    def test_skips_ineligible_inputs(self):
        compile_fn = mock.Mock()
        for stage, shader in [("gs", module(96, stage="gs")), ("ps", module(63)),
                              ("vs", module(96, stage="cs")), ("cs", b"bad")]:
            self.assertIsNone(regs.auto_cap_shader(compile_fn, stage, shader))
        compile_fn.assert_not_called()

    def test_lowest_verified_cap_and_first_spill(self):
        compile_fn = mock.Mock(side_effect=lambda cap: module(cap - 1, scratch=int(cap == 56)))
        cap, shader, stats = regs.auto_cap_shader(compile_fn, "ps", module(88))
        self.assertEqual(compile_fn.call_args_list, [mock.call(n) for n in (80, 72, 64, 56)])
        self.assertEqual((cap, shader), (64, module(63)))
        self.assertEqual((stats["orig_warps"], stats["new_warps"]), (20, 32))
        self.assertEqual(stats["new_scratch"], 0)

    def test_any_graphics_scratch_rejected(self):
        for stage in ("vs", "ps"):
            for original in (0, 4096):
                compile_fn = mock.Mock(return_value=module(56, 1, stage=stage))
                baseline = module(64, original, stage=stage)
                self.assertIsNone(regs.auto_cap_shader(compile_fn, stage, baseline))
                compile_fn.assert_called_once_with(56)

    def test_compute_scratch_may_stay_or_decrease(self):
        baseline = module(64, 1024, stage="cs")
        compile_fn = mock.Mock(side_effect=[module(56, 1024, stage="cs"), module(48, 512, stage="cs"),
                                            module(40, 1025, stage="cs")])
        cap, shader, stats = regs.auto_cap_shader(compile_fn, "cs", baseline)
        self.assertEqual((cap, shader), (48, module(48, 512, stage="cs")))
        self.assertEqual((stats["orig_scratch"], stats["new_scratch"]), (1024, 512))
        compile_fn = mock.Mock(return_value=module(56, 1025, stage="cs"))
        self.assertIsNone(regs.auto_cap_shader(compile_fn, "cs", baseline))
        compile_fn.assert_called_once_with(56)

    def test_code_growth_boundary_and_stop(self):
        for slack in (0, 256):
            limit = int(4096 * 1.08) + slack
            compile_fn = mock.Mock(side_effect=[module(56, code=limit), module(48, code=limit + 1)])
            result = regs.auto_cap_shader(compile_fn, "ps", module(64), max_code_slack=slack)
            self.assertEqual(result[:2], (56, module(56, code=limit)))
            self.assertEqual(compile_fn.call_count, 2)
        compile_fn = mock.Mock(return_value=module(56, code=5000))
        self.assertIsNone(regs.auto_cap_shader(compile_fn, "ps", module(64)))
        compile_fn.assert_called_once_with(56)

    def test_ignored_cap_wrong_stage_and_failed_trials(self):
        for shader in (module(63), module(56, stage="cs"), None):
            self.assertIsNone(regs.auto_cap_shader(lambda cap: shader, "ps", module(64)))
        compile_fn = mock.Mock(side_effect=[None, b"bad", module(40), module(32)])
        result = regs.auto_cap_shader(compile_fn, "ps", module(64))
        self.assertEqual(result[:2], (32, module(32)))

    def test_glsl_families(self):
        cases = [
            ("ps", "for(int i=0;i<4;i++) dir = refract(dir,n,eta);", "forward_glass_loop"),
            ("ps", "while (i++ < n) c += texture(env, reflect(v, nrm));", "deferred_reflect_loop"),
            ("ps", "c = texture(t, uv + dx) + texture(t, uv - dx);", "separable_blur"),
            ("ps", "c = texture(diffusionProfile, uv) * subsurface;", "subsurface_ssss"),
            ("ps", "while (t < 1.) { if (texture(depth,uv).r < t) break; t+=dt; }", "screenspace_raymarch"),
            ("ps", "layout(location=0) out vec4 a; layout(location=1) out highp vec4 b;", "gbuffer_mrt"),
            ("ps", "uniform sampler3D volume;", "translucency_3d"),
            ("cs", "for (;;) { barrier(); }", "compute_loop"),
            ("cs", "// while(false)\nvoid main() {}", "other"),
            ("vs", "out vec4 a; out vec4 b;", "other"),
            ("ps", "/* uniform sampler3D v; */ c = texture(t, uv);", "other"),
        ]
        for stage, text, expected in cases:
            with self.subTest(family=expected):
                self.assertEqual(regs.classify_glsl_family(stage, text), expected)


class BuildTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.work = self.root / "work"
        for sub in ("glsl", "comp", "dksh"):
            (self.work / sub).mkdir(parents=True)
        self.args = ["--uam", __file__, "--xlate", __file__, "-j", "1", str(self.root), str(self.work)]
        self.a, self.b, self.c = [x * 16 for x in "abc"]
        self.report = self.root / "reports" / "caps.tsv"

    def options(self, *flags):
        opts = build.Opts([*flags, *self.args])
        opts.tools = {"uam": "test"}
        return opts

    def test_cli_opt_in(self):
        default = self.options("--no-profile")
        self.assertFalse(default.auto_maxregs)
        self.assertIsNone(default.auto_maxregs_out)
        on = self.options("--no-profile", "--auto-maxregs-out", str(self.report), "--auto-maxregs")
        self.assertTrue(on.auto_maxregs)
        self.assertEqual(on.auto_maxregs_out, str(self.report))
        with self.assertRaises(SystemExit):
            self.options("--no-profile", "--auto-maxregs-out", str(self.report))

    def compile(self, opts, keys, run):
        jobs = [dict(key=k, stage="ps") for k in keys]
        with contextlib.redirect_stdout(io.StringIO()), mock.patch.object(build.Compiler, "run_source", run):
            build.compile_all(opts, {}, jobs)

    def test_profile_precedence_shared_cache_and_report(self):
        profile = self.root / "profile"
        profile.mkdir()
        (profile / "profile.ini").write_text("# test\n", encoding="utf-8")
        (profile / "maxregs.txt").write_text(f"{self.a} 72\n", encoding="utf-8")
        options = ["--profile", str(profile)]
        opts = self.options(*options, "--auto-maxregs")
        keys = [self.c, self.a, self.b]
        for key in keys:
            build.write_glsl(opts, key, b"void main() {}")
        caps = []

        def run(compiler, stage, dst, src, data, cap):
            caps.append(cap)
            Path(dst).write_bytes(module(cap or 80, scratch=int(cap == 56)))
            return 0, ""

        self.compile(opts, keys, run)
        self.assertCountEqual(caps, [72, 0, 72, 64, 56])
        self.assertEqual(opts.maxregs, {self.a: 72})
        self.assertEqual(set(opts.auto_wins), {self.b, self.c})
        self.assertEqual((self.work / "dksh" / (self.a + ".dksh")).read_bytes(), module(72))
        for k in (self.b, self.c):
            self.assertEqual((self.work / "dksh" / (k + ".dksh")).read_bytes(), module(64))
        self.assertFalse(list((self.work / "tmp").iterdir()))
        memos = [json.loads(p.read_text()) for p in (self.work / "comp/by-source").glob("*.json")]
        self.assertCountEqual([m["maxreg"] for m in memos], [72, 64])
        caps.clear()
        plain = self.options(*options)
        self.compile(plain, keys, run)
        self.assertEqual(caps, [0])
        self.assertEqual((self.work / "dksh" / (self.b + ".dksh")).read_bytes(), module(80))
        cached = self.options(*options, "--auto-maxregs", "--auto-maxregs-out", str(self.report))
        self.compile(cached, keys, mock.Mock(side_effect=AssertionError("unexpected compile")))
        self.assertEqual(cached.auto_wins, opts.auto_wins)
        self.assertEqual((self.work / "dksh" / (self.b + ".dksh")).read_bytes(), module(64))
        build.write_auto_maxregs(cached.auto_maxregs_out, cached.auto_wins)
        self.assertEqual(build.read_maxregs(self.report), {self.b: 64, self.c: 64})
        rows = self.report.read_text().splitlines()
        self.assertTrue(rows[1].startswith(self.b + "\t64\t#\tps\tother\t80\t64"))
        self.assertNotIn(b"\r", self.report.read_bytes())

    def test_rejected_trial_keeps_original_and_precise_retry_source(self):
        opts = self.options("--no-profile", "--auto-maxregs")
        build.write_glsl(opts, self.a, b"precise float x;")
        calls = []

        def run(compiler, stage, dst, src, data, cap):
            calls.append((data, cap))
            if b"precise" in data:
                return -1, "crash"
            Path(dst).write_bytes(module(cap or 64, scratch=int(bool(cap))))
            return 0, ""

        self.compile(opts, [self.a], run)
        self.assertEqual(calls, [(b"precise float x;", 0), (b"float x;", 0), (b"float x;", 56)])
        self.assertFalse(opts.auto_wins)
        self.assertEqual((self.work / "dksh" / (self.a + ".dksh")).read_bytes(), module(64))
        self.assertFalse(list((self.work / "tmp").iterdir()))


if __name__ == "__main__":
    unittest.main()
