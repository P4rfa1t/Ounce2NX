import concurrent.futures as cf
import contextlib
import gzip
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest import mock
import zlib


ROOT = Path(__file__).resolve().parents[1]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, ROOT / path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


sb = load("o2n_shbuild", "tools/shaders/o2n_shbuild.py")
sp = load("o2n_shpack", "tools/host/o2n_shpack.py")
engine = load("o2n_engine", "tools/engine/o2n_engine.py")
sx = load("o2n_shextract", "tools/shaders/o2n_shextract.py")


def shader_key(number):
    return f"{number:016x}"


def module(stage, payload=b"code!", scratch=0):
    return (struct.pack("<6I", sp.DKSH_MAGIC, 24, 48, len(payload), 24, 1)
            + struct.pack("<6I", sb.DKSH_PROGRAM_TYPE[stage], 0, 8, 0, 0, scratch) + payload)


class ShaderBuildTests(unittest.TestCase):
    def test_fe_no_shadow_preserves_non_shadow_fetches(self):
        prepare = load("fe_prepare_noshadow", "games/fire-emblem-fortune-s-weave/prepare_shaders.py")
        key = next(iter(prepare.EXTRA_DEFERRED))
        source = (
            "    precise float temp_1;\n"
            "    precise float temp_2;\n"
            "    int temp_3;\n"
            "    precise float temp_4;\n"
            "    temp_1 = texture(sampler2D(uvec2(floatBitsToUint(fp_c7.data[3].z), 0u)), uv).x;\n"
            "    temp_2 = temp_1;\n"
            "    temp_3 = temp_2 >= temp_9 ? 5 : 0;\n"
            "    temp_4 = texture(sampler2D(uvec2(floatBitsToUint(fp_c7.data[0].x), 0u)), uv).x;\n"
            "    out_attr0.x = float(temp_3) * temp_4;\n"
        )
        result = prepare.unshadowed_cascades(source, key, source)
        self.assertNotIn("fp_c7.data[3].z", result)
        self.assertIn("temp_3 = true ? 5 : 0;", result)
        self.assertIn("fp_c7.data[0].x", result)
        self.assertIn("out_attr0.x = float(temp_3) * temp_4;", result)
        with self.assertRaisesRegex(ValueError, "Unexpected shadow depth use"):
            prepare.unshadowed_cascades(source + "    out_attr0.y = temp_1;\n", key, source)

    def test_fe_pure_run_scheduling_preserves_dependencies(self):
        prepare = load("fe_prepare_614", "games/fire-emblem-fortune-s-weave/prepare_shaders.py")
        source = (
            "    temp_1 = a;\n"
            "    temp_2 = b;\n"
            "    temp_3 = c;\n"
            "    temp_4 = temp_1 + temp_3;\n"
            "    temp_5 = temp_2 + temp_4;\n"
            "    temp_6 = texture(s, uv);\n"
            "    temp_7 = temp_6.x;\n"
            "    temp_8 = temp_9;\n"
            "    temp_9 = d;\n"
            "    temp_10 = temp_8;\n"
            "    out_attr0.x = temp_5 + temp_7 + temp_10;\n"
        )
        result = prepare.schedule_pure_runs(source)
        self.assertCountEqual(result.splitlines(), source.splitlines())
        self.assertLess(result.index("temp_1 ="), result.index("temp_4 ="))
        self.assertLess(result.index("temp_3 ="), result.index("temp_4 ="))
        self.assertLess(result.index("temp_4 ="), result.index("temp_2 ="))
        self.assertLess(result.index("temp_2 ="), result.index("temp_5 ="))
        self.assertEqual(result[result.index("    temp_6 ="):],
                         source[source.index("    temp_6 ="):])

    def test_elliot_indirect_bases(self):
        guard = load('elliot_prepare', 'games/the-adventures-of-elliot-the-millennium-tales/prepare_shaders.py')
        data = b'void main()\n{\n    syntheticCopy();\n}\n'
        with self.assertRaises(ValueError):
            guard.guard(data)
        digest = hashlib.sha256(data).hexdigest()
        stock = Path(guard.__file__).with_name('stock.tsv').read_text().splitlines()
        local = ['740169b315faedb9', '8caabba313298f52']
        self.assertCountEqual([line.split()[0] for line in stock] + local, guard.LAYOUTS)
        for key, start, count in (
                (guard.COPY, 0, 3), (guard.CULL, 6, 15),
                ('dc98128f9dae8ff1', 6, 15), ('baec17211b012730', 6, 7),
                ('0b8b11f58f5f2cd4', 0, 5), ('fe2c8180ef81a613', 0, 4),
                ('450ce3df88f4500d', 0, 1), ('527ec0fac20441ad', 0, 3),
                ('51d05aa55ccc499a', 0, 2), ('740169b315faedb9', 2, 3),
                ('8caabba313298f52', 6, 8)):
            self.assertEqual(guard.LAYOUTS[key][1:], (start, count))
            with self.subTest(key=key), mock.patch.dict(guard.LAYOUTS, {key: (digest, start, count)}):
                result = guard.guard(data, key)
                self.assertEqual(result, guard.guard(data.replace(b'\n', b'\r\n'), key))
                self.assertTrue(result.endswith(data[len(guard.ENTRY):]))
                self.assertEqual(result.count(b'return;'), count)
                for index in range(count):
                    vector = index + start // 4
                    fields = (f'cp_c3.data[{vector}].xyz' if start == 0 else
                              f'vec3(cp_c3.data[{vector}].zw, cp_c3.data[{vector + 1}].x)')
                    name = f'o2nRow{index}'
                    self.assertIn(f'{name} = floatBitsToUint({fields})'.encode(), result)
                    self.assertIn((f'if ({name}.z != 0u && {name}.y == 0u && '
                                   f'{name}.x < 0x4000000u) return;').encode(), result)
                with self.assertRaises(ValueError):
                    guard.guard(result, key)

    def test_elliot_partial_selection_and_bad_source(self):
        guard = load('elliot_prepare', 'games/the-adventures-of-elliot-the-millennium-tales/prepare_shaders.py')
        data = b'void main()\n{\n    syntheticWork();\n}\n'
        layout = (hashlib.sha256(data).hexdigest(), 6, 15)
        with tempfile.TemporaryDirectory() as temp, mock.patch.dict(guard.LAYOUTS, {guard.CULL: layout}):
            root = Path(temp)
            out = root / 'out'
            (root / (guard.CULL + '.glsl.gz')).write_bytes(gzip.compress(data))
            argv = ['prepare_shaders.py', temp, '--out', str(out), '--stock-only', guard.CULL]
            with mock.patch.object(sys, 'argv', argv):
                guard.main()
            target = out / (guard.CULL + '.glsl')
            self.assertEqual(target.read_bytes(), guard.guard(data, guard.CULL))
            self.assertFalse((out / (guard.COPY + '.glsl')).exists())
            target.write_bytes(b'previous')
            (root / (guard.COPY + '.glsl.gz')).write_bytes(gzip.compress(b'unknown'))
            with mock.patch.object(sys, 'argv', argv + [guard.COPY]), self.assertRaises(ValueError):
                guard.main()
            self.assertEqual(target.read_bytes(), b'previous')

    def test_raw_window_slots(self):
        for offset in range(6):
            slot = sp.sbuf_slot("cs", {"cb_slot": 255, "cb_offset": offset})
            self.assertEqual(slot, 0x80 + offset if offset <= 4 else None)

    def test_tiled_upload_pack_flag(self):
        meta = {"stage": "cs", "tiled_upload": True, "cbufs": [
            {"binding": 1, "slot": 3}, {"binding": 2, "slot": 4}]}
        dksh = module("cs")
        blob, _, _ = sp.entry(meta, dksh)
        self.assertEqual(blob[5], sp.PACK_TILED_UPLOAD)
        self.assertEqual(bytes(sp.entry_dksh(blob)), dksh)
        with self.assertRaisesRegex(ValueError, "needs compute banks 3 and 4"):
            sp.entry({**meta, "cbufs": meta["cbufs"][:1]}, dksh)

    def test_compute_push_buffer_pack_layout(self):
        dksh = module("cs")
        meta = {"stage": "cs", "cbufs": [{"binding": 1, "slot": 24}]}
        plain, _, _ = sp.entry(meta, dksh)
        typed, _, _ = sp.entry({**meta, "push_buffers": [1, 6]}, dksh)
        self.assertEqual(typed[:7], plain[:7])
        self.assertEqual((plain[7], typed[7]), (0, 0x16))
        self.assertEqual(typed[8:], plain[8:])
        self.assertEqual(bytes(sp.entry_dksh(typed)), dksh)
        for layout in ([8, 1], [1, 0], [1, 16], [1], ["1", 6]):
            with self.subTest(layout=layout), self.assertRaisesRegex(ValueError, "push buffer layout"):
                sp.entry({**meta, "push_buffers": layout}, dksh)
        with self.assertRaisesRegex(ValueError, "push buffer layout"):
            sp.entry({"stage": "cs", "push_buffers": [1, 6]}, dksh)

    def test_storage_descriptors_and_compute_uniform_alias(self):
        for stage, offset, expected in (("vs", 68, 0), ("ps", 384, 15),
                                        ("cs", 184, sp.SBUF_FROM_UBO | 13), ("cs", 196, 0)):
            with self.subTest(stage=stage, offset=offset):
                meta = {"stage": stage, "sbufs": [
                    {"binding": 2, "cb_slot": 0, "cb_offset": offset}]}
                blob, _, drops = sp.entry(meta, module(stage))
                self.assertEqual((blob[4], blob[8:10], drops), (1, bytes([2, expected]), 0))

    def test_native_handles_require_retranslation_without_storage(self):
        for kind, stage in (("textures", "vs"), ("images", "cs")):
            with self.subTest(kind=kind):
                resource = {"binding": 0, "cbuf_slot": 16, "handle": 8}
                meta = {"stage": stage, kind: [resource], "sbufs": []}
                with self.assertRaisesRegex(ValueError, "unresolved texture/image.*cb_slot=16"):
                    sp.entry(meta, module(stage))
                resource.update(cbuf_slot=0, array=sp.POOL_ARRAY, binding=1 << 24)
                blob, skipped, drops = sp.entry(meta, module(stage))
                self.assertEqual((blob[2:5], skipped, drops), (bytes(3), 0, 0))

    def test_static_resource_ranges_must_resolve(self):
        for kind, binding, bank, handle, length in (
                ("images", 3, 24, 64, 1), ("images", 8, -1, 72, 1),
                ("textures", 32, -1, 8, 1), ("textures", 31, -1, 8, 2),
                ("textures", 0, 24, 64, 1)):
            meta = {"key": "test", "stage": "cs", kind: [
                {"binding": binding, "cbuf_slot": bank, "handle": handle, "array": length}]}
            with self.subTest(kind=kind, binding=binding, bank=bank), self.assertRaisesRegex(
                    ValueError, "shader test stage=cs: unresolved texture/image binding="):
                sp.entry(meta, module("cs"))

    def test_unresolved_storage_aborts_pack_before_replacing_output(self):
        key = shader_key(17)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            pack = root / "shaders.fix.pack"
            pack.write_bytes(b"previous pack")
            (root / (key + ".dksh")).write_bytes(module("vs"))
            for slot, offset, binding in ((16, 16, 0), (0, 69, 1), (0, 132, 2), (0, 68, 16)):
                with self.subTest(slot=slot, offset=offset, binding=binding):
                    meta = {"stage": "vs", "sbufs": [
                        {"binding": binding, "cb_slot": slot, "cb_offset": offset}]}
                    (root / (key + ".json")).write_text(json.dumps(meta), encoding="utf-8")
                    args = ["o2n_shpack.py", "--fix-pack", str(pack), f"{root}:{root}"]
                    with mock.patch.object(sys, "argv", args), self.assertRaisesRegex(
                            SystemExit, f"{key} stage=vs: unresolved SSBO binding={binding} "
                                        f"cb_slot={slot} cb_offset={offset}"):
                        sp.main()
                    self.assertEqual(pack.read_bytes(), b"previous pack")

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.work, self.extract = self.root / "work", self.root / "extract"
        for sub in ("glsl", "dksh", "comp"):
            (self.work / sub).mkdir(parents=True)
        (self.extract / "parts").mkdir(parents=True)
        self.opts = SimpleNamespace(work=self.work, extract=self.extract, j=2, mem=1 << 30,
                                    timeout=3600, uam="uam", xlate="xlate", host=None,
                                    host_answers={}, second=False, maxregs={}, gs_masks={},
                                    rows={}, tools={"uam": "original", "xlate": "mock"}, image_lines=[])
        output = contextlib.redirect_stdout(io.StringIO())
        output.__enter__()
        self.addCleanup(output.__exit__, None, None, None)

    def test_replace_file_retries_windows_locks(self):
        dst = self.work / "shader.dksh"
        dst.write_bytes(b"old")
        src = Path(sb.temp_path(dst))
        src.write_bytes(b"new")
        replace = os.replace
        errors = iter((5, 32, 33))

        def locked(a, b):
            code = next(errors, None)
            if code is None:
                return replace(a, b)
            exc = PermissionError("busy")
            exc.winerror = code
            raise exc

        with mock.patch.object(sb.os, "replace", side_effect=locked), \
                mock.patch.object(sb.time, "sleep") as sleep:
            sb.replace_file(src, dst)
        self.assertEqual(sleep.call_args_list, [mock.call(t) for t in (0.01, 0.02, 0.04)])
        self.assertEqual(dst.read_bytes(), b"new")
        self.assertFalse(src.exists())

    def test_replace_accepts_identical_winner_and_bounds_retries(self):
        dst = self.work / "shader.dksh"
        dst.write_bytes(b"new")
        busy = PermissionError("busy")
        busy.winerror = 5
        with mock.patch.object(sb.os, "replace", side_effect=busy) as replace, \
                mock.patch.object(sb.time, "sleep") as sleep:
            with sb.atomic_output(dst, "wb") as f:
                f.write(b"new")
            sleep.assert_not_called()
            replace.reset_mock()
            with self.assertRaises(PermissionError), sb.atomic_output(dst, "wb") as f:
                f.write(b"old")
            self.assertEqual(replace.call_count, 12)
            self.assertEqual(sleep.call_count, 11)
        self.assertEqual(dst.read_bytes(), b"new")
        self.assertEqual(list(self.work.glob("*.tmp")), [])

    def test_duplicate_output_dispatched_once(self):
        job = {"key": shader_key(1), "stage": "vs"}
        self.glsl(job["key"], b"source")
        _, run = self.compiler()
        with run, mock.patch.object(sb, "link_or_copy", wraps=sb.link_or_copy) as publish:
            sb.compile_all(self.opts, {}, [job, dict(job)])
            publish.assert_called_once()
        with self.assertRaisesRegex(ValueError, "conflicting shader jobs"):
            sb.compile_all(self.opts, {}, [job, dict(job, stage="ps")])

    def test_unique_temps_and_failed_publish_cleanup(self):
        dst = self.work / "shader.json"
        with sb.atomic_output(dst) as outer:
            outer.write("first")
            with sb.atomic_output(dst) as inner:
                self.assertNotEqual(outer.name, inner.name)
                inner.write("second")
            self.assertEqual(dst.read_text(), "second")
        self.assertEqual(dst.read_text(), "first")
        with mock.patch.object(sb.os, "replace", side_effect=PermissionError("permanent")), \
                self.assertRaises(PermissionError):
            sb.write_json(dst, {})
        self.assertEqual(list(self.work.glob("*.tmp")), [])
        self.assertEqual(dst.read_text(), "first")

    def swap_profile(self):
        profile = self.root / "game.ini"
        profile.write_text(f"shader_swap = {shader_key(1)} {shader_key(2)}\n", encoding="utf-8")
        return str(profile)

    def test_swap_work_source_after_profile(self):
        profile = self.swap_profile()
        key = shader_key(2)
        for base in (self.work, self.root):
            source = base / "custom_shaders" / (key + ".glsl")
            source.parent.mkdir()
            source.touch()
            self.assertEqual(sb.profile_swaps(profile, self.work), {key: ([shader_key(1)], str(source))})

    def test_profile_maxregs_and_explicit_overrides(self):
        profile = self.root / "profile"
        profile.mkdir()
        (profile / "profile.ini").write_text("# test\n", encoding="utf-8")
        a, b, c = map(shader_key, (1, 2, 3))
        (profile / "maxregs.txt").write_text(f"{a} 80\n{b} 96\n", encoding="utf-8")
        first, last = self.root / "first.txt", self.root / "last.txt"
        first.write_text(f"{b} 112\n{c} 96\n", encoding="utf-8")
        last.write_text(f"{c} 80\n", encoding="utf-8")
        args = ["--profile", str(profile), "--uam", __file__, "--xlate", __file__,
                str(self.extract), str(self.work)]
        self.assertEqual(sb.Opts(args.copy()).maxregs, {a: 80, b: 96})
        opts = sb.Opts(["--maxregs", str(first), "--maxregs", str(last)] + args)
        self.assertEqual(opts.maxregs, {a: 80, b: 112, c: 80})

    def test_swap_from_fix_pack_survives_gui_rebuild(self):
        profile = self.swap_profile()
        key = shader_key(2)
        fix = str(self.root / "shaders.fix.pack")
        blob = sp.entry({"stage": "vs"}, module("vs"))[0]
        sp.write_part(fix, [key, shader_key(3)], [blob, blob])
        with contextlib.redirect_stdout(io.StringIO()) as log:
            opts = sb.Opts(["--profile", profile, "--uam", profile, "--xlate", profile,
                            str(self.extract), str(self.root / "build")])
        self.assertEqual(opts.swaps, {})
        self.assertEqual(opts.from_fix_pack, [key])
        self.assertIn("1 shader_swap replacement(s) supplied by shaders.fix.pack", log.getvalue())
        pack = str(self.root / "shaders.pack")
        for k in (shader_key(1), key):
            (self.work / (k + ".dksh")).write_bytes(module("vs"))
            (self.work / (k + ".json")).write_text('{"stage":"vs"}', encoding="utf-8")
        for flags in ([], ["--fix-pack"]):
            args = ["o2n_shpack.py", *flags, "--swap-pack", opts.swap_pack, key, pack,
                    f"{self.work}:{self.work}"]
            with mock.patch.object(sys, "argv", args):
                sp.main()
            self.assertEqual(sp.read_pack(fix)[0], {key: blob})
            self.assertNotIn(key, sp.read_pack(pack)[0])

    def test_missing_swap_source_and_fix_key(self):
        profile = self.swap_profile()
        sp.write_part(str(self.work / "shaders.fix.pack"), [shader_key(3)],
                      [sp.entry({"stage": "vs"}, module("vs"))[0]])
        with self.assertRaises(SystemExit) as error:
            sb.profile_swaps(profile, self.work)
        source = self.root / "custom_shaders" / (shader_key(2) + ".glsl")
        self.assertEqual(str(error.exception),
                         f"o2n_shbuild: the profile's shader_swap replacement source(s) {source} are missing")

    def extraction_jobs(self, specs):
        part = self.extract / "parts" / "0.bin"
        with part.open("wb") as f:
            for i, (stage, code, c1, *padding) in enumerate(specs, 1):
                ctl = bytearray(0xc0)
                ncode = len(code) + len(c1) + (len(padding[0]) if padding else 0)
                struct.pack_into("<III", ctl, 0x38, len(code), 0, len(code))
                struct.pack_into("<I", ctl, 0x44, len(code) + len(c1))
                self.opts.rows[shader_key(i)] = (stage, part.name, f.tell(), len(ctl), ncode)
                f.write(ctl + code + c1)
                if padding:
                    f.write(padding[0])
        return sb.make_jobs(self.opts, self.opts.rows, list(self.opts.rows))

    def translator(self, emit, bad_keys=()):
        called = []

        def run(argv, **_kwargs):
            _, job_arg, out_arg, *host_args = argv[argv.index("glsl"):]
            job_file, output = Path(job_arg), Path(out_arg)
            host = json.loads(Path(host_args[0]).read_text()) if host_args else {}
            errors = []
            for job in json.loads(job_file.read_text()):
                key = job["key"]
                code = Path(job["code"]).read_bytes()
                c1 = Path(job["c1"]).read_bytes() if "c1" in job else None
                called.append((job, code, c1, host))
                if key in bad_keys:
                    errors.append(f"FAIL\t{key}\t{job['stage']}\tbad shader\tRyujinx")
                    continue
                (output / (key + ".glsl")).write_bytes(emit(job, code, c1, host))
                # A second occurrence of the key must be left alone by fan-out.
                meta = {"key": key, "stage": job["stage"], "notes": [key, "line\nbreak"],
                        "gs_attributes": job.get("gs_attributes")}
                (output / (key + ".json")).write_bytes(json.dumps(meta, indent=2).encode())
            return SimpleNamespace(returncode=bool(errors), stderr="\n".join(errors))

        @contextlib.contextmanager
        def legacy():
            with mock.patch.object(sb.subprocess, "run", side_effect=run), \
                    mock.patch.object(sb, "worker_supported", return_value=False), \
                    mock.patch.object(sb, "setarch_prefix", return_value=[]):
                yield

        return called, legacy()

    def compiler(self, build=None):
        called = []

        def run(_self, stage, dst, src, cap, *, admitted):
            self.assertTrue(admitted)
            with open(src, "rb") as f:
                data = f.read()
            called.append((stage, data, cap))
            if build is not None:
                return build(stage, dst, data, cap)
            with open(dst, "wb") as f:
                f.write(module(stage, data))
            return 0, ""

        return called, mock.patch.object(sb.Compiler, "run", run)

    def glsl(self, key, data):
        sb.source_manifest(self.opts).record(key, sb.write_glsl(self.opts, key, data))

    def test_translation_deduplicates_across_batches_and_preserves_bindings(self):
        jobs = self.extraction_jobs([
            ("vs", b"code", b"CONST", b"x"), ("vs", b"code", b"CONST", b"y"),
            ("ps", b"code", b"CONST"), ("vs", b"code", b"other"), ("vs", b"code", b""),
            ("vs", b"code", b"CONST"), ("vs", b"other", b"CONST"), ("vs", b"code", b"CONST"),
        ])
        jobs[2]["stage_bank"] = jobs[0]["stage_bank"]  # Vary only stage.
        jobs[5]["sampler_types"] = {"72": "Texture3D"}
        plain = self.work / "glsl" / (shader_key(8) + ".glsl")
        plain.write_bytes(b"stale legacy plain GLSL")
        called, mock_run = self.translator(lambda *_: b"real GLSL")
        with mock_run, mock.patch.object(sb, "BATCH", 1):
            sb.translate(self.opts, jobs, {})
        translated = {job["key"] for job, *_ in called}
        self.assertEqual(translated, {j["key"] for j in jobs} - {shader_key(2), shader_key(8)})
        self.assertEqual(len(called), 6)
        self.assertEqual(list((self.work / "in").iterdir()), [])
        self.assertFalse(plain.exists())
        binding = lambda k: (self.work / "glsl" / (k + ".json")).read_bytes()
        old, alias = shader_key(1).encode(), shader_key(2).encode()
        self.assertEqual(binding(shader_key(2)), binding(shader_key(1)).replace(old, alias, 1))
        for job in jobs:
            self.assertEqual(sb.read_glsl(self.opts, job["key"]), b"real GLSL")
            self.assertEqual(json.loads(binding(job["key"]))["key"], job["key"])

    def test_failed_translation_is_cached_for_aliases_and_can_be_retried(self):
        jobs = self.extraction_jobs([("vs", b"x", b"")] * 2)
        a, b = (j["key"] for j in jobs)
        fails = {}
        called, run = self.translator(lambda *_: b"GLSL", bad_keys=[a])
        with run:
            sb.translate(self.opts, jobs, fails)
        self.assertEqual(len(called), 1)
        self.assertEqual(fails, {a: ("bad shader", "Ryujinx"), b: ("bad shader", "Ryujinx")})
        self.assertEqual(sb.load_fails(self.opts), fails)
        for job in jobs:
            job["image_formats"] = {"72": "R32Float"}
        called, run = self.translator(lambda *_: b"retried GLSL")
        with run, mock.patch.object(sb.os, "link", side_effect=OSError("no hardlinks")):
            sb.translate(self.opts, jobs, fails)
        self.assertEqual(len(called), 1)
        self.assertEqual(sb.load_fails(self.opts), {})
        self.assertEqual(sb.read_glsl(self.opts, b), b"retried GLSL")

    def test_main_resume_respects_cached_failures_and_rebuilds_missing_glsl(self):
        self.extraction_jobs([("vs", b"good", b"")] * 2 + [("vs", b"bad", b"")] * 2)
        index = self.extract / "shaders.tsv"
        index.write_text("".join("\t".join(map(str, (key, *row))) + "\n"
                                 for key, row in self.opts.rows.items()))
        argv = ["o2n_shbuild.py", "--no-profile", "--uam", __file__, "--xlate", __file__,
                "-j", "2", str(self.extract), str(self.work)]
        called, translate = self.translator(lambda *_: b"GLSL", bad_keys=[shader_key(3)])
        compiled, uam = self.compiler()
        with translate, uam, mock.patch.object(sys, "argv", argv), \
                mock.patch.object(sb, "tool_hashes", return_value={"uam": "uam", "xlate": "xlate"}), \
                mock.patch.object(sb.os, "sync", create=True):
            self.assertEqual(sb.main(), 1)
            self.assertEqual(sb.main(), 1)
            self.assertCountEqual([job["key"] for job, *_ in called],
                                  [shader_key(1), shader_key(3)])
            Path(sb.glsl_gz(self.opts, shader_key(2))).unlink()
            self.assertEqual(sb.main(), 1)
        self.assertEqual(called[-1][0]["key"], shader_key(2))
        self.assertEqual(len(called), 3)
        self.assertEqual(len(compiled), 1)
        self.assertEqual(set(sb.load_fails(self.opts)), {shader_key(3), shader_key(4)})

    def test_translation_version_change_invalidates_keys_outside_current_selection(self):
        self.extraction_jobs([("vs", b"first", b""), ("vs", b"second", b"")])
        index = self.extract / "shaders.tsv"
        index.write_text("".join("\t".join(map(str, (key, *row))) + "\n"
                                 for key, row in self.opts.rows.items()))
        argv = ["o2n_shbuild.py", "--no-profile", "--uam", __file__, "--xlate", __file__,
                "-j", "2", str(self.extract), str(self.work)]
        keys = self.root / "keys.txt"
        keys.write_text(shader_key(1) + "\n")
        called, translate = self.translator(lambda job, *_: job["key"].encode())
        _, uam = self.compiler()
        tools = {"uam": "uam", "xlate_output": "version-1"}
        with translate, uam, mock.patch.object(sb, "tool_hashes", return_value=tools), \
                mock.patch.object(sb.os, "sync", create=True):
            with mock.patch.object(sys, "argv", argv):
                self.assertEqual(sb.main(), 0)
            tools["xlate_output"] = "version-2"
            with mock.patch.object(sys, "argv", argv[:1] + ["--keys", str(keys)] + argv[1:]):
                self.assertEqual(sb.main(), 0)
            with mock.patch.object(sys, "argv", argv):
                self.assertEqual(sb.main(), 0)
        ordered = [job["key"] for job, *_ in called]
        self.assertCountEqual(ordered[:2], [shader_key(1), shader_key(2)])
        self.assertEqual(ordered[2:], [shader_key(1), shader_key(2)])

    def test_geometry_image_and_texture_retries_keep_distinct_options(self):
        jobs = self.extraction_jobs([("gs", b"same", b"")] * 2)
        a, b = (j["key"] for j in jobs)
        image = (b"layout (binding = 0, rgba8) uniform image2D gs_i_tcb_48_r;\n"
                 b"imageLoad(gs_i_tcb_48_r);\ntextureSize(gs_t_tcb_48, 0).b;\n")

        def emit(job, *_):
            if job.get("sampler_types"):
                return b"texture retry"
            return image

        called, run = self.translator(emit)
        fails = {}
        with run:
            sb.translate(self.opts, jobs, fails)
            self.assertEqual(len(called), 1)
            jobs[0]["gs_attributes"] = [3]
            stale = sb.stage_stale(self.opts, jobs)
            self.assertEqual(stale, jobs[:1])
            sb.translate(self.opts, stale, fails)
            self.opts.image_lines = [f"{a} 0 0x0a", f"{b} 0 0x0a"]
            retry, _notes = sb.image_formats(self.opts, jobs)
            self.assertEqual(retry, jobs)
            sb.translate(self.opts, retry, fails)
            comp = {key: (1, "0:3(1): error: invalid swizzle", 0, "") for key in (a, b)}
            compiled, uam = self.compiler()
            with uam:
                retried = sb.txq_retry(self.opts, jobs, comp, fails)
        self.assertEqual(retried, {a, b})
        self.assertEqual(len(called), 6)
        self.assertEqual(len(compiled), 1)
        self.assertTrue(all(j["image_formats"] == {"72": "R32Float"} and
                            j["sampler_types"] == {"72": "Texture3D"} for j in jobs))

    def test_upstream_translation_journal_keeps_only_checkpoints_with_current_output(self):
        jobs = self.extraction_jobs([("vs", bytes([k]), b"") for k in range(5)])
        good, bad, lost, stale, fresh = [job["key"] for job in jobs]
        for key in (good, stale):
            self.glsl(key, b"existing")
            (self.work / "glsl" / (key + ".json")).write_text("{}")
        journal = self.work / sb.DONE_NAME
        journal.write_text(f"upstream-hash\n{good}\n{bad}\n{lost}\n")
        self.opts.tools = {"uam": "original", "xlate_output": "new-output"}
        with mock.patch.object(sb, "legacy_xlate_hash", return_value="upstream-hash"):
            todo, fails, path, resumed = sb.translation_plan(
                self.opts, jobs, {"xlate": "older"}, {bad: ("bad", ""), stale: ("old", "")})
        self.assertEqual([job["key"] for job in todo], [lost, stale, fresh])
        self.assertEqual((fails, Path(path), resumed), ({bad: ("bad", "")}, journal, 2))
        self.assertFalse((self.work / "glsl" / (stale + ".json")).exists())
        self.assertTrue(journal.read_text().startswith("o2n:0:new-output\n"))
        sb.finish_translation(self.opts)
        self.assertFalse(journal.exists())
        self.assertEqual(sb.read_json(self.work / "tools.json"), self.opts.tools)

    def test_translation_journal_checkpoints_shared_successes_and_failures(self):
        jobs = self.extraction_jobs([("vs", b"same", b"")] * 2 + [("vs", b"bad", b"")])
        good, alias, bad = [job["key"] for job in jobs]
        todo, fails, journal, _ = sb.translation_plan(self.opts, jobs, {}, {})
        translated, translate = self.translator(lambda *_: b"result", bad_keys=[bad])
        with translate:
            sb.translate(self.opts, todo, fails, journal)
        self.assertCountEqual([job["key"] for job, *_ in translated], [good, bad])
        self.assertEqual(sb.read_done(self.work)[1], {good, alias, bad})
        self.assertEqual(set(sb.load_fails(self.opts)), {bad})
        todo, fails, _, resumed = sb.translation_plan(
            self.opts, jobs, {}, sb.load_fails(self.opts))
        self.assertEqual((todo, set(fails), resumed), ([], {bad}, 3))

    def test_pack_compiler_record_is_invalidated_when_pack_is_rewritten(self):
        pack = self.root / "shaders.pack"
        key = shader_key(1)
        (self.work / "dksh" / (key + ".dksh")).write_bytes(module("vs"))
        (self.work / "glsl" / (key + ".json")).write_text('{"stage":"vs"}')
        args = [str(pack), f"{self.work / 'dksh'}:{self.work / 'glsl'}"]
        with mock.patch.object(sys, "argv", ["o2n_shpack.py", *args]):
            sp.main()
        sb.write_uam_record(pack, {"uam": "hash", "uam_id": "source"})
        self.assertEqual(sb.read_uam_record(pack), ("hash", "source"))
        with mock.patch.object(sys, "argv", ["o2n_shpack.py", "--fix-pack", *args]):
            sp.main()
        self.assertEqual(sb.read_uam_record(pack), (None, None))

    def test_resume_repairs_cached_texture_size_failure_before_new_compiles(self):
        jobs = self.extraction_jobs([("vs", b"shared", b"")] * 2 +
                                    [("vs", b"warm", b""), ("vs", b"new", b"")])
        a, b, warm, new = [job["key"] for job in jobs]
        bad = b"textureSize(vs_t_tcb_48, 0).b;\n"
        for key, data in ((a, bad), (b, bad), (warm, b"warm"), (new, b"new")):
            self.glsl(key, data)

        def build(stage, dst, data, _cap):
            if data == bad:
                return 1, "0:1(1): error: invalid swizzle"
            Path(dst).write_bytes(module(stage, data))
            return 0, ""

        compiled, uam = self.compiler(build)
        translated, translate = self.translator(lambda job, *_: b"corrected")
        fails = {}
        repair = mock.Mock(side_effect=lambda cached: sb.txq_retry(self.opts, jobs, cached, fails))
        with uam, translate:
            sb.compile_all(self.opts, {}, jobs[:3])  # The first run stops before its retry pass.
            compiled.clear()
            comp = {}
            self.assertEqual(sb.compile_all(self.opts, comp, jobs, resume_retry=repair), {a, b})
            repair.assert_called_once()
            self.assertEqual([data for _, data, _ in compiled], [b"corrected", b"new"])
            self.assertEqual([job["key"] for job, *_ in translated], [a])
            self.assertEqual({key: result[0] for key, result in comp.items()},
                             {a: 0, b: 0, warm: 0, new: 0})
            repair.reset_mock()
            compiled.clear()
            self.assertFalse(sb.compile_all(self.opts, {}, jobs, resume_retry=repair))
            repair.assert_not_called()
            self.assertEqual(compiled, [])

    def test_optimization_flags_separate_translator_cache_entries(self):
        tool = self.root / "tool.exe"
        tool.touch()
        stamps = []
        for flags in ([], ["--compute-cbuf-opt"], ["--packed-fp16"], ["--merge-u16-triples"],
                      ["--relax-frag-precise"],
                      ["--compute-cbuf-opt", "--packed-fp16", "--merge-u16-triples", "--relax-frag-precise"]):
            opts = sb.Opts(["--no-profile", "--uam", str(tool), "--xlate", str(tool),
                            *flags, str(self.extract), str(self.work)])
            self.assertEqual(sb.translator_args(opts), [f for f in flags if f != "--compute-cbuf-opt"])
            stamp = sb.translator_identity(opts)
            self.assertFalse(any(sb.same_translator(old, stamp) for old in stamps))
            stamps.append(stamp)

    def test_prune_varyings_requires_complete_direct_links(self):
        def sph(stage, inputs=(), stream_out=False):
            header = bytearray(0x50)
            struct.pack_into("<I", header, 0, (1 if stage == "vs" else 5) << 10 | stream_out << 28)
            for loc in inputs:
                header[0x18 + loc] = 1
            return bytes(header)

        jobs = self.extraction_jobs([("vs", sph("vs"), b""), ("ps", sph("ps", [2]), b""),
                                     ("ps", sph("ps", [31]), b""), ("ps", sph("ps"), b""),
                                     ("vs", sph("vs"), b""), ("ps", sph("ps")[:0x4f], b""),
                                     ("vs", sph("vs", stream_out=True), b"")])
        vs, ps, ps2, ps_empty, vs_empty, short_ps, xfb = (job["key"] for job in jobs)
        table = self.extract / "programs.tsv"
        header = "vs\ths\tds\tgs\tps\n"
        direct = f"{vs}\t-\t-\t-\t{ps}\n"
        rows = self.opts.rows
        self.assertEqual(sb.linked_outputs(self.opts, rows), {})
        self.assertEqual(sb.linked_outputs(SimpleNamespace(extract=None), rows), {})
        self.assertEqual(sb.gs_programs(SimpleNamespace(extract=None), rows), ({}, None))
        table.write_text(header + direct + f"{vs}\t-\t-\t-\t{ps2}\n"
                         f"{vs_empty}\t-\t-\t-\t{ps_empty}\n", encoding="utf-8")
        self.opts.vs_masks = sb.linked_outputs(self.opts, rows)
        self.assertEqual(self.opts.vs_masks, {vs: (1 << 31) | (1 << 2), vs_empty: 0})
        self.assertEqual(sb.linked_outputs(self.opts, None), {})
        built = sb.make_jobs(self.opts, rows, list(rows))
        self.assertEqual(built[0]["used_outputs_mask"], (1 << 31) | (1 << 2))
        self.assertEqual(built[4]["used_outputs_mask"], 0)
        for bad in (f"{vs}\t-\t-\t-\t{shader_key(99)}\n", f"{vs}\t-\t-\t-\t-\n",
                    f"{vs}\t-\t-\t{shader_key(99)}\t{ps}\n", f"{vs}\t-\t-\t-\t{short_ps}\n",
                    f"{vs}\t-\t-\t-\t{ps2}", f"{vs}\t-\t-\t-\n"):
            with self.subTest(bad=bad):
                table.write_text(header + direct + bad, encoding="utf-8")
                self.assertEqual(sb.linked_outputs(self.opts, rows), {})
        table.write_text(header + f"{xfb}\t-\t-\t-\t{ps}\n", encoding="utf-8")
        self.assertEqual(sb.linked_outputs(self.opts, rows), {})
        table.write_text(header + direct, encoding="utf-8")
        bad_rows = dict(rows)
        st, part, _off, nctl, ncode = rows[ps]
        bad_rows[ps] = (st, part, 1 << 80, nctl, ncode)
        self.assertEqual(sb.linked_outputs(self.opts, bad_rows), {})
        (self.extract / "summary.txt").write_text(
            "graphics programs of two or more stages in the containers: 2\n", encoding="utf-8")
        self.assertEqual(sb.linked_outputs(self.opts, rows), {})
        self.assertEqual(sb.gs_programs(self.opts, rows), ({}, None))
        self.opts.vs_masks = None
        self.assertTrue(all("used_outputs_mask" not in job for job in sb.make_jobs(self.opts, rows, list(rows))))

    def test_pruning_cannot_resume_a_legacy_unmasked_checkpoint(self):
        job, = self.extraction_jobs([("vs", b"shader", b"")])
        key = job["key"]
        self.opts.vs_masks = {key: 0}
        self.opts.tools = {"xlate_output": "masked"}
        (self.work / sb.DONE_NAME).write_text(f"legacy\n{key}\n", encoding="ascii")
        for suffix in (".json", ".glsl"):
            (self.work / "glsl" / (key + suffix)).write_text("old", encoding="ascii")
        with mock.patch.object(sb, "legacy_xlate_hash", return_value="legacy"):
            pending, _fails, _journal, resumed = sb.translation_plan(self.opts, [job], {}, {})
        self.assertEqual((pending, resumed), ([job], 0))

    def test_tune_dispatches_new_rounds_for_successful_hot_shaders(self):
        self.opts.hot_list = self.root / "hot.txt"
        self.opts.c1_fold = self.opts.licm = True
        self.opts.packed_fp16 = self.opts.merge_u16_triples = self.opts.relax_frag_precise = False
        self.opts.host_answers[sb.HOIST_OFF] = False
        jobs = [{"key": shader_key(i), "stage": stage} for i, stage in
                enumerate(("vs", "ps", "cs", "ps", "ps", "ps"))]
        vs, ps, cs, failed, unavailable, _cold = (j["key"] for j in jobs)
        self.opts.hot_list.write_text("\n".join(j["key"] for j in jobs[:-1]), encoding="utf-8")
        comp = {j["key"]: (0,) for j in jobs if j["key"] != unavailable}

        def dispatch():
            with mock.patch.object(sb, "second_version") as build, \
                    mock.patch.object(sb, "dksh_metrics", return_value=sb.Metrics(0, 32, 8, 0, 0, 8)):
                sb.tune_shaders(self.opts, jobs, comp, {failed: ("error", "")}, set())
            return {call.kwargs["tuning"]: [j["key"] for j in call.args[1]] for call in build.call_args_list}

        self.assertEqual(dispatch(), {"packed-fp16": [vs, ps, cs], "merge-u16-triples": [vs, ps, cs],
                                      "relax-frag-precise": [ps]})
        self.opts.packed_fp16 = self.opts.relax_frag_precise = True
        self.opts.host_answers[sb.MERGE_U16] = True
        self.assertEqual(dispatch(), {})

    def test_tune_variant_flags_reach_both_translation_transports(self):
        jobs = self.extraction_jobs([("ps", b"shader", b"")])
        self.opts.host_answers[sb.HOIST_OFF] = True

        def hashes(variant):
            return {**self.opts.tools, **sb.translator_identity(variant)}

        def check(variant, flag):
            self.assertEqual(sb.translator_args(variant), [variant.host, flag])
            self.assertEqual(variant.host_answers, self.opts.host_answers)
            self.assertTrue(sb.read_json(variant.host)[sb.HOIST_OFF])

        with mock.patch.object(sb, "base_translator_identity", return_value={"xlate": "original"}), \
                mock.patch.object(sb, "tool_hashes", side_effect=hashes), \
                mock.patch.object(sb, "translate_work") as worker, mock.patch.object(sb, "translate_legacy") as legacy:
            for name in ("packed-fp16", "merge-u16-triples", "relax-frag-precise"):
                flag = "--" + name
                self.opts.xlate_worker = True
                sb.second_version(self.opts, jobs, {}, {}, set(), tuning=name, scores={})
                variant, _, _, _, argv, *_ = worker.call_args.args
                check(variant, flag)
                self.assertEqual(argv[-3:], ["worker", variant.host, flag])
                self.opts.xlate_worker = False
                sb.second_version(self.opts, jobs, {}, {}, {jobs[0]["key"]}, tuning=name, scores={})
                check(legacy.call_args.args[0], flag)

    def test_compute_cbuf_selection_and_resume(self):
        jobs = self.extraction_jobs([("cs", code, b"") for code in
                                     (b"win", b"tie", b"fail", b"mutable")])
        self.opts.compute_cbuf_opt = True

        def emit(job, code, _c1, _host):
            if job.get("ubo_table_cbuf"):
                return {b"win": b"x", b"tie": b"abc", b"fail": b"error"}[code]
            return code

        def build(stage, dst, data, _cap):
            if data == b"error":
                return 1, "error: rejected"
            Path(dst).write_bytes(module(stage, data))
            return 0, ""

        called, translate = self.translator(emit)
        compiled, uam = self.compiler(build)
        comp, fails = {}, {}
        with translate, uam, mock.patch.object(sb, "tool_hashes", return_value=self.opts.tools):
            sb.translate(self.opts, jobs, fails)
            sb.compile_all(self.opts, comp, jobs)
            for job in jobs[:3]:
                meta = self.work / "glsl" / (job["key"] + ".json")
                meta.write_text(json.dumps(dict(json.loads(meta.read_text()), ubo_table_candidate=True)))
            candidates = list(sb.compute_candidates(self.opts, jobs, comp, fails))
            self.assertEqual(len(candidates), 3)
            self.assertTrue(all("ubo_table_cbuf" not in j for j in jobs))
            winner = jobs[0]["key"]
            for _ in range(2):
                picked = sb.second_version(self.opts, candidates, comp, fails, set(), cbuf=True)
                self.assertEqual(picked, {winner: "fewer instructions"})
            self.assertFalse(fails)
            self.assertEqual(len(called), 7)
            self.assertEqual(len(compiled), 7)
            self.assertEqual((self.work / "cbuf" / "pick" / (winner + ".dksh")).read_bytes(),
                             module("cs", b"x"))
            self.assertEqual((self.work / "dksh" / (winner + ".dksh")).read_bytes(),
                             module("cs", b"win"))

    def test_best_of_two_deduplicates_per_variant_and_resumes(self):
        jobs = self.extraction_jobs([("vs", b"same", b"")] * 2)
        self.opts.second = True

        def emit(_job, _code, _c1, host):
            return b"second" if host.get(sb.HOIST_OFF) is False else b"first source"

        called, translate = self.translator(emit)
        compiled, uam = self.compiler()
        comp, fails = {}, {}
        with translate, uam, mock.patch.object(sb, "tool_hashes", return_value=self.opts.tools):
            sb.translate(self.opts, jobs, fails)
            sb.compile_all(self.opts, comp, jobs)
            picked = sb.second_version(self.opts, jobs, comp, fails, {j["key"] for j in jobs})
            self.assertEqual(set(picked.values()), {"fewer instructions"})
            self.assertEqual(set(picked), {j["key"] for j in jobs})
            self.assertEqual(sb.second_version(self.opts, jobs, comp, fails, set()), picked)
        self.assertEqual([host for *_, host in called], [{}, {sb.HOIST_OFF: False}])
        self.assertEqual(len(compiled), 2)
        for key in picked:
            path = self.work / "b" / "pick" / (key + ".dksh")
            self.assertEqual(path.read_bytes(), module("vs", b"second"))
            meta = self.work / "b" / "glsl" / (key + ".json")
            self.assertEqual(json.loads(meta.read_text())["key"], key)

    def test_source_manifest_level_warm_stale_and_legacy(self):
        key = shader_key(1)
        data = b"abcdefgh" * 200
        with mock.patch.object(sb.gzip, "compress", wraps=gzip.compress) as compress:
            self.glsl(key, data)
        compress.assert_called_once_with(data, compresslevel=3, mtime=0)
        sb.source_manifest(self.opts).save()
        path = self.work / "glsl-manifest.json"
        gz = Path(sb.glsl_gz(self.opts, key))
        digest = hashlib.sha1(data).hexdigest()
        self.assertEqual(json.loads(path.read_text()),
                         {"version": 1, "sources": {
                             key: [digest, len(data), gz.stat().st_size, gz.stat().st_mtime_ns]}})
        self.assertFalse(path.with_suffix(".json.tmp").exists())
        sources = sb.SourceManifest(self.opts)
        metadata = sb.scan_metadata(gz.parent, ".glsl.gz")
        self.assertEqual((metadata[gz.name].st_size, metadata[gz.name].st_mtime_ns),
                         (gz.stat().st_size, gz.stat().st_mtime_ns))
        with mock.patch.object(sb.gzip, "decompress", side_effect=AssertionError("inflated")), \
                mock.patch.object(sb.os, "stat", side_effect=AssertionError("per-path stat")):
            self.assertEqual(sources.info(self.opts, key, metadata), (digest, len(data)))
        stat = gz.stat()
        os.utime(gz, ns=(stat.st_atime_ns, stat.st_mtime_ns - 2_000_000_000))
        with mock.patch.object(sb.gzip, "decompress", wraps=gzip.decompress) as decompress:
            metadata = sb.scan_metadata(gz.parent, ".glsl.gz")
            self.assertEqual(sources.info(self.opts, key, metadata), (digest, len(data)))
            sb.write_json(path, {"version": 0, "sources": sources.entries})
            self.assertEqual(sb.SourceManifest(self.opts).info(self.opts, key),
                             (digest, len(data)))
            self.assertEqual(decompress.call_count, 2)
        plain = self.work / "glsl" / (shader_key(2) + ".glsl")
        plain.write_bytes(data)
        sb.pack_all_glsl(self.opts, [shader_key(2)])
        self.assertFalse(plain.exists())
        self.assertEqual(sb.SourceManifest(self.opts).info(self.opts, shader_key(2)),
                         (digest, len(data)))

    def test_compile_groups_by_stage_cap_and_options_and_skips_warm_aliases(self):
        a, b, c, d, e = keys = [shader_key(n) for n in range(1, 6)]
        for key in keys:
            self.glsl(key, b"same source")
        jobs = [{"key": key, "stage": "ps" if key == c else "vs"} for key in keys]
        self.opts.maxregs[d] = 32
        called, run = self.compiler()
        with run, mock.patch.dict(os.environ, {"UAM_RA_RETRIES": "16"}):
            sb.compile_all(self.opts, {}, jobs[:4])
            self.assertCountEqual(called, [("vs", b"same source", 0),
                                          ("ps", b"same source", 0),
                                          ("vs", b"same source", 32)])
            alias = self.work / "dksh" / (b + ".dksh")
            original = alias.stat()
            comp = {}
            with mock.patch.object(sb.gzip, "decompress", side_effect=AssertionError("inflated")), \
                    mock.patch.object(sb, "link_or_copy", side_effect=AssertionError("overwrote")):
                sb.compile_all(self.opts, comp, [jobs[1], jobs[0], jobs[2], jobs[3]])
            self.assertEqual(comp.keys(), {a, b, c, d})
            self.assertEqual(alias.stat().st_mtime_ns, original.st_mtime_ns)
            # An unrelated key with the same source can reuse it without the old keys.
            sb.compile_all(self.opts, {}, [jobs[-1]])
            self.assertEqual(len(called), 3)
            self.assertEqual((self.work / "dksh" / (e + ".dksh")).read_bytes(),
                             module("vs", b"same source"))
            with mock.patch.dict(os.environ, {"O2N_UAM_FLAT_SPILL": "1"}):
                sb.compile_all(self.opts, {}, [jobs[-1]])
        self.assertEqual(len(called), 4)
        self.assertEqual((self.work / "dksh" / (c + ".dksh")).read_bytes(),
                         module("ps", b"same source"))

    def test_warm_alias_compares_content_when_the_inode_differs(self):
        a, b = shader_key(1), shader_key(2)
        for k in (a, b):
            self.glsl(k, b"code")
        jobs = [{"key": k, "stage": "vs"} for k in (a, b)]
        called, run = self.compiler()
        with run, mock.patch.object(sb.os, "link", side_effect=OSError("no hardlinks")):
            sb.compile_all(self.opts, {}, jobs)
        dst = self.work / "dksh" / (b + ".dksh")
        with run, mock.patch.object(sb, "link_or_copy", wraps=sb.link_or_copy) as publish:
            sb.compile_all(self.opts, {}, jobs)
            publish.assert_not_called()
            dst.write_bytes(module("vs", b"bad!"))
            sb.compile_all(self.opts, {}, jobs)
            self.assertEqual(publish.call_count, 1)
        self.assertEqual(len(called), 1)
        self.assertEqual(dst.read_bytes(), module("vs", b"code"))

    def test_legacy_memo_and_uam_reach_rules_survive_representative_change(self):
        a, b = shader_key(1), shader_key(2)
        for key in (a, b):
            self.glsl(key, b"source")
        jobs = [{"key": key, "stage": "vs"} for key in (a, b)]
        old_hash = hashlib.sha1(b"source").hexdigest()
        (self.work / "dksh" / (b + ".dksh")).write_bytes(module("vs", b"kept"))
        sb.write_json(str(self.work / "comp" / (b + ".json")),
                      {"glsl": old_hash, "uam": "old exe", "uam_id": "old", "rc": 0})
        changes = self.root / "changes.json"
        changes.write_text(json.dumps({"changes": [{"id": "old"}, {"id": "unaffected", "rule": []},
                                                   {"id": "reaches", "rule": [{"glsl": "source"}]}]}))
        self.opts.tools = {"uam": "new exe", "uam_id": "unaffected"}
        called, run = self.compiler()
        with run, mock.patch.object(sb, "UAM_CHANGES", changes), \
                mock.patch.dict(os.environ, {"UAM_RA_RETRIES": "16"}):
            with mock.patch.object(sb.gzip, "decompress", side_effect=AssertionError("inflated")):
                sb.compile_all(self.opts, {}, jobs)
                self.assertEqual((self.work / "dksh" / (a + ".dksh")).read_bytes(),
                                 module("vs", b"kept"))
                memo, = (self.work / "comp" / "by-source").glob("*.json")
                self.assertEqual(json.loads(memo.read_text())["uam_id"], "old")
            self.opts.tools = {"uam": "later exe", "uam_id": "reaches"}
            sb.compile_all(self.opts, {}, jobs[::-1])
        self.assertEqual(called, [("vs", b"source", 0)])

    def test_windows_crash_retries_without_precise_and_memoizes(self):
        key = shader_key(1)
        self.glsl(key, b"precise float x;")

        def build(stage, dst, data, _cap):
            if b"precise" in data:
                return 0xC0000005, "access violation"
            with open(dst, "wb") as f:
                f.write(module(stage, data))
            return 0, ""

        called, run = self.compiler(build)
        jobs = [{"key": key, "stage": "ps"}]
        comp = {}
        with run, mock.patch.object(sb.os, "name", "nt"):
            sb.compile_all(self.opts, comp, jobs)
            sb.compile_all(self.opts, comp, jobs)
        self.assertEqual(called, [("ps", b"precise float x;", 0), ("ps", b"float x;", 0)])
        self.assertEqual(comp[key][3], "compiled without 'precise' (access violation)")

    def test_compile_eta_is_weighted_by_distinct_fresh_source_bytes(self):
        jobs = []
        for number, raw in enumerate((b"a" * 1000, b"b" * 300, b"c" * 200,
                                      b"d" * 100, b"e" * 50, b"f" * 10, b"b" * 300), 1):
            key = shader_key(number)
            self.glsl(key, raw)
            jobs.append({"key": key, "stage": "vs"})
        self.opts.j = 1
        called, run = self.compiler()
        with run, mock.patch.object(sb, "worker_supported", return_value=False):
            sb.compile_all(self.opts, {}, jobs[:1])
            output = io.StringIO()
            with contextlib.redirect_stdout(output), \
                    mock.patch.object(sb.time, "monotonic", side_effect=[0, 9, 15, 20, 22, 34, 36]):
                sb.compile_all(self.opts, {}, jobs)
        self.assertEqual([len(data) for _, data, _ in called], [1000, 300, 200, 100, 50, 10])
        lines = [line for line in output.getvalue().splitlines()
                 if line.startswith("o2n_shbuild: compiled ")]
        self.assertEqual(lines, [
            "o2n_shbuild: compiled 1 of 6",
            "o2n_shbuild: compiled 2 of 6",
            "o2n_shbuild: compiled 3 of 6",
            "o2n_shbuild: compiled 4 of 6, ~2s left",  # 60 remaining bytes at 600 bytes / 22 s.
            "o2n_shbuild: compiled 5 of 6, ~1s left",
            "o2n_shbuild: compiled 6 of 6",
        ])

    def test_compile_eta_after_thirty_seconds_with_one_fresh_result(self):
        jobs = []
        for number, size in enumerate((300, 100), 1):
            key = shader_key(number)
            self.glsl(key, b"x" * size)
            jobs.append({"key": key, "stage": "vs"})
        self.opts.j = 1
        _, run = self.compiler()
        output = io.StringIO()
        with run, mock.patch.object(sb, "worker_supported", return_value=False), \
                mock.patch.object(sb.time, "monotonic", side_effect=[0, 30, 40]), \
                contextlib.redirect_stdout(output):
            sb.compile_all(self.opts, {}, jobs)
        self.assertIn("o2n_shbuild: compiled 1 of 2, ~10s left", output.getvalue().splitlines())

    def test_legacy_translation_eta_counts_only_distinct_pending_jobs(self):
        specs = [("vs", bytes([i]), b"") for i in range(22)]
        jobs = self.extraction_jobs(specs + [specs[2], specs[12]])
        for job in jobs[:2]:
            key = job["key"]
            self.glsl(key, b"cached")
            (self.work / "glsl" / (key + ".json")).write_text("{}")
        pending = sb.pending_translations(self.opts, jobs, {})
        self.opts.j = 1
        called, run = self.translator(lambda *_: b"GLSL")
        output = io.StringIO()
        with run, mock.patch.object(sb, "BATCH", 5), \
                mock.patch.object(sb.time, "monotonic", side_effect=[0, 16, 20, 25]), \
                contextlib.redirect_stdout(output):
            sb.translate(self.opts, pending, {})
        self.assertEqual(len(called), 20)
        self.assertEqual(output.getvalue().splitlines(), [
            "o2n_shbuild: translated 0 of 22",
            "o2n_shbuild: translated 6 of 22",
            "o2n_shbuild: translated 11 of 22, ~20s left",
            "o2n_shbuild: translated 17 of 22, ~8s left",
            "o2n_shbuild: translated 22 of 22",
        ])

    def test_worker_translation_eta_waits_for_time_and_counts_representatives(self):
        specs = [("vs", bytes([i]), b"") for i in range(12)]
        jobs = self.extraction_jobs(specs + [specs[0]] * 4 + [specs[-1]])
        self.opts.j = 1
        self.opts.xlate_worker = True
        translated = []

        def exchange(chunks, _timeout):
            request = json.loads(chunks[0])
            data = request["key"].encode()
            translated.append(request["key"])
            Path(request["glsl_gz"]).write_bytes(gzip.compress(data))
            Path(request["bindings"]).write_text(json.dumps({"key": request["key"]}))
            return json.dumps({"sha1": hashlib.sha1(data).hexdigest(), "raw_len": len(data)}), ""

        def wait_first(pending, **_kwargs):
            future = next(iter(pending))
            future.result(timeout=5)
            return [future], []

        worker = contextlib.nullcontext(SimpleNamespace(exchange=exchange))
        output = io.StringIO()
        with mock.patch.object(sb, "FramedWorker", return_value=worker), \
                mock.patch.object(sb.cf, "wait", side_effect=wait_first), \
                mock.patch.object(sb.time, "monotonic", side_effect=[0, *range(1, 11), 16, 18]), \
                contextlib.redirect_stdout(output):
            sb.translate(self.opts, jobs, {})
        self.assertEqual(len(translated), 12)
        lines = output.getvalue().splitlines()
        self.assertIn("o2n_shbuild: translated 14 of 17", lines)
        self.assertEqual([line for line in lines if " left" in line],
                         ["o2n_shbuild: translated 15 of 17, ~1s left"])
        self.assertEqual(lines[-1], "o2n_shbuild: translated 17 of 17")

    def test_stage_memory_estimates(self):
        for stage in ("vs", "gs", "ps", "cs"):
            sizes = (10 << 10, 64 << 10, 256 << 10, 2 << 20, int(5.35 * (1 << 20)))
            estimates = [sb.compile_memory(n, stage) for n in sizes]
            self.assertEqual(estimates, sorted(estimates))
            self.assertTrue(10 << 20 <= estimates[0] <= 36 << 20)
            self.assertLessEqual(estimates[-1], 1792 << 20)
            if stage in ("ps", "cs"):
                self.assertGreaterEqual(estimates[-1], 1638 << 20)
        self.assertGreaterEqual(sb.compile_memory(768 << 10, "cs"), 600 << 20)
        self.assertGreater(sb.compile_memory(64 << 10, "ps"), sb.compile_memory(64 << 10, "vs"))
        self.assertGreaterEqual(sb.compile_memory(int(1.9 * (1 << 20)), "ps"), 1434 << 20)

    def simulate_scheduler(self, small, large, workers, sample, complete):
        now = 0
        names = {}
        stats = {"waits": 0}

        def submit(_, name):
            future = cf.Future()
            names[future] = name
            return future

        def wait(running, *, timeout, return_when):
            nonlocal now
            active = {names[f]: f for f in running}
            delay, finished = complete(now, set(active), timeout)
            now += delay
            done = {active[name] for name in finished}
            for f in done:
                f.set_result(names[f])
            return done, set(running) - done

        with mock.patch.object(sb.cf, "wait", side_effect=wait):
            results = list(sb.admitted_compiles(SimpleNamespace(submit=submit), workers, 0,
                                                 small, None, large_queue=large, stats=stats,
                                                 sample_memory=lambda: sample(now), clock=lambda: now))
        self.assertCountEqual(results, [name for _, (name,) in small + large])
        return stats

    def test_fast_shaders_refund_within_sample(self):
        need = sb.compile_memory(10000, "vs")
        sample = mock.Mock(return_value=sb.MEMORY_HEADROOM + 9 * need)

        def complete(now, active, timeout):
            self.assertEqual(len(active), 9)
            self.assertLess(now, 2)
            return 0.08, active

        stats = self.simulate_scheduler([(need, (i,)) for i in range(180)], [], 9, sample, complete)
        sample.assert_called_once_with(0)
        self.assertEqual(stats["waits"], 0)

    def test_old_epoch_completion_does_not_refund(self):
        events = iter([({"a", "b"}, 2, set()), ({"a", "b"}, 0.1, {"a"}),
                       ({"b"}, 0.1, {"b"}), ({"c"}, 0.1, {"c"})])

        def complete(now, active, timeout):
            want, delay, done = next(events)
            self.assertEqual(active, want)
            return delay, done

        self.simulate_scheduler([(5, (n,)) for n in "abc"], [], 3,
                                lambda now: sb.MEMORY_HEADROOM + (10 if now == 0 else 1), complete)

    def test_large_limit_backfill_and_live_drop(self):
        big = sb.compile_memory(5 << 20, "cs")
        tiny = sb.compile_memory(10 << 10, "vs")
        large = [(big, (n,)) for n in "ABC"]
        small = [(tiny, (i,)) for i in range(15)]
        events = iter([({"A", "B", *range(7)}, 0.08, {"A"}),
                       ({"B", *range(8)}, 0.08, set(range(8))),
                       ({"B", *range(8, 15)}, 1.9, set(range(8, 15))),
                       ({"B", "C"}, 1, {"B", "C"})])

        def complete(now, active, timeout):
            want, delay, done = next(events)
            self.assertEqual(active, want)
            return delay, done

        stats = self.simulate_scheduler(small, large, 9, lambda t: (16 if not t else 8) << 30,
                                        complete)
        self.assertEqual(stats["waits"], 1)

    def test_batch_skips_unused_and_moved_temp_cleanup(self):
        c = sb.Compiler(self.opts)
        c.batch_supported = True
        tmp = self.work / "tmp"
        tmp.mkdir(exist_ok=True)
        modules = []
        calls = []
        unlink = os.unlink

        def record(path):
            calls.append(Path(path))
            unlink(path)

        def exchange(chunks, *args, **kwargs):
            modules.append(Path(os.fsdecode(chunks[1])))
            modules[-1].write_bytes(b"ok")
            return b"OK 2", ""

        worker = mock.Mock(exchange=exchange)
        c.workers[threading.get_ident()] = worker
        with contextlib.closing(c), mock.patch.object(sb.os, "unlink", side_effect=record):
            c._compile("shader", "vs", self.work / "out.dksh", self.work / "out.json",
                       "digest", b"glsl", 0)
        self.assertEqual([path for path in calls if path.parent == tmp], modules)
        self.assertEqual((self.work / "out.dksh").read_bytes(), b"ok")

    def test_lpt_stage_size_and_cached_jobs_bypass_admission(self):
        self.opts.j = 1
        jobs = []
        for i, (stage, kib) in enumerate((("vs", 250), ("ps", 320), ("cs", 300), ("ps", 400))):
            key = shader_key(i)
            self.glsl(key, b"x" * (kib << 10))
            jobs.append({"key": key, "stage": stage})
        called, run = self.compiler()
        output = io.StringIO()
        with run, mock.patch.object(sb, "worker_supported", return_value=False), \
                contextlib.redirect_stdout(output):
            sb.compile_all(self.opts, {}, jobs)
        self.assertEqual([len(data) >> 10 for _, data, _ in called], [300, 400, 320, 250])
        self.assertIn("peak workers 1, memory waits 0", output.getvalue())
        output = io.StringIO()
        with mock.patch.object(sb, "free_memory", side_effect=AssertionError("cache hit admitted")), \
                mock.patch.object(sb.Compiler, "_compile", side_effect=AssertionError("cache miss")), \
                contextlib.redirect_stdout(output):
            comp = {}
            sb.compile_all(self.opts, comp, jobs)
        self.assertEqual(len(comp), 4)
        self.assertIn("fresh 0, reused 4, failed 0", output.getvalue())

    def test_glsl_calls_skips_long_words_and_preserves_nested_calls(self):
        data = b"//" + b"x" * (256 << 10) + b"\n#pragma optimize\nimageLoad(uvec2(1));\n"
        self.assertEqual(sb.glsl_calls(data), ["#pragma optimize", "imageLoad(uvec2(", "uvec2("])

    def test_scheduler_backfills_and_reserves_memory_for_waiting_job(self):
        started = {name: threading.Event() for name in ("first", "waiting", "small")}
        release = {name: threading.Event() for name in started}

        def compile_job(name):
            started[name].set()
            self.assertTrue(release[name].wait(5), name)
            return name

        queue = [(7, ("first",)), (6, ("waiting",)), (3, ("small",))]
        with cf.ThreadPoolExecutor(4) as ex:
            result = ex.submit(lambda: list(sb.admitted_compiles(ex, 3, 10, queue, compile_job)))
            try:
                self.assertTrue(started["first"].wait(5))
                self.assertTrue(started["small"].wait(5))
                self.assertFalse(started["waiting"].is_set())
                release["first"].set()
                self.assertTrue(started["waiting"].wait(5))
                self.assertFalse(release["small"].is_set())
            finally:
                for event in release.values():
                    event.set()
            self.assertCountEqual(result.result(5), started)

    def test_automatic_scheduler_wakes_while_a_slow_compile_is_running(self):
        first = threading.Event()
        more_memory = threading.Event()
        release = threading.Event()
        started = {name: threading.Event() for name in ("second", "third")}

        def compile_job(name):
            (first if name == "first" else started[name]).set()
            self.assertTrue(release.wait(5), name)
            return name

        def sample():
            return sb.MEMORY_HEADROOM + (11 if more_memory.is_set() else 8)

        queue = [(8, ("first",)), (6, ("second",)), (5, ("third",))]
        with mock.patch.object(sb, "MEMORY_SAMPLE_SECONDS", 0.02), cf.ThreadPoolExecutor(4) as ex:
            result = ex.submit(lambda: list(sb.admitted_compiles(
                ex, 3, 0, queue, compile_job, sample_memory=sample)))
            try:
                self.assertTrue(first.wait(5))
                self.assertFalse(any(event.is_set() for event in started.values()))
                more_memory.set()
                for event in started.values():
                    self.assertTrue(event.wait(5))
                self.assertFalse(result.done())
            finally:
                release.set()
            self.assertCountEqual(result.result(5), ["first", "second", "third"])

    def test_automatic_scheduler_throttles_samples_and_drains_under_headroom(self):
        now = 0
        available = sb.MEMORY_HEADROOM + 10
        sampled_at = []
        names = {}
        expected = [
            ({"first", "tiny"}, None),  # The sample can only fund one backfill.
            ({"first", "tiny"}, "first"),
            ({"tiny"}, "tiny"),  # RAM fell below the reserve. Wait for even the tiny job.
            ({"waiting"}, "waiting"),  # Still run one job with no available headroom.
            ({"small"}, "small"),
        ]

        def sample():
            sampled_at.append(now)
            return available

        def submit(_compile, name):
            future = cf.Future()
            names[future] = name
            return future

        def wait(running, *, timeout, return_when):
            nonlocal now, available
            want, complete = expected.pop(0)
            self.assertEqual({names[future] for future in running}, want)
            self.assertEqual(return_when, cf.FIRST_COMPLETED)
            if complete is None:
                self.assertEqual(timeout, sb.MEMORY_SAMPLE_SECONDS)
                now += timeout
                available = sb.MEMORY_HEADROOM - 1
                return set(), set(running)
            future = next(future for future in running if names[future] == complete)
            future.set_result(complete)
            return {future}, set(running) - {future}

        queue = [(7, ("first",)), (6, ("waiting",)), (3, ("small",)), (2, ("tiny",))]
        ex = SimpleNamespace(submit=submit)
        with mock.patch.object(sb.cf, "wait", side_effect=wait):
            result = list(sb.admitted_compiles(ex, 4, None, queue, None, sample_memory=sample,
                                               clock=lambda: now))
        self.assertEqual(result, ["first", "tiny", "waiting", "small"])
        self.assertEqual(sampled_at, [0, sb.MEMORY_SAMPLE_SECONDS])
        self.assertFalse(expected)

    def test_explicit_memory_budget_ignores_available_ram(self):
        started = []

        def submit(_compile, name):
            started.append(name)
            future = cf.Future()
            future.set_result(name)
            return future

        def wait(running, *, timeout, return_when):
            self.assertEqual(len(running), 1)
            self.assertIsNone(timeout)
            return original_wait(running, return_when=return_when)

        # Check both the lone oversized exception and the cap on concurrent jobs.
        tool = self.root / "tool.exe"
        tool.touch()
        opts = sb.Opts(["--no-profile", "--uam", str(tool), "--xlate", str(tool),
                        "--mem-gib", "0.125", str(self.extract), str(self.work)])
        queue = [(opts.mem + 1, ("oversized",)), (opts.mem, ("full",)), (1, ("small",))]
        ex = SimpleNamespace(submit=submit)
        original_wait = cf.wait
        with mock.patch.object(sb.cf, "wait", side_effect=wait):
            sample = mock.Mock(side_effect=AssertionError("fixed budget sampled RAM"))
            result = list(sb.admitted_compiles(ex, 3, opts.mem, queue, None, sample_memory=sample))
        self.assertEqual(result, ["oversized", "full", "small"])
        self.assertEqual(result, started)
        sample.assert_not_called()

    def test_translator_worker_restarts_and_records_manifest_without_reading_glsl(self):
        jobs = self.extraction_jobs([("cs", b"first", b"c1"), ("cs", b"first", b"c1"),
                                     ("cs", b"fail", b""), ("vs", b"third", b"")])
        self.opts.j = 1
        script = self.root / "worker.py"
        script.write_text(
            """
import gzip
import hashlib
import json
import os
from pathlib import Path
import sys

started = Path(__file__).with_suffix(".starts")
with started.open("ab") as f:
    f.write(b"x")
print('{"ready":1}', flush=True)
for line in sys.stdin:
    j = json.loads(line)
    part = Path(j["code_part"]).read_bytes()
    off = j["code_off"]
    data = part[off:off + j["code_len"]]
    if data == b"first":
        marker = started.with_suffix(".crashed")
        if not marker.exists():
            marker.touch()
            os._exit(9)
        off = j["c1_off"]
        data += Path(j["c1_part"]).read_bytes()[off:off + j["c1_len"]]
    if data == b"fail":
        print(json.dumps({"error": "bad shader", "where": "fixture"}), flush=True)
        continue
    Path(j["glsl_gz"]).write_bytes(gzip.compress(data))
    Path(j["bindings"]).write_text(json.dumps({"key": j["key"]}), encoding="utf-8")
    print(json.dumps({"sha1": hashlib.sha1(data).hexdigest(), "raw_len": len(data)}), flush=True)
""", encoding="utf-8")
        fails = {}
        with mock.patch.object(sb, "xlate_argv", return_value=[sys.executable, "-I", str(script)]), \
                mock.patch.object(sb, "read_glsl", side_effect=AssertionError("inflated GLSL")):
            sb.translate(self.opts, jobs, fails)
        self.assertEqual(fails, {shader_key(3): ("bad shader", "fixture")})
        self.assertEqual(script.with_suffix(".starts").read_bytes(), b"xxxx")
        self.assertFalse((self.work / "in").exists())
        for i, data in ((1, b"firstc1"), (2, b"firstc1"), (4, b"third")):
            self.assertEqual(sb.read_glsl(self.opts, shader_key(i)), data)
            self.assertEqual(sb.SourceManifest(self.opts).info(self.opts, shader_key(i)),
                             (hashlib.sha1(data).hexdigest(), len(data)))

    def test_uam_worker_recovers_after_exit_and_blocked_pipe_write(self):
        script = self.root / "batch.py"
        script.write_text(
            """
import os
from pathlib import Path
import sys
import time

print("O2N UAM BATCH 1", flush=True)
while line := sys.stdin.buffer.readline():
    stage, cap, retries, flat, reuse, npath, ndata = line.split()
    if cap == b"17":
        time.sleep(60)
    path = sys.stdin.buffer.read(int(npath)).decode("utf-8")
    data = sys.stdin.buffer.read(int(ndata))
    if data == b"crash":
        os._exit(7)
    Path(path).write_bytes(data)
    print("OK", len(data), flush=True)
""", encoding="utf-8")
        c = sb.Compiler(self.opts)
        c.batch_argv = [sys.executable, "-I", str(script)]
        src, dst = self.work / "no-staging.glsl", self.work / "module.dksh"
        self.opts.timeout = 1
        with contextlib.closing(c), mock.patch.object(sb, "UAM_RECYCLE", 2):
            self.assertLess(c.run_source("ps", dst, src, b"crash", 0)[0], 0)
            rc, err = c.run_source("cs", dst, src, b"x" * (512 << 10), 17)
            self.assertLess(rc, 0)
            self.assertIn("timeout", err)
            worker = next(iter(c.workers.values()))
            self.assertIsNone(worker.proc)
            for _ in range(2):
                self.assertEqual(c.run_source("vs", dst, src, b"ok", 0), (0, ""))
                self.assertEqual(dst.read_bytes(), b"ok")
            self.assertIsNone(worker.proc)
            self.assertEqual(c.run_source("ps", dst, src, b"x" * (sb.UAM_LARGE + 1), 0), (0, ""))
            self.assertIsNone(worker.proc)
        self.assertFalse(src.exists())

    def test_uam_auto_probe_falls_back_to_single_shot(self):
        script = self.root / "old.py"
        script.write_text('print("Usage: uam [options] file")\n', encoding="utf-8")
        c = sb.Compiler(self.opts)
        c.batch_argv = [sys.executable, "-I", str(script)]
        src, dst = self.work / "staged.glsl", self.work / "out.dksh"
        called, run = self.compiler()
        with contextlib.closing(c), run:
            self.assertEqual(c.run_source("ps", dst, src, b"GLSL", 32), (0, ""))
            self.assertFalse(c.batch_supported)
        self.assertEqual(called, [("ps", b"GLSL", 32)])


EXE = ".exe" if os.name == "nt" else ""
UAM = ROOT / "external" / "bin" / ("o2n-uam" + EXE)
XLATE = ROOT / "external" / "xlate" / "o2n_xlate.dll"


class P3RHotspotTests(unittest.TestCase):
    HEAVY_SCENE = {
        "73850d6671499cea": ("cd421f959352d9e4", None, "@sfilter:fast"),
        "c58b92d765b17873": ("ba8998514707b392", None, "@sfilter:fast"),
        "65b5d4cd8a4ac5c1": ("01d25c38c4a247c0", None, "@sfilter:fast"),
        "c7138bfac2562cb8": ("ae4cb48a46d25728", None, "@sfilter:fast"),
        "d95fb16baaed931d": ("e84e4d4c8e2d65f0", 72, "@gbuffer:fast"),
        "3dcbc93e7e5ca0d5": ("a002912294c42838", 70, "@gbuffer:fast"),
        "4ebcf1b0b0518298": ("caddc52f08db1685", None, "@contact:off"),
    }

    @classmethod
    def setUpClass(cls):
        cls.prepare = load("p3r_hotspots", "games/persona-3-reload/prepare_shaders.py")

    def test_unsigned_fraction_only_folds_absolute_consumers(self):
        select = "    temp_2 = !(!(temp_0 < 0.0)) ? (-(temp_1)) : temp_1;"
        abs_use = "    temp_3 = abs(temp_2) * 2.0;"
        self.assertEqual(self.prepare.unsigned_fraction([select, abs_use]),
                         ["", "    temp_3 = temp_1 * 2.0;"])
        signed_use = "    out_attr0.x = temp_2;"
        self.assertEqual(self.prepare.unsigned_fraction([select, abs_use, signed_use]),
                         [select, abs_use, signed_use])

    def test_aligned_lightmap_lane_carry(self):
        for base in (0, 1, 0xfffffff0, 0xffffffff, 0x80000007):
            for offset in (0, 16, 0x250, 0xfffffff0, 0x80000000):
                for lane in (0, 4, 8, 12):
                    row = (base + offset) & 0xffffffff
                    address = (row + lane) & 0xffffffff
                    split_carry = int(row < base) + int(address < row)
                    self.assertEqual(split_carry, int(address < base))

    def test_shared_irradiance_keeps_only_equal_quadratics(self):
        forward = "fma(intBitsToFloat(temp_1), temp_334, fma(intBitsToFloat(temp_2), temp_333, " \
                  "fma(intBitsToFloat(temp_3), temp_331, intBitsToFloat(temp_4) * temp_330)))"
        reverse = "fma(temp_334, intBitsToFloat(temp_1), fma(temp_333, intBitsToFloat(temp_2), " \
                  "fma(temp_331, intBitsToFloat(temp_3), temp_330 * intBitsToFloat(temp_4))))"
        lines = [f"    precise float captureR = max(0.0, linear + {forward});",
                 "    if (model == 6)", "    {", f"        opposite = {reverse};", "    }"]
        result = self.prepare.share_capture_quadratic(lines.copy())
        self.assertEqual(result[0], f"    precise float captureRQuad = {forward};")
        self.assertIn("        opposite = captureRQuad;", result)
        lines[3] = lines[3].replace("temp_4)", "temp_5)")
        with self.assertRaisesRegex(ValueError, "Different forward and reversed"):
            self.prepare.share_capture_quadratic(lines)

    def test_heavy_scene_profile_swaps_and_caps(self):
        profile = self.prepare.PROFILE
        self.assertIn("gpu_cold = on", (profile / "profile.ini").read_text(encoding="utf-8").splitlines())
        caps = sb.read_maxregs(profile / "maxregs.txt")
        pairs = {(key, dest) for key, _, _, dest in self.prepare.swaps()}
        rules = set()
        for name in ("39-contact-shadows.ini", "40-gbuffer.ini"):
            for line in (profile / "patches" / name).read_text(encoding="utf-8").splitlines():
                if line.startswith("shader_swap = "):
                    rules.add(tuple(line.split()[2:5]))
        for key, (dest, cap, option) in self.HEAVY_SCENE.items():
            with self.subTest(key=key):
                self.assertIn((option, key, dest), rules)
                self.assertIn((key, dest), pairs)
                self.assertEqual(caps.get(dest), cap)

    def test_loaded_shader_register_caps(self):
        caps = sb.read_maxregs(self.prepare.PROFILE / "maxregs.txt")
        for key, cap in {
            "4e494dee5cc70b92": 80,
            "3869c42e6d9aee77": 96,
            "556fe7b4535ca44d": 96,
            "9a93f7088d6df6a9": 80,
            "04601de810c16a37": 80,
            "359b8aa3691f3a83": 72,
        }.items():
            with self.subTest(key=key):
                self.assertEqual(caps.get(key), cap)
        self.assertFalse(any(key.startswith("976276d3") for key in caps))

    @unittest.skipUnless(UAM.is_file() and os.environ.get("O2N_P3R_GLSL"),
                         "set O2N_P3R_GLSL to a local translated P3R dump")
    def test_614mhz_depth_shaders_and_caps(self):
        folder = Path(os.environ["O2N_P3R_GLSL"])
        caps = sb.read_maxregs(self.prepare.PROFILE / "maxregs.txt")
        swaps = {key: (expected, transform, dest) for key, expected, transform, dest
                 in self.prepare.swaps(delta_only=True)}
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "shader.glsl"
            module_path = source.with_suffix(".dksh")

            def compile_shader(data, stage, cap=None):
                source.write_bytes(data)
                env = dict(os.environ)
                env.pop("O2N_UAM_MAXREG", None)
                if cap is not None:
                    env["O2N_UAM_MAXREG"] = str(cap)
                result = subprocess.run([str(UAM), "-s", stage, "-o", str(module_path),
                                         str(source)], env=env, capture_output=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                return sb.dksh_metrics(module_path)

            def translation(key):
                return gzip.decompress((folder / (key + ".glsl.gz")).read_bytes())

            def replacement(key, raw):
                expected, transform, dest = swaps[key]
                self.assertEqual(self.prepare.digest(raw), expected)
                original = raw.decode("utf-8").splitlines()
                changed = transform(original)
                self.assertEqual(changed, transform(original))
                data = ("\n".join(changed) + "\n").encode("utf-8")
                self.assertEqual(self.prepare.digest(data), dest)
                return data, dest

            for key in ("8f081b724f3bd510", "e2d9beabb484f203",
                        "831b7eb51caf5e7c", "f66f2bb86f259921"):
                with self.subTest(key=key):
                    raw = translation(key)
                    data, dest = replacement(key, raw)
                    original = raw.decode("utf-8").splitlines()
                    changed = data.decode("utf-8").splitlines()
                    differences = [(a, b) for a, b in zip(original, changed) if a != b]
                    self.assertEqual(len(original), len(changed))
                    self.assertEqual(len(differences), 1)
                    self.assertTrue(all(line.lstrip().startswith("if (") for line in differences[0]))
                    before = compile_shader(raw, "frag")
                    after = compile_shader(data, "frag", caps.get(dest))
                    self.assertEqual(after.scratch, 0)
                    self.assertLess(after.instructions, before.instructions)
                    self.assertGreaterEqual(after.warps, before.warps)
                    self.assertEqual(after.textures, before.textures)

            for key, old_cap in {
                "ed0797f7f12ddf85": None,
                "96c502615018e980": 69,
                "04d18ca5b34ea824": 70,
                "bc2bd4ade10e8d12": 67,
                "bb0e9357d643c653": None,
                "4bfb6e7c1f3af79d": None,
                "3e0e8f1d32c40252": None,
            }.items():
                with self.subTest(key=key):
                    material = key in ("4bfb6e7c1f3af79d", "3e0e8f1d32c40252")
                    if key == "3e0e8f1d32c40252":
                        data, dest = replacement("4bfb6e7c1f3af79d",
                                                 translation("4bfb6e7c1f3af79d"))
                        self.assertEqual(key, dest)
                    else:
                        data = translation(key)
                    stage = "frag" if material else "vert"
                    before = compile_shader(data, stage, old_cap)
                    after = compile_shader(data, stage, caps[key])
                    self.assertEqual(after.scratch, 0)
                    self.assertLess(after.gprs, before.gprs)
                    self.assertGreater(after.warps, before.warps)
                    self.assertLessEqual(after.instructions, before.instructions + 10)
                    self.assertEqual(after.textures, before.textures)

    @unittest.skipUnless(UAM.is_file() and os.environ.get("O2N_P3R_GLSL"),
                         "set O2N_P3R_GLSL to a local translated P3R dump")
    def test_real_p3r_hotspots(self):
        folder = Path(os.environ["O2N_P3R_GLSL"])
        caps = sb.read_maxregs(self.prepare.PROFILE / "maxregs.txt")
        keys = {"b6e377d0c80a4e27", "da326343f500e654", "41eca7f508872a91", "d8cae68d225424eb"}
        pairs = [(key, expected, transform, dest) for key, expected, transform, dest
                 in self.prepare.swaps(balanced=True) if key in keys]
        self.assertEqual(len(pairs), 4)
        heavy = [(key, expected, transform, dest) for key, expected, transform, dest
                 in self.prepare.swaps() if key in self.HEAVY_SCENE]
        self.assertEqual(len(heavy), len(self.HEAVY_SCENE))
        pairs += heavy
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            for key, expected, transform, dest in pairs:
                with self.subTest(key=key):
                    raw = gzip.decompress((folder / (key + ".glsl.gz")).read_bytes())
                    self.assertIn(self.prepare.digest(raw), (expected, self.prepare.NATIVE_LITE.get(key)))
                    original = raw.decode("utf-8").splitlines()
                    replacement = transform(original)
                    self.assertEqual(replacement, transform(original))
                    self.assertEqual(self.prepare.digest(("\n".join(replacement) + "\n").encode()), dest)
                    self.assertEqual([line for line in original if line.startswith("layout (location")],
                                     [line for line in replacement if line.startswith("layout (location")])
                    self.assertEqual([line for line in original if "discard;" in line],
                                     [line for line in replacement if "discard;" in line])
                    if transform is self.prepare.shared_shadow_filter:
                        self.assertEqual(sum("textureGatherOffset(" in line for line in original), 8)
                        self.assertEqual(sum("textureGatherOffset(" in line for line in replacement), 4)
                        self.assertEqual([line for line in original if "exp2(" in line],
                                         [line for line in replacement if "exp2(" in line])
                    if transform is self.prepare.scheduled_volume_material:
                        for operation in ("LoadMultiNative(", "texture(", "textureLod(", "out_attr"):
                            self.assertEqual(sorted(line for line in original if operation in line),
                                             sorted(line for line in replacement if operation in line))
                    if key == "d8cae68d225424eb":
                        discard = original.index("        discard;")
                        self.assertEqual(original[discard - 2:discard + 2],
                                         replacement[replacement.index("        discard;") - 2:
                                                     replacement.index("        discard;") + 2])
                    metrics = []
                    for name, lines, cap in ((key, original, None), (dest, replacement, caps.get(dest))):
                        source = out / (name + ".glsl")
                        module_path = out / (name + ".dksh")
                        source.write_bytes(("\n".join(lines) + "\n").encode())
                        env = dict(os.environ)
                        env.pop("O2N_UAM_MAXREG", None)
                        if cap is not None:
                            env["O2N_UAM_MAXREG"] = str(cap)
                        result = subprocess.run([str(UAM), "-s", "frag", "-o", str(module_path), str(source)],
                                                env=env, capture_output=True)
                        self.assertEqual(result.returncode, 0, result.stderr)
                        metrics.append(sb.dksh_metrics(module_path))
                    before, after = metrics
                    self.assertEqual(after.scratch, 0)
                    self.assertGreaterEqual(after.warps, before.warps)
                    self.assertLess(after.instructions, before.instructions)
                    self.assertLessEqual(after.textures, before.textures)
                    if key in self.HEAVY_SCENE:
                        self.assertLess(after.waits, before.waits)
                        self.assertLess(after.gprs, before.gprs)


class ShaderCacheTests(unittest.TestCase):
    def test_extraction_stamp_migrates_only_known_compatible_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / "summary.txt").touch()
            (out / "shaders.tsv").write_text("key\tstage\tpart\toffset\tcontrol\tcode\tsource\n"
                                             "0000000000000001\tvs\t0.bin\t0\t88\t8\tmain\n")
            dump = {"main": "a", "npdm": "b", "modules": []}
            want = {"dump": dump, **engine.extractor_identity(sx.__file__)}
            self.assertEqual(want["extract_format"], sx.EXTRACT_FORMAT)
            format_one = dict(want, extract_format=1)
            for sha in ("5f11bfe26809a86400c81adc720487f6b9fb6372",
                        "3b46e9a8b8ce62abfbe302a8540d5338ff1a99dd"):
                old = {"dump": dump, "extractor": sha}
                self.assertTrue(engine.extraction_reusable(old, format_one, out, {}))
                self.assertFalse(engine.extraction_reusable(old, want, out, {}))
            self.assertTrue(engine.extraction_reusable(want, want, out, {}))
            self.assertFalse(engine.extraction_reusable(format_one, want, out, {}))
            self.assertTrue(engine.extraction_reusable({
                "dump": dump,
                "extract": "233e99c241ac061eac5354fef5ac8d69174091a7acd587d4af9c326c3a84b287",
            }, format_one, out, {}))
            self.assertFalse(engine.extraction_reusable(dict(want, dump={}), want, out, {}))
            self.assertFalse(engine.extraction_reusable(
                {"dump": dump, "extractor": "unknown"}, want, out, {}))
            self.assertFalse(engine.extraction_reusable(
                dict(old, extract_format=sx.EXTRACT_FORMAT + 1), want, out, {}))
            (out / "shaders.tsv").unlink()
            self.assertFalse(engine.extraction_reusable(want, want, out, {}))
        with mock.patch.dict(os.environ, {"O2N_SHADER_JOBS": " 12 "}):
            self.assertEqual(engine.shader_job_options(), ["-j", "12"])
            self.assertEqual(engine.build_options()[:2], ["-j", "12"])

    def test_extraction_requires_at_least_one_shader_row(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / "summary.txt").write_text("shaders: 0 ()\n")
            dump = {"main": "a", "npdm": "b", "modules": []}
            want = {"dump": dump, "extract_format": sx.EXTRACT_FORMAT}
            legacy = {"dump": dump, "extractor": engine.EXTRACT_FORMAT_1[0]}
            manifest = out / "shaders.tsv"
            header = b"key\tstage\tpart\toffset\tcontrol\tcode\tsource"
            for data in (b"", header, header + b"\n", header + b"\r\n"):
                with self.subTest(data=data):
                    manifest.write_bytes(data)
                    self.assertFalse(engine.extraction_reusable(want, want, out, {}))
                    self.assertFalse(engine.extraction_reusable(legacy, want, out, {}))

    def test_translation_stamp_migrates_and_checks_semantic_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            opts = SimpleNamespace(xlate=root / "o2n_xlate.dll", host=None)
            opts.xlate.write_bytes(b"legacy wrapper")
            runtime = root / "coreclr.dll"
            runtime.write_bytes(b"runtime")
            for name in sb.XLATE_LIBRARIES:
                (root / name).write_bytes(name.encode())
            libraries = sb.file_hash([root / name for name in sb.XLATE_LIBRARIES], 64)
            with mock.patch.object(sb, "XLATE_LEGACY_LIBRARIES", libraries), \
                    mock.patch.object(sb, "xlate_output_version", return_value=1) as version:
                legacy = {"xlate": "3ac72dbc4a5d293b"}
                current = sb.translator_identity(opts)
                self.assertTrue(sb.same_translator(legacy, current))
                self.assertFalse(sb.same_translator({"xlate": "unknown"}, current))
                opts.xlate.write_bytes(b"worker wrapper")
                runtime.write_bytes(b"updated runtime")
                self.assertEqual(current, sb.translator_identity(opts))
                version.return_value = 2
                self.assertFalse(sb.same_translator(legacy, sb.translator_identity(opts)))
                self.assertFalse(sb.same_translator(current, sb.translator_identity(opts)))
                version.return_value = 1
                opts.host = root / "host.json"
                opts.host.write_bytes(b'{"answer": true}')
                with_host = sb.translator_identity(opts)
                self.assertFalse(sb.same_translator(legacy, with_host))
                renamed = root / "renamed.json"
                opts.host.rename(renamed)
                opts.host = renamed
                self.assertEqual(with_host, sb.translator_identity(opts))
                opts.host.write_bytes(b'{"answer": false}')
                self.assertFalse(sb.same_translator(with_host, sb.translator_identity(opts)))
                opts.host = None
                opts.vs_masks = None
                self.assertEqual(current, sb.translator_identity(opts))
                a, b = shader_key(1), shader_key(2)
                opts.vs_masks = {a: 0, b: 4}
                masked = sb.translator_identity(opts)
                self.assertFalse(sb.same_translator(current, masked))
                opts.vs_masks = {b: 4, a: 0}
                self.assertEqual(masked, sb.translator_identity(opts))
                opts.vs_masks.pop(a)
                self.assertFalse(sb.same_translator(masked, sb.translator_identity(opts)))
                opts.vs_masks = None
                for name in sb.XLATE_LIBRARIES:
                    lib = root / name
                    lib.write_bytes(b"changed")
                    self.assertFalse(sb.same_translator(legacy, sb.translator_identity(opts)))
                    self.assertFalse(sb.same_translator(current, sb.translator_identity(opts)))
                    lib.write_bytes(name.encode())
                self.assertFalse(sb.same_translator(current, dict(current, xlate_debug=True)))


class ShaderProgressProtocolTests(unittest.TestCase):
    def test_engine_preserves_exact_eta_and_accepts_progress_without_it(self):
        main = SimpleNamespace(label="")
        second = SimpleNamespace(label="second version: ")
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            print("o2n_shbuild: translated 1 of 12")
            sb.shader_progress(main, "translated", 10, 12, 47)
            sb.shader_progress(main, "compiled", 3, 20, 721)
            sb.shader_progress(second, "translated", 10, 12, 65)
            sb.shader_progress(second, "compiled", 4, 20, 3785)
            sb.shader_progress(second, "compiled", 20, 20)
        output.seek(0)
        proc = SimpleNamespace(stdout=output, wait=lambda: 0)
        with mock.patch.object(engine, "write_job"), \
                mock.patch.object(engine.subprocess, "Popen", return_value=proc), \
                mock.patch.object(engine, "emit") as emit:
            engine.run_tool("profile", "build", ["build"])
        self.assertEqual([c for c in emit.call_args_list if c.args == ("progress",)], [
            mock.call("progress", task="translate", done=1, total=12, unit="shaders",
                      text="Part 2 of 3, translating"),
            mock.call("progress", task="translate", done=10, total=12, unit="shaders",
                      text="Part 2 of 3, translating", eta_sec=47),
            mock.call("progress", task="compile", done=3, total=20, unit="sources",
                      text="Part 3 of 3, compiling", eta_sec=721),
            mock.call("progress", task="translate", done=10, total=12, unit="shaders",
                      text="Part 3 of 3, second version: translating", eta_sec=65),
            mock.call("progress", task="compile", done=4, total=20, unit="sources",
                      text="Part 3 of 3, second version: compiling", eta_sec=3785),
            mock.call("progress", task="compile", done=20, total=20, unit="sources",
                      text="Part 3 of 3, second version: compiling"),
        ])


class ShaderExtractionTests(unittest.TestCase):
    @staticmethod
    def entry(number, copy=0, *, compressed=False):
        # Distinct copies of the same key can have different trailing control bytes.
        ctl = bytearray(0x50)
        ctl[:8] = sx.CTL_MAGIC + b"\xc9\0\0\0"
        code = struct.pack("<II", 1, number)
        struct.pack_into("<I", ctl, 0x44, len(code))
        ctl[-1] = copy
        data = bytearray(0x140)
        data[:4] = sx.GLSLC_MAGIC
        struct.pack_into("<I", data, 0x30, 0xc9)
        struct.pack_into("<I", data, 0x5c, len(data) + len(ctl) + len(code))
        struct.pack_into("<I", data, 0x64, 1)
        struct.pack_into("<3I", data, 0xa8, len(ctl) + len(code), len(data), 0)
        struct.pack_into("<4I", data, 0xd8, 0, len(ctl), len(code), len(ctl))
        payload = b"_S2G" + data + ctl + code
        if compressed:
            payload = zlib.compress(payload)
            payload = struct.pack("<I", len(payload)) + payload
        header = bytearray(0x30)
        struct.pack_into("<8sQQ", header, 0, sx.IDRK, len(header) + len(payload), len(payload))
        struct.pack_into("<I", header, 0x2c, 0x100000 if compressed else 0)
        return header + payload, sx.shader_key(ctl, code)

    def test_engine_logs_shader_counts_alongside_progress(self):
        line = "o2n_shextract: 512/1024 files, 10 shader copies found"
        proc = SimpleNamespace(stdout=io.StringIO(line + "\n"), wait=lambda: 0)
        with mock.patch.object(engine, "write_job"), \
                mock.patch.object(engine.subprocess, "Popen", return_value=proc), \
                mock.patch.object(engine, "emit") as emit:
            engine.run_tool("profile", "extract", ["extract"])
        self.assertIn(mock.call("progress", task="extract", done=512, total=1024,
                               unit="files", text="Part 1 of 3, finding the shaders"),
                      emit.call_args_list)
        emit.assert_any_call("log", level="info", text=line)

    def test_large_loose_file_set_batches_with_bounded_submission(self):
        # Defer all execution until wait(), and finish the latest submitted
        # job first so an earlier source's duplicate arrives last.
        class DeferredPool:
            def __init__(self):
                self.pending = {}
                self.high_water = self.submitted = 0
                self.large_high_water = 0

            def __enter__(self):
                return self

            def __exit__(self, *exc):
                pass

            def submit(self, fn, *args):
                future = cf.Future()
                self.pending[future] = fn, args
                self.high_water = max(self.high_water, len(self.pending))
                self.large_high_water = max(self.large_high_water, sum(
                    task.large_loose() for _, (task, _) in self.pending.values()))
                self.submitted += 1
                return future

            def wait(self, pending, *, timeout, return_when):
                self_test.assertEqual(pending.keys(), self.pending.keys())
                self_test.assertEqual(return_when, cf.FIRST_COMPLETED)
                future = next(reversed(self.pending))
                fn, args = self.pending.pop(future)
                future.set_result(fn(*args))
                return {future}, self.pending.keys()

        count = 200_000
        workers = 3
        self_test = self
        pool = DeferredPool()
        earlier, later = "/000000.bin", "/199999.bin"
        blobs = {label: self.entry(1, copy)[0][0x34:]
                 for label, copy in ((earlier, 1), (later, 2))}

        def scan(path, label, size, found):
            if label in blobs:
                sx.scan_blob(blobs[label], label, found)

        def extract(jobs, out):
            out.mkdir()
            log = io.StringIO()
            rows = {}
            with contextlib.redirect_stdout(log):
                results = sx.scan_jobs(jobs, out, out, workers, (), sx.collections.Counter(), set())
                for label, part, index in results:
                    for key, (stage, offset, ctl, code, where) in index.items():
                        with (out / part).open("rb") as f:
                            f.seek(offset)
                            rows.setdefault(key, (stage, label, where, f.read(ctl + code)))
            return rows, log.getvalue()

        files = [(f"{i:06}.bin", f"/{i:06}.bin", 128) for i in range(count)]
        main = sx.ScanJob("main", "main", 0, 0)
        with mock.patch("builtins.open", side_effect=AssertionError("unexpected header read")):
            loose = list(sx.romfs_jobs(files, (), workers, sx.collections.Counter()))
        large = [sx.ScanJob(f"large{i}", f"/large{i}", sx.LARGE_LOOSE_BYTES, count + i + 1)
                 for i in range(4)]
        jobs = [main, *large, *loose]
        unbatched = [main, loose[0]._replace(batch=False), loose[-1]._replace(batch=False)]
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sx, "scan_one", scan), \
                mock.patch.object(sx.cf, "ProcessPoolExecutor", return_value=pool), \
                mock.patch.object(sx.cf, "wait", side_effect=pool.wait):
            root = Path(tmp)
            rows, log = extract(jobs, root / "batched")
            self.assertEqual(pool.submitted, 1 + len(large)
                             + (count + sx.LOOSE_BATCH_MAX_FILES - 1) // sx.LOOSE_BATCH_MAX_FILES)
            self.assertEqual(pool.high_water, workers * 4)
            self.assertEqual(pool.large_high_water, sx.LARGE_LOOSE_IN_FLIGHT)
            self.assertEqual(len(list((root / "batched").iterdir())), 2)
            expected, _ = extract(unbatched, root / "unbatched")
            self.assertEqual(rows, expected)
            _, label, where, data = next(iter(rows.values()))
            self.assertEqual(label, earlier)
            self.assertEqual(where, earlier + "#GLSLC@0x0")
            self.assertEqual(data[0x4f], 1)
            total = count + len(large) + 1
            self.assertIn(f"0/{total} files", log)
            self.assertIn(f"{total}/{total} files, 2 shader copies found", log)

    def test_empty_loose_files_leave_no_part(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            empty, plain = root / "empty", root / "plain"
            empty.touch()
            plain.write_bytes(b"no shaders here")
            main = root / "main"
            main.write_bytes(b"NSO0" + bytes(0xfc))
            jobs = [sx.ScanJob(str(main), "main", 0, 0),
                    sx.ScanJob(str(plain), "/plain", plain.stat().st_size, 1, batch=True),
                    sx.ScanJob(str(empty), "/empty", 0, 2, batch=True)]
            tasks, _ = sx.scan_tasks(jobs, root, root)
            self.assertEqual(len(tasks), 2)
            self.assertEqual(len(tasks[1].jobs), 2)
            for task in tasks:
                self.assertEqual(sx.scan_task(task, ()), ([], set(), 0))
                self.assertFalse(Path(task.part).exists())

    def test_loose_read_and_mmap_find_the_same_program(self):
        bnsh = bytearray(0x160)
        bnsh[:8] = sx.BNSH_MAGIC
        bnsh[0x60:0x64] = b"grsc"
        struct.pack_into("<IQ", bnsh, 0x7c, 1, 0x90)
        struct.pack_into("<Q", bnsh, 0xa0, 0xd0)
        keys = []
        for slot, record, shader_type in ((0, 0x110, 1), (4, 0x130, 5)):
            ctl = self.entry(slot)[0][-0x58:-8]
            code = struct.pack("<II", shader_type << 10, slot)
            offset = len(bnsh)
            struct.pack_into("<Q", bnsh, 0xd8 + slot * 8, record)
            struct.pack_into("<QQII", bnsh, record + 8, offset, offset + len(ctl),
                             len(code), len(ctl))
            bnsh.extend(ctl + code)
            keys.append(sx.shader_key(ctl, code))
        loose, loose_key = self.entry(10)
        raw = bnsh + loose[0x34:]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            path = root / "program"
            path.write_bytes(raw)
            job = sx.ScanJob(str(path), "/program", len(raw), 1)
            parts = [root / name for name in ("read.bin", "mmap.bin")]
            results = []
            for limit, part in zip((len(raw), 0), parts):
                with mock.patch.object(sx, "LOOSE_READ_BYTES", limit):
                    results.append(sx.scan_task(sx.ScanTask((job,), part, len(raw)), ()))
            self.assertEqual(results[0], results[1])
            self.assertEqual(parts[0].read_bytes(), parts[1].read_bytes())
            records, programs, _ = results[0]
            self.assertEqual(set(records[0][2]), {*keys, loose_key})
            self.assertEqual(programs, {(keys[0], "-", "-", "-", keys[1])})

    def test_small_cra_and_linkdata_match_individual_archive_scan(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exefs, romfs = root / "exefs", root / "romfs"
            exefs.mkdir()
            romfs.mkdir()
            (exefs / "main").write_bytes(b"NSO0" + bytes(0xfc))
            competing, shared = self.entry(1, 1)
            (romfs / "loose").write_bytes(competing)
            link, linked = self.entry(2)
            link = link[0x34:]
            (romfs / "DATA1.bin").write_bytes(link)
            (romfs / "DATA0.bin").write_bytes(struct.pack("<4Q", 0, len(link), len(link), 0))

            nro = bytearray(0x200)
            nro[0x10:0x14] = b"NRO0"
            struct.pack_into("<I", nro, 0x24, 0x100)
            # The two adrp/add pairs read the CRA file table and checksums.
            struct.pack_into("<6I", nro, 0x40, 0x90000000, 0x91040000, 0x52800240,
                             0x78e0d800, 0x1b000000, 0x52800080)
            struct.pack_into("<4I", nro, 0x60, 0x90000000, 0x91060000, 0xd28e6aa0, 0xf2aaaca0)
            archive = bytearray(b"CRA." + bytes(12))
            for i, name in enumerate(("a", "b")):
                entry, key = self.entry(1 if i == 0 else 3, 2)
                raw = entry[0x34:]
                plain = raw + bytes(-len(raw) % 16)
                offset = len(archive)
                archive.extend(sx.o2n_cra.scramble(name, plain))
                word = sx.o2n_cra.sum_word(name)
                total = sum(struct.unpack_from("<Q", plain, pos + word * 8)[0]
                            for pos in range(0, len(plain), 16)) & ((1 << 64) - 1)
                record = 0x104 + i * 18
                struct.pack_into("<HBBI", nro, record, 0, 0, 0xff, len(raw) ^ 0xff00ff00)
                nro[record + 8:record + 13] = (offset ^ 0xff00ff00ff).to_bytes(5, "little")
                nro[record + 13] = (i - ord(name)) & 0x7f
                struct.pack_into("<I", nro, 0x180 + i * 4, (total ^ (total >> 32)) & 0xffffffff)
            mod = root / "test.nro"
            mod.write_bytes(nro)
            (romfs / "archive").write_bytes(archive)
            romfs_path = str(romfs)

            def run(name, cutoff, options=()):
                output = root / name
                cli = ["extract", "-j", "2", *options, str(exefs), romfs_path, str(output)]
                with mock.patch.object(sys, "argv", cli), \
                        mock.patch.object(sx, "CRA_SPLIT_MIN_BYTES", cutoff), \
                        mock.patch.object(sx.cf, "ProcessPoolExecutor", cf.ThreadPoolExecutor), \
                        contextlib.redirect_stdout(io.StringIO()), \
                        contextlib.redirect_stderr(io.StringIO()) as stderr:
                    sx.main()
                return output, stderr.getvalue()

            missing, warning = run("missing", sx.CRA_SPLIT_MIN_BYTES)
            self.assertIn("no module holds its file table", warning)
            self.assertIn(sx.CRA_NO_MODULE, (missing / "summary.txt").read_text())
            self.assertEqual(set(sb.load_extract(missing)), {shared, linked})
            files = sx.romfs_files(romfs_path)
            jobs = list(sx.romfs_jobs(files, (), 2, sx.collections.Counter()))
            self.assertEqual({job.label for job in jobs}, {"/archive", "/loose", "/DATA1.bin"})
            self.assertFalse(next(job.batch for job in jobs if job.label == "/DATA1.bin"))
            self.assertTrue(next(job.batch for job in jobs if job.label == "/archive"))
            if os.name == "nt":
                # The Windows directory iterator and path join can use different separators.
                for old, new in (("\\", "/"), ("/", "\\")):
                    mixed = [(path.replace(old, new) if label == "/DATA0.bin" else path, label, size)
                             for path, label, size in files]
                    self.assertEqual(list(sx.romfs_jobs(mixed, (), 2, sx.collections.Counter())), jobs)

            def payloads(out):
                lines = (out / "shaders.tsv").read_text().splitlines()[1:]
                rows = {}
                for line in lines:
                    k, st, part, offset, ctl, code, where = line.split("\t")
                    start = int(offset)
                    data = (out / "parts" / part).read_bytes()
                    rows[k] = st, where, data[start:start + int(ctl) + int(code)]
                return rows

            batched, _ = run("batched", sx.CRA_SPLIT_MIN_BYTES, ("--nro", str(mod)))
            split, _ = run("split", 1, ("--nro", str(mod)))
            rows = payloads(batched)
            self.assertEqual(rows, payloads(split))
            self.assertEqual(set(rows), {shared, linked, key})
            self.assertEqual(rows[shared][1].split("#")[0], "/loose")
            self.assertEqual(rows[shared][2][0x4f], 1)
            self.assertEqual(rows[key][1], "/archive#b#GLSLC@0x0")
            for name in ("summary.txt", "programs.tsv"):
                self.assertEqual((batched / name).read_bytes(), (split / name).read_bytes())

    def test_zbic_main_takes_precedence_over_batched_loose_shader(self):
        if not sx.o2n_zbic._decoder_path().is_file():
            self.skipTest("build o2n-zbic to test extraction")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exefs, romfs, output = root / "exefs", root / "romfs", root / "out"
            exefs.mkdir()
            romfs.mkdir()
            entry, key = self.entry(1, 1)
            plain = entry[0x34:]
            raw = (b"ZBIC\x60" + struct.pack("<H", len(plain) - 256)
                   + ((len(plain) << 3) | 1).to_bytes(3, "little") + plain)
            nso = bytearray(0x100)
            nso[:4] = b"NSO0"
            struct.pack_into("<I", nso, 12, 0x89)
            struct.pack_into("<III", nso, 0x10, len(nso), 0, len(plain))
            for i in (1, 2):
                struct.pack_into("<III", nso, 0x10 + i * 16, len(nso) + len(raw), i * 0x1000, 0)
            struct.pack_into("<I", nso, 0x60, len(raw))
            nso[0xa0:0xc0] = hashlib.sha256(plain).digest()
            (exefs / "main").write_bytes(nso + raw)
            (romfs / "loose").write_bytes(self.entry(1, 2)[0])
            result = subprocess.run([sys.executable, "-I", "-B", "-X", "utf8", sx.__file__, "-j", "2",
                                     str(exefs), str(romfs), str(output)],
                                    capture_output=True, encoding="utf-8", timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(set(sb.load_extract(output)), {key})
            self.assertIn("main#GLSLC@0x0", (output / "shaders.tsv").read_text())
            self.assertEqual((output / "parts" / "0.bin").read_bytes()[0x4f], 1)

    def test_large_idrk_and_pdrk_keep_original_index_and_part_bytes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exefs, romfs = root / "exefs", root / "romfs"
            exefs.mkdir()
            romfs.mkdir()
            (exefs / "main").write_bytes(b"NSO0" + bytes(0xfc))
            for i, prefix in enumerate((b"", sx.PDRK + struct.pack("<Q", 0x10))):
                a, akey = self.entry(i * 10)
                b, bkey = self.entry(i * 10 + 1, compressed=True)
                c, ckey = self.entry(i * 10 + 2)
                duplicate, _ = self.entry(i * 10, 1)
                (romfs / f"{i}.fdata").write_bytes(prefix + a + b + duplicate + c)
            runner = ("import sys; sys.path.insert(0, sys.argv.pop(1)); "
                      "import o2n_shextract as s; s.IDRK_SPLIT_MIN_BYTES = 1; s.main()")
            for workers in (1, 3):
                out = root / str(workers)
                run = subprocess.run([sys.executable, "-I", "-B", "-c", runner,
                                      str(ROOT / "tools/shaders"), "-j", str(workers),
                                      str(exefs), str(romfs), str(out)],
                                     capture_output=True, text=True, timeout=30)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                if workers == 3:
                    for i in range(2):
                        self.assertIn(f"{i}.fdata (range 2/", run.stdout)
            rows = sb.load_extract(root / "3")
            self.assertEqual(len(rows), 6)
            self.assertEqual({row[1] for row in rows.values()}, {"1.bin", "2.bin"})
            for key in (akey, bkey, ckey):
                _, part, offset, size, _ = rows[key]
                self.assertEqual((root / "3" / "parts" / part).read_bytes()[offset + size - 1], 0)
            for name in ("shaders.tsv", "programs.tsv", "summary.txt",
                         "parts/1.bin", "parts/2.bin"):
                self.assertEqual((root / "1" / name).read_bytes(), (root / "3" / name).read_bytes())


class ShaderWorkerIntegrationTests(unittest.TestCase):
    @unittest.skipUnless(XLATE.is_file(), "build the translator to test the merge switch")
    def test_real_merge_u16_triples_matches_host_override(self):
        if (sb.xlate_output_version(XLATE) or 0) < 11:
            self.skipTest("rebuild the translator with the merge switch")
        argv = sb.xlate_argv(XLATE)
        # Load a storage buffer pointer from c0 and issue three STG.U16 at offsets 0, 2 and 4.
        ops = [(0xa02 | (2 << 16) | (0x210 << 38), 0xf00),
               (0xa02 | (3 << 16) | (0x214 << 38), 0xf00),
               (0x802 | (4 << 16) | (0xcafe << 32), 0xf00)]
        ops += [(0x386 | (2 << 24) | (4 << 32) | (offset << 40), 0x500 | (1 << 52))
                for offset in (0, 2, 4)]
        ops.append((0x94d, 7 << 23))
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            code, jobs, host = (root / name for name in ("code", "jobs.json", "host.json"))
            code.write_bytes(b"".join(struct.pack("<QQ", lo | (7 << 12), hi | (7 << 46)) for lo, hi in ops))
            job = {"key": "triple", "stage": "cs", "code": str(code)}
            jobs.write_text(json.dumps([job]), encoding="utf-8")

            def translate(folder, args):
                out = root / folder
                subprocess.run(argv + ["glsl", str(jobs), str(out), *args],
                               capture_output=True, check=True, timeout=30)
                return (out / "triple.glsl").read_bytes()

            host.write_text(json.dumps({sb.MERGE_U16: True}), encoding="utf-8")
            expected = translate("host", [str(host)])
            self.assertIn(b"StoreU16x3_", expected)
            host.write_text(json.dumps({sb.MERGE_U16: False}), encoding="utf-8")
            args = [str(host), "--merge-u16-triples"]
            self.assertNotIn(b"StoreU16x3_", translate("baseline", [str(host)]))
            self.assertEqual(translate("flag", args), expected)
            gz = root / "worker.glsl.gz"
            request = dict(job, glsl_gz=str(gz), bindings=str(root / "worker.json"))
            with sb.FramedWorker(argv + ["worker", *args], sb.XLATE_READY) as worker:
                line, _ = worker.exchange((json.dumps(request).encode() + b"\n",), 15)
            self.assertIn("raw_len", json.loads(line))
            self.assertEqual(gzip.decompress(gz.read_bytes()), expected)

    @unittest.skipUnless(XLATE.is_file(), "build the translator to test the worker")
    def test_real_translator_slices_and_gzip_match_legacy_output(self):
        argv = sb.xlate_argv(XLATE)
        if argv[0] == "dotnet" and shutil.which("dotnet") is None:
            self.skipTest("the framework-dependent translator requires dotnet")
        # One unpredicated Ampere EXIT instruction, with a separate c1 slice.
        code = struct.pack("<QQ", 0x794d, 0)
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            part = folder / "shader.part"
            part.write_bytes(b"prefix" + code + b"separator" + b"constant")
            code_file, c1_file = folder / "code", folder / "c1"
            code_file.write_bytes(code)
            c1_file.write_bytes(b"constant")
            base = {"key": "test", "stage": "cs", "local": [4, 2, 1]}
            legacy = folder / "legacy.json"
            legacy.write_text(json.dumps([dict(base, code=str(code_file), c1=str(c1_file))]),
                              encoding="utf-8")
            subprocess.run(argv + ["glsl", str(legacy), tmp], capture_output=True, check=True)
            gz, meta = folder / "worker.gz", folder / "worker.json"
            direct = dict(code_part=str(part), code_off=6, code_len=16,
                          c1_part=str(part), c1_off=31, c1_len=8)
            fallback = dict(code_file=str(code_file), c1_file=str(c1_file))
            with sb.FramedWorker(argv + ["worker"], sb.XLATE_READY, limit=10) as worker:
                for fields in (dict(direct, c1_len=9), direct, fallback):
                    request = dict(base, **fields, glsl_gz=str(gz), bindings=str(meta))
                    line, _ = worker.exchange((json.dumps(request).encode() + b"\n",), 15)
                    response = json.loads(line)
                    if fields.get("c1_len") == 9:
                        self.assertIn("JsonException: Invalid range for c1", response["error"])
                        continue
                    raw = (folder / "test.glsl").read_bytes()
                    self.assertEqual(gzip.decompress(gz.read_bytes()), raw)
                    self.assertEqual(response, {"sha1": hashlib.sha1(raw).hexdigest(), "raw_len": len(raw)})
                    self.assertEqual(meta.read_bytes(), (folder / "test.json").read_bytes())

    @unittest.skipUnless(UAM.is_file(), "build uam to test batch compilation")
    def test_real_uam_batch_matches_single_shot_across_options_and_error(self):
        shaders = ROOT / "src" / "runtime" / "shaders"
        vs = (shaders / "benchfat8_vsh.glsl").read_bytes()
        ps = (shaders / "selftest_fsh.glsl").read_bytes()
        cs = (shaders / "benchfetchbuf_csh.glsl").read_bytes()
        prefix = sb.setarch_prefix() + [str(UAM)]
        with tempfile.TemporaryDirectory() as tmp, \
                sb.FramedWorker(prefix + ["--batch"], sb.UAM_READY, limit=10) as worker:
            src = Path(tmp) / "input.glsl"
            single, batch = Path(tmp) / "single.dksh", Path(tmp) / "batch.dksh"
            for stage, data, cap, retries, flat, reuse in (
                    ("vert", vs, 32, 3, 0, 0), ("frag", b"invalid\x1a GLSL", 48, 1, 0, 0),
                    ("comp", cs + b"\n//" + b"x" * (260 << 10), 48, 7, 1, 1),
                    ("frag", ps, 64, 16, 0, 0), ("vert", vs, 0, 3, 0, 0)):
                with self.subTest(stage=stage, cap=cap):
                    src.write_bytes(data)
                    env = dict(os.environ, O2N_UAM_MAXREG=str(cap), UAM_RA_RETRIES=str(retries))
                    for option, enabled in (("O2N_UAM_FLAT_SPILL", flat), ("UAM_SPILL_SLOT_REUSE", reuse)):
                        if enabled:
                            env[option] = "1"
                        else:
                            env.pop(option, None)
                    result = subprocess.run(prefix + ["-s", stage, "-o", str(single), str(src)],
                                            env=env, capture_output=True, timeout=30)
                    path = os.fsencode(batch)
                    header = f"{stage} {cap} {retries} {flat} {reuse} {len(path)} {len(data)}\n".encode()
                    line, _ = worker.exchange((header, path, data), 30)
                    if data.startswith(b"invalid"):
                        self.assertNotEqual(result.returncode, 0)
                        self.assertTrue(line.startswith(b"ERR 1 "), line)
                    else:
                        self.assertEqual(result.returncode, 0, result.stderr)
                        self.assertEqual(line, f"OK {single.stat().st_size}".encode())
                        self.assertEqual(single.read_bytes(), batch.read_bytes())
                self.assertIsNotNone(worker.proc)

    @unittest.skipUnless(UAM.is_file(), "build uam to test fragment shader epilogues")
    def test_real_uam_emits_epilogue_with_early_return(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, raw = Path(tmp) / "early_return.glsl", Path(tmp) / "early_return.bin"
            # The normal path reaches the epilogue before the else branch's RET.
            src.write_bytes(b"#version 450\nlayout(location = 0) out vec4 color;\n"
                            b"void main() {\n"
                            b"    if (gl_FragCoord.x > 1.0) { color = vec4(1.0); }\n"
                            b"    else { color = vec4(0.0); return; }\n"
                            b"}\n")
            result = subprocess.run([str(UAM), "-s", "frag", "-r", str(raw), str(src)],
                                    capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            code = raw.read_bytes()
        opcodes = set()
        # Each 32-byte Maxwell bundle starts with an 8-byte scheduling word.
        for offset, (insn,) in enumerate(struct.iter_unpack("<Q", code)):
            if offset % 4 == 0:
                continue
            opcode = (insn >> 32) & 0xfff00000
            opcodes.add(opcode)
            if opcode in (0xe2700000, 0xe2400000):  # PRET, BRA
                displacement = (insn >> 20) & 0xffffff
                displacement = (displacement ^ 0x800000) - 0x800000
                target = (offset + 1) * 8 + displacement
                self.assertNotEqual(target, 0 if opcode == 0xe2700000 else 8)
        self.assertIn(0xe3000000, opcodes)  # EXIT

    def test_tgsi_merge_reuses_successes_only(self):
        changes = sb.UamChanges(str(UAM), "e79c5720f25eda3f")
        memo = {"uam_id": "3f0066b76e0e1d78", "rc": 0}
        self.assertEqual(changes.steps(memo["uam_id"]), [[]])
        self.assertTrue(changes.keeps(memo, None, None))
        memo["note"] = "compiled without 'precise'"
        self.assertTrue(changes.keeps(memo, None, None))
        self.assertFalse(changes.keeps(dict(memo, uam_id="43e3240feb0a9a98"), None, None))
        for rc in (-1, 1):
            self.assertFalse(changes.keeps(dict(memo, note="", rc=rc), None, None))

    @unittest.skipUnless(UAM.is_file(), "build uam to test the TGSI temporary limit")
    def test_tgsi_merge_only_above_limit(self):
        # An indirect array supplies most of the pressure cheaply. The scalar
        # chain adds 110 plain temps including addressing and buffer access.
        shader = """#version 450
layout(local_size_x=1) in;
layout(std430,binding=0) buffer Data { float value; };
void main() {
    float a[%d];
    uint i = gl_GlobalInvocationID.x & 1023u;
    a[i] = value;
    a[i + 1u] = -value;
    precise float x = a[i + (i & 1u)];
""" + "    x = sin(x) + x;\n" * 100 + "    value = x;\n}\n"
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "test.glsl"
            env = os.environ.copy()
            # Pin both sides of the threshold for o2n-uam cc640003d93cd62e.
            # The DKSH output matches byte for byte on Linux and Windows MSYS2.
            expected = {
                65362: "e1a613d019f5a30b76db455254cec722d5355a0ed763e7779a1513ad05a281e6",
                65363: "d5381a764a3a9697fe2184f1c731c0bf1c7a65e025abbd1610a31529ecb02efa",
            }
            for size in (65362, 65363, 65536):
                src.write_text(shader % size, encoding="ascii")
                dst = Path(tmp) / ("%d.dksh" % size)
                result = subprocess.run([str(UAM), "-s", "comp", "-o", str(dst), str(src)],
                                        env=env, capture_output=True, text=True, timeout=60)
                if size == 65536:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("before merge: 65646, after merge: 65539", result.stderr)
                    self.assertIn("TGSI indexes at most 65472 and 32767", result.stderr)
                    self.assertFalse(dst.exists())
                    continue
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue(dst.read_bytes().startswith(b"DKSH"))
                self.assertEqual(hashlib.sha256(dst.read_bytes()).hexdigest(), expected[size])
                if size == 65362:
                    self.assertNotIn("before merge", result.stderr)
                else:
                    self.assertIn("before merge: 65473, after merge: 65366", result.stderr)

    @unittest.skipUnless(UAM.is_file(), "build uam to check sparse vertex inputs")
    def test_sparse_vertex_locations(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "sparse.vert"
            dst = Path(tmp) / "shader.dksh"
            modules = []
            for slot in (1, 16, 31, 32):
                src.write_text("#version 450\nlayout(location=0) in vec4 pos;\n"
                               f"layout(location={slot}) in vec4 offset;\n"
                               "void main() { gl_Position = pos + offset; }\n")
                result = subprocess.run([str(UAM), "-s", "vert", "-o", str(dst), str(src)],
                                        capture_output=True, text=True)
                if slot == 32:
                    self.assertNotEqual(result.returncode, 0)
                else:
                    self.assertEqual(result.returncode, 0, result.stderr)
                    modules.append(dst.read_bytes())
            self.assertEqual(len(set(modules)), 3)

    @unittest.skipUnless(UAM.is_file(), "build uam to check its source ID")
    def test_uam_source_id_matches_changes(self):
        entries = json.loads(Path(sb.UAM_CHANGES).read_bytes())["changes"]
        newest = entries[-1]
        self.assertEqual(sb.uam_source_id(str(UAM)), newest["id"])
        rules = newest.get("rules", newest.get("rule"))
        self.assertIsInstance(rules, list)
        self.assertIsNotNone(sb.UamChanges.rule(rules))
        batch_perf = next(entry for entry in entries if entry["id"] == "9e21c614a274679b")
        self.assertEqual(batch_perf["rules"], [])
        steps = sb.UamChanges(str(UAM), newest["id"]).steps(batch_perf["id"])
        self.assertIsNotNone(steps)
        early_return = "void main() { if (gl_FrontFacing) return; }"
        self.assertTrue(any(kind == "glsl" and pattern.search(early_return)
                            for step in steps for kind, pattern in step))


def reference_pack(entries, scratch):
    """Reference O2SHPK header, index and 8-byte-aligned entry payloads."""
    encoded = [(int(k, 16), struct.pack("<7Bx", sp.DK_STAGE[stage], 1, 0, 0, 0, 0, 0)
                + b"\x02\x03" + b"\0" * 6 + dksh) for k, stage, dksh in entries]
    start = 16 + 16 * len(encoded)
    index, data = bytearray(), bytearray()
    for key, blob in encoded:
        data += b"\0" * (-(start + len(data)) % 8)
        index += struct.pack("<QII", key, start + len(data), len(blob))
        data += blob
    return sp.MAGIC + struct.pack("<II", len(encoded), sp.PACK_SCRATCH_SET | scratch) + index + data


class ShaderPackTests(unittest.TestCase):
    def test_push_constant_bank_is_packed(self):
        cbufs = [{"binding": i + 1, "slot": slot} for i, slot in enumerate((18, 19, 24, 25))]
        cbufs.append({"binding": sp.MAX_BUF, "slot": 24})
        self.assertEqual(sp.buffers(cbufs), ([(1, 18), (3, 24)], 3))
        for stage in ("ps", "cs"):
            with self.subTest(stage=stage):
                dksh = module(stage)
                blob, _, _ = sp.entry({"stage": stage, "cbufs": cbufs}, dksh)
                self.assertEqual(blob[1], 2)
                self.assertEqual(blob[8:12], bytes((1, 18, 3, 24)))
                self.assertEqual(sp.entry_dksh(blob), dksh)

    def test_part_count_and_size_limits(self):
        with mock.patch.object(sp, "MAX_ENTRIES", 2):
            parts = sp.split_parts([b"a", b"b", b"c", b"d", b"e"], 1024)
            self.assertEqual([list(p) for p in parts], [[0, 1], [2, 3], [4]])
            self.assertEqual([list(p) for p in sp.split_parts([b"a" * 8, b"b" * 8], 48)],
                             [[0], [1]])
            with self.assertRaisesRegex(ValueError, "does not fit"):
                sp.split_parts([b"a" * 100], 64)
            with tempfile.TemporaryDirectory() as directory:
                with self.assertRaisesRegex(ValueError, "entry count"):
                    sp.write_part(str(Path(directory) / "bad.pack"), ["1"] * 3, [b"x"] * 3)

    @mock.patch.object(sp, "IN_MEMORY_BYTES", 0)
    def test_pack_and_fix_pack_match_reference_bytes_and_cleanup(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            dk, meta = root / "dk", root / "meta"
            dk.mkdir()
            meta.mkdir()
            out, fix = root / "shaders.pack", root / sp.FIX_NAME
            scratch = 0x2000

            def write_shader(number, payload):
                key = shader_key(number)
                stage = "cs" if number == 2 else "vs"
                dksh = module(stage, payload, 2 * scratch if stage == "cs" else scratch)
                (dk / (key + ".dksh")).write_bytes(dksh)
                (meta / (key + ".json")).write_text(json.dumps(
                    {"stage": stage, "cbufs": [{"binding": 2, "slot": 3}]}))
                return key, stage, dksh

            def pack(*options):
                with mock.patch.object(sys, "argv", ["o2n_shpack.py", *options,
                                                     str(out), f"{dk}:{meta}"]), \
                        contextlib.redirect_stdout(io.StringIO()):
                    sp.main()

            original = sorted(write_shader(i, b"one!!") for i in (4, 2, 3, 1))
            pack()
            expected = reference_pack(original, scratch)
            self.assertEqual(out.read_bytes(), expected)
            changed = write_shader(2, b"two!!")
            pack("--fix-pack")
            self.assertEqual(out.read_bytes(), expected)
            self.assertEqual(fix.read_bytes(), reference_pack([changed], 0))
            write_shader(2, b"one!!")
            pack("--fix-pack")
            self.assertFalse(fix.exists())
            self.assertEqual(out.read_bytes(), expected)
            write_shader(2, b"two!!")
            pack("--fix-pack")
            changed2 = write_shader(3, b"three")
            pack("--fix-pack")
            self.assertFalse(fix.exists())
            self.assertEqual(out.read_bytes(),
                             reference_pack([original[0], changed, changed2, original[3]], scratch))

            large = sorted(write_shader(i, b"x" * (310 << 10)) for i in (4, 2, 3, 1))
            pack("--part-mib", "1")
            part = Path(sp.part_name(str(out), 1))
            self.assertEqual(out.read_bytes(), reference_pack(large[:3], scratch))
            self.assertEqual(part.read_bytes(), reference_pack(large[3:], scratch))
            pack("--part-mib", "8")
            self.assertFalse(part.exists())
            self.assertEqual(out.read_bytes(), reference_pack(large, scratch))


if __name__ == "__main__":
    unittest.main()
