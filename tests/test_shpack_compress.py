import importlib.util
import json
import sys
import zlib
from unittest import mock
from pathlib import Path
import struct
import tempfile
import unittest


path = Path(__file__).resolve().parents[1] / 'tools/host/o2n_shpack_compress.py'
spec = importlib.util.spec_from_file_location('shpack_compress', path)
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)
import o2n_shpack as io
import o2n_shpack_z as compat


@unittest.skipUnless(importlib.util.find_spec('lz4'), 'optional python-lz4')
class ShaderCompression(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.source = Path(folder.name) / 'source'
        self.output = Path(folder.name) / 'out'
        self.original = (pack.HEADER.pack(b'O2NSHPK1', 3, 0x80004000) +
                         b''.join(pack.INDEX.pack(i, 64 + i * 64, 64) for i in range(3)) +
                         bytes(128) + bytes(range(64)))
        self.source.write_bytes(self.original)

    def test_shared_blocks_and_metadata(self):
        self.assertEqual(pack.compress(self.source, self.output), (3, 2))
        with self.output.open('rb') as stream:
            scratch, rows = pack.entries(stream, b'O2NSHPK2')
            self.assertEqual(scratch, 0x80004000)
            self.assertEqual(rows[0][1:], rows[1][1:])
            self.assertNotEqual(rows[1][1], rows[2][1])
        self.assertEqual(self.original, self.source.read_bytes())
        with self.assertRaises(FileExistsError):
            pack.compress(self.source, self.output)

    def test_reject_invalid_index(self):
        for field, value in [(24, 8), (24, 65), (28, 0), (28, 0xffffffff), (32, 0)]:
            data = bytearray(self.original)
            struct.pack_into('<I', data, field, value)
            self.source.write_bytes(data)
            with self.assertRaises(ValueError):
                pack.compress(self.source, self.output)
            self.assertFalse(self.output.exists())


def module(payload, scratch=0, constants=0):
    return (struct.pack("<6I", io.DKSH_MAGIC, 24, 48, len(payload), 24, 1)
            + struct.pack("<6I", 5, 0, 8, 0, constants, scratch) + payload)


class UnifiedPack(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.keys = ["%016x" % k for k in range(1, 5)]
        self.code = struct.pack("<8Q", *range(10, 18)) + b"tail!"
        self.meta = {"stage": "cs", "tiled_upload": True, "push_buffers": [3, 5],
                     "cbufs": [{"binding": i, "slot": bank} for i, bank in enumerate((3, 4, 24))],
                     "textures": [{"binding": 0, "handle": 0x168 // 4, "cbuf_slot": 2}],
                     "sbufs": [{"binding": 1, "cb_slot": 255, "cb_offset": 4}]}
        self.blob = io.entry(self.meta, module(self.code, constants=4))[0]
        self.graphics = io.entry({"stage": "vs"}, module(self.code * 3, scratch=0x4000))[0]
        self.blobs = [self.blob, self.blob, self.graphics, self.graphics]
        self.raw = self.root / "raw.pack"
        self.deflate = self.root / "z.pack"
        io.write_part(self.raw, self.keys, self.blobs)
        io.write_part(self.deflate, self.keys, self.blobs, mode=io.DEFLATE)

    def test_deflate_layout_and_schedule_order(self):
        with io.PackFile(self.deflate) as f:
            self.assertEqual(f.mode, io.DEFLATE)
            self.assertEqual(f.word, io.PACK_SCRATCH_SET | 0x4000)
            self.assertEqual(f.read(f.index[0]), self.blob)
            self.assertEqual(io.unpack_entry(f.stored(f.index[0]) + b"\0", len(self.blob)), self.blob)
            at = io.module_at(self.blob) + 48
            expected = struct.pack("<8Q", 10, 14, 11, 12, 13, 15, 16, 17) + b"tail!"
            self.assertEqual(zlib.decompress(f.stored(f.index[0]), -15), self.blob[:at] + expected)
        raw = self.deflate.read_bytes()
        self.assertEqual(io.INDEX.unpack_from(raw, 16 + 16 * len(self.keys)),
                         (io.END_KEY, len(raw), 0))
        self.assertEqual(self.blob[5:8], bytes([io.PACK_TILED_UPLOAD, 1, 0x35]))
        self.assertIn(bytes([1, 0x84]), self.blob[8:io.module_at(self.blob)])

    def test_unified_inspection_and_repacking(self):
        paths = [self.raw, self.deflate]
        if importlib.util.find_spec("lz4"):
            legacy = self.root / "legacy.pack"
            self.assertEqual(pack.compress(self.raw, legacy), (4, 2))
            with io.PackFile(legacy) as f:
                self.assertEqual(f.mode, io.LZ4)
                self.assertEqual(f.index[0][1:], f.index[1][1:])
                with mock.patch.dict(sys.modules, {"lz4": None}):
                    self.assertEqual(f.read(f.index[0]), self.blob)
            paths.append(legacy)
            repacked = self.root / "from-deflate.pack"
            self.assertEqual(pack.compress(self.deflate, repacked), (4, 2))
            paths.append(repacked)
        expected = dict(zip(self.keys, self.blobs))
        for path in paths:
            with self.subTest(path=path.name):
                self.assertEqual(io.read_pack(path)[0], expected)
                self.assertEqual(io.read_pack(path, wanted={self.keys[2]})[0],
                                 {self.keys[2]: self.graphics})
                self.assertEqual(io.fix_plan(path, self.keys, self.blobs), [])
                self.assertEqual(io.entries_with_constants(path),
                                 dict(zip(self.keys, [True, True, False, False])))
                self.assertEqual(list(io.pack_entries(path)),
                                 [(key, "cs", [(1, 0x84)]) for key in self.keys[:2]])
                out = self.root / "repacked.pack"
                before, files = compat.compress([path], out, part_bytes=160)
                self.assertEqual(before, path.stat().st_size)
                self.assertGreater(len(files), 1)
                self.assertEqual(io.read_pack(out)[0], expected)
                _, files = io.compress([path], out)
                self.assertEqual(len(files), 1)
                self.assertFalse(Path(io.part_name(out, 1)).exists())
                self.assertEqual(io.read_pack(out)[0], expected)

    def test_build_base_fix_and_swap_across_formats(self):
        sources = [self.raw, self.deflate]
        if importlib.util.find_spec("lz4"):
            legacy = self.root / "legacy.pack"
            pack.compress(self.raw, legacy)
            sources.append(legacy)
        dk = self.root / "inputs"
        dk.mkdir()
        changed = module(self.code + b"!", constants=4)
        key = self.keys[0]
        (dk / (key + ".dksh")).write_bytes(changed)
        (dk / (key + ".json")).write_text(json.dumps(self.meta), encoding="utf-8")
        replacement = io.entry(self.meta, changed)[0]
        for source in sources:
            with self.subTest(source=source.name), mock.patch.object(io, "IN_MEMORY_BYTES", 0):
                target = self.root / "shaders.pack"
                argv = ["pack", "--deflate", "--base", str(source), str(target), f"{dk}:{dk}"]
                with mock.patch.object(sys, "argv", argv):
                    io.main()
                expected = dict(zip(self.keys, self.blobs))
                expected[key] = replacement
                self.assertEqual(io.read_pack(target)[0], expected)
                # Compare an existing pack in each format against all four inputs.
                for other, blob in zip(self.keys[1:], self.blobs[1:]):
                    (dk / (other + ".dksh")).write_bytes(io.entry_dksh(blob))
                    meta = self.meta if other == self.keys[1] else {"stage": "vs"}
                    (dk / (other + ".json")).write_text(json.dumps(meta), encoding="utf-8")
                target.write_bytes(source.read_bytes())
                original = target.read_bytes()
                with mock.patch.object(sys, "argv", ["pack", "--fix-pack", str(target), f"{dk}:{dk}"]):
                    io.main()
                self.assertEqual(target.read_bytes(), original)
                self.assertEqual(io.read_pack(self.root / io.FIX_NAME)[0], {key: replacement})
                for other in self.keys[1:]:
                    (dk / (other + ".dksh")).unlink()
                    (dk / (other + ".json")).unlink()
                # A private swap survives a subsequent full rewrite.
                swap = self.keys[-1]
                argv = ["pack", "--fix-pack", "--swap-pack", str(source), swap,
                        str(target), f"{dk}:{dk}"]
                # No inputs for the remaining keys: this exercises a full rewrite with
                # a preserved private replacement.
                with mock.patch.object(sys, "argv", argv):
                    io.main()
                self.assertEqual(io.read_pack(self.root / io.FIX_NAME)[0], {swap: self.graphics})

    def test_bad_deflate_sentinel_and_stream(self):
        original = self.deflate.read_bytes()
        bad = self.root / "bad.pack"
        data = bytearray(original)
        at = 16 + 16 * len(self.keys)
        struct.pack_into("<I", data, at + 8, len(data) - 1)
        bad.write_bytes(data)
        with self.assertRaises(ValueError):
            io.read_pack(bad)
        data = bytearray(original)
        off = io.INDEX.unpack_from(data, 16)[1]
        data[off] = 0xff
        bad.write_bytes(data)
        with self.assertRaises(ValueError):
            io.read_pack(bad)
