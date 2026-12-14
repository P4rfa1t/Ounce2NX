import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

UAM = Path(__file__).resolve().parents[1] / "external/bin/o2n-uam"


@unittest.skipUnless(UAM.is_file(), "build o2n-uam first")
class MaxwellTests(unittest.TestCase):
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

    def test_signed_constant_products(self):
        # ISCADD bits 49 and 48 negate the shifted input and addend.
        # Setting both means .PO (plus one), not two negations.
        with tempfile.TemporaryDirectory() as tmp:
            src, raw = Path(tmp) / "mul.glsl", Path(tmp) / "mul.bin"
            for factor in (-3, -5, -7, -9, 3, 5, 7, 9):
                with self.subTest(factor=factor):
                    src.write_text("#version 450\nlayout(location=0) flat in int x;\n"
                                   "layout(location=0) out int y;\n"
                                   f"void main() {{ y = x * ({factor}); }}\n")
                    subprocess.run([str(UAM), "-s", "frag", "-r", str(raw), str(src)],
                                   check=True, timeout=10)
                    words = struct.iter_unpack("<Q", raw.read_bytes())
                    ops = [op for i, (op,) in enumerate(words)
                           if i % 4 and op >> 50 == 0x5c18 >> 2]
                    if factor in (-5, -9):
                        self.assertFalse(ops)
                        continue
                    self.assertEqual(len(ops), 1)
                    op = ops[0]
                    signs = (op >> 48) & 3
                    self.assertNotEqual(signs, 3)
                    shift = (op >> 39) & 31
                    product = (-1 if signs & 2 else 1) << shift
                    self.assertEqual(product + (-1 if signs & 1 else 1), factor)
