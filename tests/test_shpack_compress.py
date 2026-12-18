import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest


path = Path(__file__).resolve().parents[1] / 'tools/host/o2n_shpack_compress.py'
spec = importlib.util.spec_from_file_location('shpack_compress', path)
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)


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
