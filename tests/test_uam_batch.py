import os
from pathlib import Path
import shutil
import subprocess
import sys
from types import SimpleNamespace
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "shaders"))
import o2n_shbuild as sb

UAM = ROOT / "external" / "bin" / ("o2n-uam" + sb.EXE)

FAKE = """
import pathlib
import sys
import time

if sys.argv[1] != "--batch":
    assert sys.argv[1:4] == ["-s", "vert", "-o"]
    pathlib.Path(sys.argv[4]).write_bytes(pathlib.Path(sys.argv[5]).read_bytes())
    sys.exit(0)

print("O2N UAM BATCH 1", flush=True)
stream = sys.stdin.buffer
for header in stream:
    stage, cap, retries, flat, reuse, plen, size = header.split()
    assert stage == b"vert" and retries == flat == reuse == b"-1"
    path = pathlib.Path(stream.read(int(plen)).decode())
    data = stream.read(int(size))
    if data == b"hang":
        time.sleep(30)
    if data == b"bad":
        print("diagnostic", file=sys.stderr, flush=True)
        print("ERR 1 failed", flush=True)
        continue
    result = cap + b":" + data
    path.write_bytes(result)
    print("OK", len(result), flush=True)
"""


class UamBatchTests(unittest.TestCase):
    def setUp(self):
        self.tmp = ROOT / ("batch-test-" + os.urandom(8).hex())
        self.tmp.mkdir()
        self.addCleanup(shutil.rmtree, self.tmp)
        self.src = self.tmp / "input.glsl"
        self.dst = self.tmp / "output é.dksh"
        script = self.tmp / "fake.py"
        script.write_text(FAKE, encoding="utf-8")
        opts = SimpleNamespace(uam=str(script), tools={"uam": ""}, mem=1, timeout=5)
        self.compiler = sb.Compiler(opts)
        self.compiler.prefix = [sys.executable]
        self.compiler.batch_argv = [sys.executable, str(script), "--batch"]
        self.addCleanup(self.compiler.close)

    def run_job(self, data, cap=0):
        self.src.write_bytes(data)
        return self.compiler.run("vs", str(self.dst), str(self.src), cap)

    def test_reuse_and_error(self):
        self.assertEqual(self.run_job(b"a\x00\n", 32), (0, ""))
        self.assertEqual(self.dst.read_bytes(), b"32:a\x00\n")
        worker, = self.compiler.workers.values()
        proc = worker.proc
        self.assertEqual(self.run_job(b"bad"), (1, "diagnostic"))
        self.assertEqual(self.run_job(b"next"), (0, ""))
        self.assertEqual(self.dst.read_bytes(), b"-1:next")
        self.assertIs(worker.proc, proc)

    def test_single_shot_fallback(self):
        self.compiler.batch_argv = [sys.executable, "-c", "print('old uam')"]
        self.assertEqual(self.run_job(b"legacy"), (0, ""))
        self.assertEqual(self.dst.read_bytes(), b"legacy")
        self.assertFalse(self.compiler.batch_supported)

    def test_timeout_restarts_worker(self):
        self.compiler.opts.timeout = 0.5
        rc, err = self.run_job(b"hang")
        self.assertTrue(sb.crashed(rc))
        self.assertIn("timeout", err)
        self.compiler.opts.timeout = 5
        self.assertEqual(self.run_job(b"next"), (0, ""))

    @unittest.skipUnless(UAM.is_file(), "build o2n-uam to compare DKSH output")
    def test_real_uam_batch_matches_single_shot_across_options_and_error(self):
        shaders = ROOT / "src" / "runtime" / "shaders"
        vs = (shaders / "benchfat8_vsh.glsl").read_bytes()
        ps = (shaders / "selftest_fsh.glsl").read_bytes()
        cs = (shaders / "benchfetchbuf_csh.glsl").read_bytes()
        prefix = [str(UAM)]
        with sb.FramedWorker(prefix + ["--batch"], sb.UAM_READY, limit=10) as worker:
            src = self.src
            single, batch = self.tmp / "single.dksh", self.dst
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
                    path = str(batch).encode("utf-8")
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
