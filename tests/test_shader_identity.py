"""Recovery must not guess between two programs or lose embedded constants."""
import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "tools/host"), str(ROOT / "scripts")]
import o2n_shader_identity as identity
import sdftp


class ShaderIdentity(unittest.TestCase):
    def test_unique_controls_and_transfer(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "parts").mkdir()
            data = bytearray()
            rows = ["key\tpart\toffset\tcontrol\tcode"]
            for i, group in enumerate((1, 1, 2, 3)):
                ctl = bytearray(88)
                ctl[16] = group
                struct.pack_into("<I", ctl, 48, len(ctl))
                struct.pack_into("<II", ctl, 64, 32 if group == 2 else 64, 64)
                code = bytes([i]) * 64
                key = hashlib.sha256(ctl[:48] + bytes(4) + ctl[52:72] + code).hexdigest()[:16]
                rows.append(f"{key}\t1.bin\t{len(data)}\t88\t64")
                data += ctl + code
            (root / "parts/1.bin").write_bytes(data)
            (root / "shaders.tsv").write_text("\n".join(rows), encoding="utf-8")
            table = identity.build(root)
            self.assertEqual(table[40:], hashlib.sha256(ctl).digest() + struct.pack("<Q", int(key, 16)))
            file = root / sdftp.IDENTITY_NAME
            file.write_bytes(table)
            pack = root / "shaders.pack"
            pack.write_bytes(sdftp.PACK_MAGIC + struct.pack("<IIQII", 1, 0, int(key, 16), 32, 4) + b"test")
            storage = root / "card"
            storage.mkdir()
            card = sdftp.o2n_card.LocalCard(str(storage))
            prof = {"folder": "sample", "shader_pack": str(pack)}
            sdftp.push_pack(card, prof)
            dest = sdftp.ROOT + "/games/sample/shaders.id"
            self.assertEqual(card.read(dest), table)
            file.unlink()
            sdftp.push_pack(card, prof)
            self.assertFalse(card.exists(dest))
