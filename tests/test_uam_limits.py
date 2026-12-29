import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


UAM = Path(__file__).resolve().parents[1] / "external" / "bin" / (
    "o2n-uam.exe" if os.name == "nt" else "o2n-uam"
)


@unittest.skipUnless(UAM.is_file(), "build o2n-uam to run compiler limit tests")
class UamLimits(unittest.TestCase):
    def compile_shader(self, stage, shader, *, fail=False):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "test.glsl"
            dst = Path(tmp) / "test.dksh"
            src.write_text(shader, encoding="ascii")
            result = subprocess.run(
                [str(UAM), "-s", stage, "-o", str(dst), str(src)],
                capture_output=True, text=True, timeout=60,
            )
            if fail:
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(dst.exists())
                return None, result.stderr
            self.assertEqual(result.returncode, 0, result.stderr)
            module = dst.read_bytes()
            self.assertTrue(module.startswith(b"DKSH"))
            return module, result.stderr

    def test_sparse_vertex_locations(self):
        shader = """#version 450
layout(location=0) in vec4 pos;
layout(location=%d) in vec4 offset;
void main() { gl_Position = pos + offset; }
"""
        modules = []
        for slot in (1, 16, 31):
            with self.subTest(slot=slot):
                module, _ = self.compile_shader("vert", shader % slot)
                modules.append(module)
        self.assertEqual(len(set(modules)), 3)
        self.compile_shader("vert", shader % 32, fail=True)

    def test_tgsi_merge_only_above_limit(self):
        # The indirect array and 110 plain temporaries straddle the TGSI limit.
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

        # Pin the DKSH output from upstream v0.1.8 on both sides of the limit.
        module, stderr = self.compile_shader("comp", shader % 65362)
        self.assertNotIn("before merge", stderr)
        self.assertEqual(
            hashlib.sha256(module).hexdigest(),
            "b3b884ec1fe0d34617dd3157d3ce67420ce0cf9db01b173df455c75197ff5c14",
        )

        module, stderr = self.compile_shader("comp", shader % 65363)
        self.assertIn("before merge: 65473, after merge: 65366", stderr)
        self.assertEqual(
            hashlib.sha256(module).hexdigest(),
            "a31225628b08181e0c3e2515b25e70dd4f84d0d26cfac4a64d11756a7ce34ec8",
        )

        _, stderr = self.compile_shader("comp", shader % 65536, fail=True)
        self.assertIn("before merge: 65646, after merge: 65539", stderr)
        self.assertIn("TGSI indexes at most 65472 and 32767", stderr)


if __name__ == "__main__":
    unittest.main()
