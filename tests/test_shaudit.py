"""Synthetic library and compiler fixtures for the offline scanner."""
import gzip
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/shaders"))
import o2n_shaudit as audit

A, B, C = (c * 16 for c in "abc")


def module(gpr=65, kind=1, pos=0, neg=0):
    data = bytearray(768)
    struct.pack_into("<6I", data, 0, audit.pack.DKSH_MAGIC, 24, 256, 512, 24, 1)
    entry = 0 if kind == 5 else 48
    struct.pack_into("<6I", data, 24, kind, entry, gpr, 384, 128, (pos + neg) * 32)
    if kind == 5:
        struct.pack_into("<3I", data, 60, 1024, pos, neg)
    else:
        struct.pack_into("<2I", data, 256 + entry + 4, pos | (3 << 24), neg)
    return data


class AuditTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def test_graphics_header_and_ladder(self):
        data = audit.dksh(module(129, pos=16, neg=32))
        self.assertEqual(data["num_gprs"], 129)
        self.assertEqual(data["lmem"], 48)
        self.assertEqual(data["instructions"], 24)
        self.assertEqual(data["warps"], 12)
        self.assertEqual(audit.ladder(129), [128, 96, 80, 72, 64, 56, 48, 40, 32])
        self.assertEqual(audit.warps(32), 64)
        for bad in (b"", bytes(768), module()[:-1]):
            with self.assertRaises(ValueError):
                audit.dksh(bad)

    def test_compute_header(self):
        info = audit.dksh(module(kind=5, pos=16, neg=32))
        self.assertEqual(info["stage"], "CS")
        self.assertEqual(info["instructions"], 36)
        self.assertEqual(info["shared_mem_size"], 1024)
        self.assertEqual(info["local_neg_mem_size"], 32)

    def test_fix_pack_takes_priority(self):
        base = self.root / "shaders.pack"
        fix = self.root / "shaders.fix.pack"
        audit.pack.write_part(str(base), [A], [bytes(8) + module(96)])
        audit.pack.write_part(str(fix), [A], [bytes(8) + module(64)],
                              mode=audit.pack.DEFLATE)
        original, live = audit.modules(mock.Mock(pack=[fix, base], dksh_dir=None))
        self.assertEqual(original[A]["num_gprs"], 96)
        self.assertEqual(live[A]["num_gprs"], 64)

    def test_features(self):
        row = audit.features("""
            layout(binding=0) uniform sampler2DShadow shadowMap;
            shared uint hits;
            // texture(fake, p)
            for (uint i=0; i<32u; ++i) {
                atomicAdd(hits, subgroupAdd(i));
                imageAtomicAdd(dst, p, i);
                imageStore(dst, p, imageLoad(src, p));
                float f = sin(x) + pow(x, 2) + texture(shadowMap, uv) + texelFetch(t, p, 0);
            }""", "CS")
        self.assertEqual([row[k] for k in ("loops", "max_bound", "tex", "atomic", "subgroup",
                                           "shared", "image_load", "image_store", "sfu")],
                         [1, 32, 2, 2, 1, 1, 1, 1, 2])
        self.assertTrue({"shadow_pcf", "clustered_cull"} <= set(row["tags"]))
        self.assertIn("depth_only", audit.features("void main(){discard;}", "PS")["tags"])

    def test_fingerprint(self):
        text = "layout(binding=4) uniform sampler2D t; if (x>2) texture(t, uv);"
        first = audit.features(text, "PS")
        second = audit.features(text.replace("x>2", "y>31"), "PS")
        self.assertEqual(first["fingerprint"], second["fingerprint"])
        for other in (audit.features(text, "VS"), audit.features(text.replace("4", "3"), "PS")):
            self.assertNotEqual(first["fingerprint"], other["fingerprint"])

    def test_logs(self):
        log = self.root / "run.log"
        log.write_text(f"""I frame pacing: 800x600 colour #1: 4.00 ms a frame (10%)
I frame pacing: vertex shaders drawn with most: {A} 25%
I frame pacing: pixel shaders drawn with most: {B} 50% {C} 50%
I frame pacing: compute shader {C} on queue 2: 1.50 ms a frame
I frame pacing: compute shader {C} on queue 2: 0.50 ms a frame
I game.ini: shader {B} is loaded as {A} (option fast)
{B} 0 10 2
""")
        times, loaded, swaps = audit.logs([log])
        self.assertEqual(times[A][0]["ms"], 1)
        self.assertEqual(times[B][0]["ms"], 2)
        self.assertEqual([(x["stage"], x["ms"]) for x in times[C]], [("PS", 2), ("CS", 1)])
        self.assertEqual(loaded, {B})
        self.assertEqual(swaps[B], A)

    def test_cli_coverage(self):
        d = self.root
        (d / "profile.ini").write_text("option = fast on Fast\n")
        (d / "patches").mkdir()
        (d / "patches/01-fast.ini").write_text(f"shader_swap = @fast {A} {C}\n")
        (d / "maxregs.txt").write_text(f"{C} 48 # example\n")
        for key, gpr in ((A, 72), (B, 80), (C, 48)):
            (d / (key + ".dksh")).write_bytes(module(gpr))
        for key in (A, B):
            (d / (key + ".glsl.gz")).write_bytes(gzip.compress(f"float x{key}=0.;".encode()))
        md, js = d / "audit.md", d / "audit.json"
        subprocess.run([sys.executable, "-I", "-B", audit.__file__, "scan", "--glsl-dir", d,
                        "--dksh-dir", d, "--profile", d, "--out-md", md, "--out-json", js],
                       check=True)
        result = json.loads(js.read_bytes())
        family, = result["families"]
        self.assertEqual(family["variants"], 2)
        self.assertEqual(family["coverage"]["fast"], dict(covered=1, uncovered=1,
                                                         missing=[B], same_structure=[B]))
        row = next(r for r in result["shaders"] if r["hash"] == A)
        self.assertEqual(row["original"]["num_gprs"], 72)
        self.assertEqual(row["active"]["num_gprs"], 48)
        self.assertEqual(row["cap"], 48)
        for tier in range(3):
            self.assertIn(f"Tier {tier}", md.read_text(encoding="utf8"))

    def test_resolution_change_across_windows(self):
        log = self.root / "windows.log"
        log.write_text("".join(
            f"I frame pacing: GPU time by render-target set\n"
            f"I frame pacing: {size} colour #1: {ms} ms a frame\n"
            f"I frame pacing: pixel shaders drawn with most: {A} 100%\n"
            for size, ms in (("800x600", 4), ("640x480", 2))))
        times, _, _ = audit.logs([log])
        self.assertEqual(sum(t["ms"] for t in times[A]), 3)

    def test_cap_trials(self):
        def compiler(argv, env, **kwargs):
            cap = int(env.get("O2N_UAM_MAXREG", 65))
            Path(argv[4]).write_bytes(module(cap, pos=16 if cap < 48 else 0))
            return subprocess.CompletedProcess(argv, 0)

        path = self.root / "test.glsl"
        path.write_bytes(b"void main(){}")
        args = mock.Mock(uam="uam", max_inst_growth=1.08)
        with mock.patch.object(subprocess, "run", side_effect=compiler):
            _, before, best, _ = audit.trial((A, path, "PS", None, None, args))
        self.assertEqual(best[0], 48)
        self.assertFalse(audit.win(before, dict(best[1], instructions=26), 1.08))
        self.assertFalse(audit.win(before, before, 1.08))
        self.assertFalse(audit.win(before, dict(best[1], lmem=16), 1.08))


if __name__ == "__main__":
    unittest.main()
