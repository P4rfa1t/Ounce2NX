"""Exercise the native ZBIC decoder and its ExeFS consumers with synthetic data."""

from contextlib import ExitStack
import hashlib
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / folder) for folder in ("tools/host", "tools/shaders", "scripts")]
import o2n_shextract
import o2n_zbic as zbic
import sdftp


def frame(plain):
    # Single-segment ZBIC frame with one raw, final block and no checksum.
    return b"ZBIC\x20" + bytes([len(plain)]) + ((len(plain) << 3) | 1).to_bytes(3, "little") + plain


def module(flags=0xFF, contents=(b"text\r\n\x1a", b"rodata", b"data")):
    data = bytearray(0x104)
    data[:4] = b"NSO0"
    data[0x100:0x104] = b"app\0"
    data[0x40:0x60] = bytes(range(32))
    struct.pack_into("<I", data, 12, flags)
    struct.pack_into("<I", data, 0x1C, 0x100)  # module name offset
    struct.pack_into("<I", data, 0x2C, 4)      # module name size
    for i, plain in enumerate(contents):
        raw = frame(plain) if flags & (1 << i) else plain
        struct.pack_into("<III", data, 0x10 + 16 * i, len(data), i * 0x1000, len(plain))
        struct.pack_into("<I", data, 0x60 + 4 * i, len(raw))
        data[0xA0 + 32 * i:0xC0 + 32 * i] = hashlib.sha256(plain).digest()
        data.extend(raw)
    return bytes(data), contents


class MalformedTests(unittest.TestCase):
    def test_wrong_decoded_size(self):
        data, _ = module()
        with patch.object(zbic, "decompress", return_value=b"x"):
            with self.assertRaisesRegex(ValueError, "size mismatch"):
                zbic.normalize(data)

    def test_wrong_decoded_hash(self):
        data, _ = module()
        with patch.object(zbic, "decompress", side_effect=lambda raw, size: b"x" * size):
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                zbic.normalize(data)

    def test_segment_past_end_is_rejected_before_decoding(self):
        data = bytearray(module()[0])
        struct.pack_into("<I", data, 0x68, 0xFFFFFFFF)
        with patch.object(zbic, "decompress") as decode:
            with self.assertRaisesRegex(ValueError, "past the file"):
                zbic.normalize(data)
        decode.assert_not_called()

    def test_invalid_memory_layout(self):
        original, _ = module()
        for offset, value, message in (
                (0x14, 0x1000, "text"),
                (0x24, 0x1001, "memory offset"),
                (0x34, 0, "memory offset"),
                (0x3C, 0x80000000, "2 GiB"),
                (0x94, 100, "dynamic symbol tables")):
            with self.subTest(offset=offset):
                data = bytearray(original)
                struct.pack_into("<I", data, offset, value)
                with self.assertRaisesRegex(ValueError, message):
                    zbic.normalize(data)

    def test_ordinary_files_pass_through(self):
        for data in (b"META" + bytes(128), module(flags=0x38)[0]):
            self.assertIs(zbic.normalize(data), data)

    def test_truncated_header(self):
        with self.assertRaisesRegex(ValueError, "truncated"):
            zbic.normalize(b"NSO0")

    def test_unknown_flags(self):
        with self.assertRaisesRegex(ValueError, "unknown NSO flags 0x1ff"):
            zbic.normalize(module(flags=0x1FF)[0])

    def test_wrong_signature(self):
        with self.assertRaisesRegex(ValueError, "signature"):
            zbic.decompress(b"nope", 32)


class DecoderTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not zbic._decoder_path().is_file() and not (shutil.which("gcc") or shutil.which("cc")):
            raise unittest.SkipTest("o2n-zbic or a host C compiler is required")
        zbic.decoder()

    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.work = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        stack.enter_context(patch.dict(os.environ, {"O2N_WORK": str(self.work / "work")}))
        self.data, self.contents = module()
        self.path = self.work / "main"
        self.path.write_bytes(self.data)

    def test_preserves_identity_prefix_metadata_and_segment_hashes(self):
        result = zbic.normalize(self.data)
        self.assertEqual(struct.unpack_from("<I", result, 12)[0], 0x38)
        self.assertEqual(result[0x40:0x60], self.data[0x40:0x60])
        self.assertEqual(result[0xA0:0x104], self.data[0xA0:0x104])
        self.assertEqual(result[0x1C:0x20], self.data[0x1C:0x20])
        self.assertEqual(result[0x2C:0x30], self.data[0x2C:0x30])
        position = 0x104
        for i, plain in enumerate(self.contents):
            offset, memory, size = struct.unpack_from("<III", result, 0x10 + 16 * i)
            self.assertEqual((offset, memory, size), (position, i * 0x1000, len(plain)))
            self.assertEqual(result[offset:offset + size], plain)
            self.assertEqual(struct.unpack_from("<I", result, 0x60 + 4 * i)[0], size)
            position += size
        self.assertEqual(position, len(result))
        self.assertIs(zbic.normalize(result), result)

    def test_zero_expected_size(self):
        self.assertEqual(zbic.decompress(frame(b""), 0), b"")
        with self.assertRaises(ValueError):
            zbic.decompress(frame(b"x"), 0)
        data, _ = module(contents=(b"text", b"rodata", b""))
        self.assertEqual(zbic.normalize(data)[-6:], b"rodata")

    def test_decoder_diagnostics(self):
        with self.assertRaisesRegex(ValueError, "decoded size mismatch"):
            zbic.decompress(frame(b"hi"), 3)
        with self.assertRaisesRegex(ValueError, "o2n-zbic: Src size is incorrect"):
            zbic.decompress(frame(b"hi")[:-1], 2)
        with self.assertRaisesRegex(ValueError, "o2n-zbic: Destination buffer is too small"):
            zbic.decompress(frame(b"hi"), 1)
        with self.assertRaisesRegex(ValueError, "trailing bytes"):
            zbic.decompress(frame(b"hi") + frame(b""), 2)

    def test_uncompressed_segments(self):
        original, contents = module(flags=0xB9)
        result = zbic.normalize(original)
        self.assertEqual(result[0x104:], b"".join(contents))

    def test_cache_hit_and_repairs_sized_corruption(self):
        expected = zbic.normalize(self.data)
        target = Path(zbic.prepared_path(self.path))
        digest = hashlib.sha256(self.data).hexdigest()
        self.assertEqual(target, self.work / "work/.prepared-exefs" / digest / self.path.name)
        with patch.object(zbic, "decompress", side_effect=AssertionError("decoded on cache hit")):
            self.assertEqual(Path(zbic.prepared_path(self.path)), target)
        for offset in (0, 12, 16, 0x60, 0x104, len(expected) - 1):
            with self.subTest(offset=offset):
                corrupted = bytearray(expected)
                corrupted[offset] ^= 1
                target.write_bytes(corrupted)
                self.assertEqual(Path(zbic.prepared_path(self.path)), target)
                self.assertEqual(target.read_bytes(), expected)
        self.assertEqual(self.path.read_bytes(), self.data)

    def test_default_cache_uses_system_temp(self):
        del os.environ["O2N_WORK"]
        with patch.object(zbic.tempfile, "gettempdir", return_value=str(self.work / "temp")):
            target = Path(zbic.prepared_path(self.path))
        self.assertEqual(target.parent.parent, self.work / "temp/o2n-prepared-exefs")

    def test_extractor_reads_zbic_nso(self):
        image = o2n_shextract.nso_image(self.path)
        self.assertEqual(len(image), 0x2000 + len(self.contents[2]))
        for i, plain in enumerate(self.contents):
            self.assertEqual(image[i * 0x1000:i * 0x1000 + len(plain)], plain)

    def test_exefs_transfer_prepares_modules_only(self):
        npdm = self.work / "main.npdm"
        npdm.write_bytes(b"META")
        card = Mock()
        sdftp.push_exefs(card, str(self.work), "my-game", 123)
        npdm_call, main_call = card.put.call_args_list
        self.assertEqual(npdm_call.args[0], str(npdm))
        self.assertEqual(main_call.args[1], "/switch/ounce2nx/games/my-game/updates/123/exefs/main")
        self.assertEqual(main_call.kwargs, {"full": True})
        self.assertEqual(Path(main_call.args[0]).read_bytes(), zbic.normalize(self.data))
        self.assertEqual(self.path.read_bytes(), self.data)

    def test_corrupt_exefs_is_rejected_before_card_changes(self):
        self.path.write_bytes(self.data[:-1])
        (self.work / "main.npdm").write_bytes(b"META")
        card, park = Mock(), Mock()
        with patch("sys.stderr"):
            with self.assertRaises(SystemExit):
                sdftp.push_exefs(card, str(self.work), "my-game", 123, before_send=park)
        card.put.assert_not_called()
        park.assert_not_called()
