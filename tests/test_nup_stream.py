"""Synthetic virtual files, worker reads, extraction checkpoints and NCA3."""

import hashlib
import json
from pathlib import Path
import pickle
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from test_nup import ASSET, asset_extent, make_nup, SWITCH_2_PROGRAM, nup
import o2n_romfs_pack as pack

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/shaders"))
import o2n_shextract as shaders


class Stream(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.src = self.root / "sample.nup"
        make_nup(self.src, [(nup.BASE, 0, SWITCH_2_PROGRAM, ("exefs", "romfs"))])

    def make_lz4b(self, extent):
        make_nup(self.src, [(nup.BASE, 0, SWITCH_2_PROGRAM, ("romfs",))],
                 asset=ASSET, encoded={b"asset.bin": (2, 0, extent)})

    def test_lz4b_ranges(self):
        self.make_lz4b(asset_extent())
        for decoder in (None, nup.lz4_block) if nup.lz4_block else (None,):
            with self.subTest(decoder=decoder), patch.object(nup, "lz4_block", decoder), \
                    nup.StreamingNupReader(self.src) as reader:
                self.assertEqual(reader.read("asset.bin"), ASSET)
                for start, size in ((0, 0), (7, 8), (31, 2), (32, 32), (30, 37),
                                    (63, 20), (68, 1), (80, 9), (0, 100)):
                    self.assertEqual(reader.read("asset.bin", start, size), ASSET[start:start + size])
                self.assertEqual(reader.read("asset.bin", 60), ASSET[60:])

    def test_lz4b_damage(self):
        valid = asset_extent()
        # The offset table occupies [16, 48). The first match offset is at 51.
        cases = {"header": valid[:15], "table": valid[:47],
                 "truncated block": valid[:24] + struct.pack("<Q", 52) + valid[32:]}
        for label, pos, value in (("magic", 0, 0), ("shift", 4, 0), ("large shift", 4, 25),
                                  ("count", 8, 4), ("flags", 12, 1), ("first", 16, 47),
                                  ("last", 40, 0), ("empty", 24, 48), ("outside", 24, 255),
                                  ("oversize", 24, 81), ("zero offset", 51, 0),
                                  ("short output", 53, 5), ("sha", -1, 0)):
            data = bytearray(valid)
            data[pos] = value
            cases[label] = data
        for label, data in cases.items():
            self.make_lz4b(data)
            for decoder in (None, nup.lz4_block) if nup.lz4_block else (None,):
                with self.subTest(case=label, decoder=decoder), patch.object(nup, "lz4_block", decoder), \
                        nup.StreamingNupReader(self.src) as reader:
                    if label == "zero offset":
                        # An invalid first block must not affect a seek into the second.
                        self.assertEqual(reader.read("asset.bin", 32), ASSET[32:])
                    with self.assertRaises(nup.Error) as err:
                        reader.read("asset.bin")
                    self.assertEqual(err.exception.code, "bad_nup")
                    if label == "sha":
                        self.assertIn("SHA-256", str(err.exception))

    def test_lz4_extended_lengths(self):
        literals = bytes(range(256)) + bytes(15)
        src = b"\xff\xff\x01" + literals + b"\x01\0\xff\xff\x01\x50final"
        expected = literals + bytes(530) + b"final"
        self.assertEqual(nup._lz4_decompress_block(src, len(expected)), expected)
        self.assertEqual(nup._lz4_decompress_block(b"\x30abc", 3), b"abc")
        for data, size in ((b"", 1), (b"\xf0\xff", 1), (b"\x30ab", 3), (b"\x10a\1", 5),
                           (b"\x10a\2\0\x00", 5), (b"\x1fa\1\0\xff", 8), (b"\x10a\1\0", 5),
                           (b"\x30abc", 2), (src, len(expected) - 6)):
            with self.subTest(size=size), self.assertRaises(nup.Error) as err:
                nup._lz4_decompress_block(data, size)
            self.assertEqual(err.exception.code, "bad_nup")

    def test_read_shader_and_pack(self):
        with nup.StreamingNupReader(self.src) as reader:
            self.assertEqual(list(reader.iter_files()), [("asset.bin", 4)])
            self.assertEqual(reader.read("/asset.bin", 1, 2), b"at")
            self.assertEqual(reader.read("asset.bin", 3, 20), b"a")
            self.assertEqual(reader.read("asset.bin", 100), b"")
            with self.assertRaises(ValueError):
                reader.read("asset.bin", -1)
        path = shaders._VirtualPath("asset.bin", self.src, None)
        with shaders._source(pickle.loads(pickle.dumps(path))) as f:
            self.assertEqual(f.read(2), b"da")
            self.assertEqual(f.find(b"at"), 1)
            f.seek(1)
            self.assertEqual(f.read(), b"ata")
        shaders._reader(*path.source).close()
        shaders._reader.cache_clear()
        out = self.root / "image"
        for expected in (b"data", b"updated"):
            options = []
            if expected != b"data":
                override = self.root / "override"
                override.mkdir()
                (override / "asset.bin").write_bytes(expected)
                options = ["--override", str(override)]
            pack.main(["--nup", str(self.src), str(out), *options])
            image = pack.ImageReader(out / "manifest.ini")
            self.assertEqual(image.read(*image.files()[b"asset.bin"]), expected)

    def test_shader_cli_without_extraction(self):
        make_nup(self.src, [(nup.BASE, 0, SWITCH_2_PROGRAM, ("romfs",))])
        out = self.root / "shaders"
        result = subprocess.run([sys.executable, "-I", "-B", shaders.__file__, "-j", "1",
                                 "--nup", str(self.src), str(out)], capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("shaders: 0", (out / "summary.txt").read_text())
        self.assertFalse((self.root / "romfs").exists())

    def test_default_rechecks_same_size_once(self):
        out = self.root / "dump"
        with nup.Nup(self.src) as archive:
            nup.extract(archive, out)
            asset = out / "base/romfs/asset.bin"
            asset.write_bytes(b"xxxx")
            blocks = archive.blocks

            def interrupt(i):
                if archive.files[i][0] == b"asset.bin":
                    raise InterruptedError()
                return blocks(i)

            with patch.object(archive, "blocks", interrupt), self.assertRaises(InterruptedError):
                nup.extract(archive, out)
            self.assertNotIn("base/romfs", nup.load_marker(out)["done"])
            self.assertEqual(nup.extract(archive, out)["written"], 1)
            self.assertEqual(asset.read_bytes(), b"data")
            for resume in (False, True):
                with patch.object(nup, "open", wraps=open, create=True) as opened:
                    self.assertEqual(nup.extract(archive, out, resume=resume)["written"], 0)
                reads = [a for a, _ in opened.call_args_list if Path(a[0]) == asset]
                self.assertEqual(len(reads), 1)

    def test_interrupted_and_same_size_damage(self):
        out = self.root / "dump"
        with nup.Nup(self.src) as archive:
            blocks = archive.blocks

            def interrupt(i):
                if archive.files[i][0] == b"asset.bin":
                    raise InterruptedError()
                return blocks(i)

            with patch.object(archive, "blocks", interrupt), self.assertRaises(InterruptedError):
                nup.extract(archive, out, jobs=1, resume=True)
            self.assertEqual(len(json.loads((out / nup.RESUME).read_bytes())["completed"]), 2)
            self.assertEqual(nup.extract(archive, out, jobs=3, resume=True)["written"], 1)
            asset = out / "base/romfs/asset.bin"
            asset.write_bytes(b"xxxx")
            self.assertEqual(nup.extract(archive, out, jobs=3, resume=True)["written"], 1)
            self.assertEqual(asset.read_bytes(), b"data")
            self.assertEqual(nup.extract(archive, out, jobs=3, resume=True)["written"], 0)

    @unittest.skipUnless(nup.zstd, "requires zstd")
    def test_compressed_ranges_and_hash(self):
        raw = b"repeated" * 100
        data = nup.zstd.compress(raw)
        with nup.Nup(self.src) as archive, patch.object(nup, "CHUNK", 17):
            with patch.object(archive, "mm", data):
                archive.files = [(b"entry", len(raw), hashlib.sha256(raw).digest(), 0, len(data), 1)]
                self.assertEqual(b"".join(archive.blocks(0, 51, 400)), raw[51:451])
                self.assertEqual(archive.read(0), raw)
                archive.files[0] = (b"entry", len(raw), bytes(32), 0, len(data), 1)
                with self.assertRaises(nup.Error):
                    archive.read(0)

    def test_encrypted_nca(self):
        try:
            from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
        except ImportError:
            self.skipTest("requires cryptography")
        folder = self.root / "data"
        folder.mkdir()
        for i in range(3):
            (folder / str(i)).write_bytes(bytes([i]) * 513)
        out = self.root / "plain"
        with pack.packed_image(folder, out, progress=None) as m:
            raw = (out / next(m.chunks())[0]).read_bytes()
        raw += bytes(-len(raw) % 512)
        h = bytearray(3072)
        h[512:516] = b"NCA3"
        struct.pack_into("<II", h, 0x240, 6, 6 + len(raw) // 512)
        h[0x404] = 3
        aes = algorithms.AES(bytes(range(16)))
        h[0x320:0x330] = Cipher(aes, modes.ECB()).encryptor().update(bytes(range(16)))
        data = Cipher(aes, modes.CTR((3072 // 16).to_bytes(16, "big"))).encryptor().update(raw)
        key = bytes(range(32))
        encrypted = b"".join(Cipher(algorithms.AES(key), modes.XTS(i.to_bytes(16, "big")))
                             .encryptor().update(h[i * 512:i * 512 + 512]) for i in range(6))
        path, keys = self.root / "data.nca", self.root / "synthetic"
        keys.write_text(f"header_key = {key.hex()}\nkey_area_key_application_00 = {key[:16].hex()}")
        path.write_bytes(encrypted + data)
        with nup.StreamingNupReader(path, keys) as reader:
            self.assertEqual(reader.read("2", 9, 27), bytes([2]) * 27)
            dest = self.root / "dest"
            self.assertEqual(nup.extract(reader.archive, dest, jobs=3, resume=True)["written"], 3)
            self.assertEqual((dest / "base/romfs/1").read_bytes(), bytes([1]) * 513)
