"""Wave 2B translator scheduling, tuning, and desktop asset workflow."""

import os
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from test_bntx_trim import BIG, fixture, romfs
from test_shader_perf import engine, module, sb, shader_key


class Wave2B(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_metrics(self):
        path = self.root / "sample.dksh"
        ops = struct.pack("<4Q", 1 << 32, 0xc038000000070000, 0x5c10000000000000, 0x50b0000000070f00)
        data = bytearray(module("vs", bytes(80) + ops + ops, scratch=64))
        struct.pack_into("<2I", data, 36, 112, 32)
        path.write_bytes(data)
        self.assertEqual(sb.dksh_metrics(path), sb.Metrics(64, 64, 2, 1, 1, 8))
        path.write_bytes(data[:-1])
        with self.assertRaises(ValueError):
            sb.dksh_metrics(path)

    def test_guards_and_ties(self):
        base = sb.Metrics(0, 32, 100, 6, 4, 60)
        variants = {"baseline": base, "tie": base, "spill": base._replace(scratch=1, warps=64),
                    "licm": base._replace(warps=28, instructions=50)}
        self.assertEqual(sb.tune_winner(variants), "baseline")
        self.assertEqual(sb.tune_winner({"baseline": base._replace(scratch=128),
                                         "both": base._replace(warps=28, instructions=101)}), "baseline")
        variants["c1-fold"] = base._replace(instructions=90)
        variants["better"] = variants["c1-fold"]._replace(waits=1)
        self.assertEqual(sb.tune_winner(variants), "better")

    def test_links_and_cache(self):
        vs, ps, ps2, missing = (shader_key(i) for i in range(4))
        rows = {vs: ("vs", "v", 0, 0, 80), ps: ("ps", "a", 0, 0, 80), ps2: ("ps", "b", 0, 0, 80)}
        opts = SimpleNamespace(extract=self.root, rows=rows, j=1)
        (self.root / "parts").mkdir()
        for name, stage, index in (("v", 1, None), ("a", 5, 0), ("b", 5, 31)):
            data = bytearray(80)
            struct.pack_into("<I", data, 0, stage << 10)
            if index is not None:
                data[0x18 + index] = 1
            (self.root / "parts" / name).write_bytes(data)
        table = self.root / "programs.tsv"
        self.assertEqual(sb.linked_outputs(opts, rows), {})
        links = f"vs\ths\tds\tgs\tps\n{vs}\t-\t-\t-\t{ps}\n{vs}\t-\t-\t-\t{ps2}\n"
        table.write_text(links)
        opts.vs_masks = sb.linked_outputs(opts, rows)
        self.assertEqual(opts.vs_masks, {vs: 0x80000001})
        with patch.object(sb, "base_translator_identity", return_value={"xlate": "original"}):
            stamp = sb.translator_identity(opts)
            opts.j = 8
            self.assertEqual(sb.translator_identity(opts), stamp)
            opts.vs_masks = {}
            self.assertNotEqual(sb.translator_identity(opts), stamp)
        for suffix in (f"-\t-\t{missing}\t{ps}", f"{missing}\t{missing}\t-\t{ps}",
                       f"-\t-\t-\t{missing}", "-\t-\t-\t-", f"-\t-\t-\t{ps2}\txfb"):
            table.write_text(f"{links}{vs}\t{suffix}\n")
            self.assertEqual(sb.linked_outputs(opts, rows), {})

    def test_pool_lifetime(self):
        with sb.BuildPool(2) as pool:
            w = pool.translators_for(["x"], 1)[0]
            self.assertIs(w, pool.translators_for(["x"], 2)[0])
            self.assertIsNot(w, pool.translators_for(["x", "--licm"], 1)[0])
            pool.uam[1] = compiler = Mock()
        compiler.close.assert_called_once()

    def test_hot_list_and_winning_bindings(self):
        opts = SimpleNamespace(work=self.root, hot_list=self.root / "hot", host_answers={},
                               c1_fold=False, licm=False, packed_fp16=False, merge_u16_triples=False,
                               relax_frag_precise=False)
        opts.hot_list.write_text("a 12\n")
        (self.root / "dksh").mkdir()
        (self.root / "dksh/a.dksh").write_bytes(module("cs", struct.pack("<4Q", 0, 1, 2, 3)))
        jobs = [dict(key=k, stage="cs", c1="x") for k in ("a", "b")]
        calls = []

        def variant(_, subset, *args, tuning, scores):
            self.assertEqual([j["key"] for j in subset], ["a"])
            calls.append(tuning)
            scores["a"][tuning] = scores["a"]["baseline"]._replace(instructions=1 if tuning == "licm" else 2)
            for sub, name in (("glsl", "a.json"), ("dksh", "a.dksh")):
                path = self.root / ("tune-" + tuning) / sub / name
                path.parent.mkdir(parents=True)
                path.write_text(tuning)

        with patch.object(sb, "second_version", variant), patch.object(sb, "read_json", return_value={
                "ubo_table_candidate": True}):
            self.assertEqual(sb.tune_shaders(opts, jobs, {"a": (0,)}, {}, set()), {"a": "licm"})
        self.assertEqual(calls, ["no-conditional-hoist", "compute-cbuf-opt", "c1-fold", "licm",
                                 "packed-fp16", "merge-u16-triples"])
        for name in ("a.json", "a.dksh"):
            self.assertEqual((self.root / "tuned" / name).read_text(), "licm")

    def test_audit(self):
        for name in ("A.bntx", "B.BNTX.ZST", "C.bfres.zst", "D.ucas", "audio.bfsar",
                     "UI.bntx", "Font.bntx", "Bustup.bntx", "LUT.bntx", "unrelated.mp4"):
            with (self.root / name).open("wb") as f:
                f.truncate(engine.MIB)
        (self.root / "tiny.bntx").write_bytes(b"tiny")
        before = sorted(self.root.iterdir())
        with patch.object(engine, "asset_root", return_value=self.root), patch.object(engine, "emit"):
            result = engine.COMMANDS["audit-assets"](["game"])
        self.assertEqual(sorted(self.root.iterdir()), before)
        self.assertEqual(result, dict(candidate_count=3, candidate_mib=2, protected_count=4))

    def test_verified_overlay_and_failed_rerun(self):
        root = self.root / "romfs"
        root.mkdir()
        raw = fixture(b"Ounc", (BIG,))
        (root / "scene.bntx").write_bytes(raw)
        for name in ("UI", "Font", "Bustup", "LUT"):
            (root / (name + ".bntx")).write_bytes(b"excluded")
        work = str(self.root / "work")
        with patch.object(engine, "asset_root", return_value=str(root)), patch.object(engine, "emit"), \
                patch.object(engine, "job_dir", return_value=work):
            args = ["game", "--max-size", "256"]
            result = engine.COMMANDS["slim-assets"](args)
            self.assertEqual(result["count"], 1)
            self.assertGreater(result["saved_mib"], 0)
            self.assertEqual((root / "scene.bntx").read_bytes(), raw)
            (root / "bad.bntx").write_bytes(b"bad")
            with self.assertRaises(engine.Failure):
                engine.cmd_slim_assets(args)
            self.assertEqual(engine.asset_override("game", root), result["override"])
            self.assertIsNone(engine.asset_override("game", self.root))
            original = romfs.packed_image

            def push(card, command, work_dir):
                self.assertEqual(command, ["profile", "--pack-romfs"])
                with romfs.packed_image(root, self.root / "image") as manifest:
                    return manifest.id

            sd = SimpleNamespace(cmd_push_romfs=push, o2n_romfs_pack=romfs)
            stamp = [str(root), os.path.basename(result["override"])]
            self.assertTrue(engine.push_asset_image(sd, None, "profile", "game", [], stamp))
            self.assertIs(romfs.packed_image, original)
            (root / "scene.bntx").write_bytes(b"new dump")
            with self.assertRaises(engine.Failure):
                engine.push_asset_image(sd, None, "profile", "game", [], stamp)

    def test_movie_options_and_size_validation(self):
        for fps, expected in (("original", "30"), ("60", "30"), ("30", "30"), ("", "30"), ("24", "24")):
            self.assertEqual(engine.movie_options({"movie_size": "960x540", "movie_fps": fps}),
                             {"size": "960x540", "fps": expected})
        with self.assertRaises(engine.Failure):
            engine.cmd_slim_assets(["game", "--max-size", "2048"])
