"""Round-trip the split image and delta formats."""

import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/host"))
import o2n_romfs_pack as pack


class Images(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.src = self.root / "src"
        self.src.mkdir()
        (self.src / "cold").write_bytes(os.urandom(16384))
        (self.src / "hot asset").write_bytes(b"abc" * 5000)
        (self.src / "second").write_bytes(b"2")
        self.log = self.root / "log"
        self.log.write_text("romfs: first read of /hot asset: 0x3 bytes\nsecond\nsecond\n")

    def build(self, name, **opts):
        out = self.root / name
        with pack.packed_image(self.src, out, chunk_size=1555, progress=None, **opts) as m:
            self.assertEqual(m, pack.parse_manifest(m.encode()))
        return pack.ImageReader(out / pack.MANIFEST)

    def test_order_cache(self):
        normal = self.build("base")
        hot = self.build("base", layout_log=self.log)
        self.assertNotEqual(normal.manifest.id, hot.manifest.id)
        self.assertEqual(hot.files()[b"hot asset"][0], pack.PARTITION)
        self.assertLess(hot.files()[b"second"][0], hot.files()[b"cold"][0])
        for name, span in hot.files().items():
            self.assertEqual(hot.read(*span), (self.src / name.decode()).read_bytes())

    def test_blocks_raw_compressed_partial_and_table_damage(self):
        try:
            pack._lz4()
        except ValueError as e:
            self.skipTest(str(e))
        plain = self.build("plain")
        v2 = self.build("packed", compress="lz4", block_size=4096)
        records = list(pack.RECORD_V2.iter_unpack(v2.table))
        self.assertTrue(any(n == raw for _, n, raw in records))
        self.assertTrue(any(n < raw for _, n, raw in records))
        self.assertLess(records[-1][2], 4096)
        self.assertEqual(v2.read(0, v2.manifest.total_size), plain.read(0, plain.manifest.total_size))
        self.assertEqual(v2.read(4093, 6149), plain.read(4093, 6149))
        with self.assertRaises(ValueError):
            v2.read(v2.manifest.total_size, 1)
        with v2.paths[-1].open("r+b") as f:
            f.seek(-4, 2)
            f.write(bytes(4))
        with self.assertRaises(ValueError):
            pack.ImageReader(self.root / "packed" / pack.MANIFEST)
        with self.assertRaises(ValueError):
            self.build("bad", compress="lz4", block_size=5000)

    def test_overlay_only_changed_and_added(self):
        base = self.build("base")
        changes = self.root / "changes"
        (changes / "dir").mkdir(parents=True)
        (changes / "dir/new").write_bytes(b"new")
        (changes / "second").write_bytes(b"3")
        (changes / "cold").write_bytes((self.src / "cold").read_bytes())
        out = self.root / "delta"
        pack.main(["pack-overlay", "--base-manifest", str(self.root / "base/manifest.ini"),
                   "--override", str(changes), "--out", str(out)])
        reader = pack.ImageReader(out / "romfs.overlay.o2n-img/manifest.ini")
        self.assertEqual(set(reader.files()), {b"second", b"dir/new"})
        self.assertEqual(reader.read(*reader.files()[b"second"]), b"3")
        self.assertIn(base.manifest.id, (out / "overlay-manifest.ini").read_text())
