"""Synthetic fixtures for the restricted UE texture patch writer."""
import hashlib
from importlib.util import find_spec
from pathlib import Path
import random
import struct
import sys
import io
import unittest
import tempfile
import zlib
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/host"))
import o2n_ue_trim as trim
sys.path.pop(0)


def fixture(chain=False):
    n = 10 if chain else 1
    width = 512 if chain else 32
    fmt = trim.BC3 if chain else trim.BGRA
    table = 96
    start = table + n*32
    h = start+112
    head = bytearray(h)
    struct.pack_into("<I", head, 4, h)
    struct.pack_into("<9I", head, 24, *(start+i for i in (0, 0, 0, 72, 88, 108, 108, 72, 72)))
    struct.pack_into("<Q", head, 76, 4)
    struct.pack_into("<Q", head, 88, n*32)
    data = bytearray(48)
    data += struct.pack("<4I", width, width, 0x40000001, len(fmt)) + fmt
    data += struct.pack("<4I", 0x10004 if chain else 0x10002, 0, 0, n)
    bulk = bytearray()
    for i in range(n):
        data += trim.word(i)
        external = chain and i < 3
        target = bulk if external else data
        size = (max(512, width*width) if chain else width*width*4)
        struct.pack_into("<QqQII", head, table+32*i, len(target), -1, size,
                         0x10501 if external else 72, 0)
        target += bytes([i+1])*size
        data += struct.pack("<III", width, width, 1)
        width //= 2
    data += bytes(12)
    struct.pack_into("<Q", data, 24, len(data)-32)
    struct.pack_into("<Q", head, start+8, len(data))
    return bytes(head+data+trim.word(0x9e2a83c1)), bytes(bulk)


class TrimTest(unittest.TestCase):
    def test_collect_skips_only_invalid_bgra_candidates(self):
        data, _ = fixture()
        bad = bytearray(data)
        struct.pack_into("<I", bad, bad.index(trim.BGRA) + len(trim.BGRA), 0)
        store = Mock()
        store.paths = {"Test/A.uasset": 0, "Test/A.ubulk": 1, "Test/B.uasset": 2}
        store.ids = [b"a", b"a", b"b"]
        store.span.return_value = (0, 90 << 20)
        store.read.side_effect = [bytes(bad), b"", data].__getitem__
        with patch("sys.stdout", new_callable=io.StringIO) as output:
            result = list(trim.collect(store, None, "Test/", None, 1))
        self.assertIn("skip Test/A.uasset: invalid texture block height", output.getvalue())
        self.assertEqual([name for name, _, _ in result], ["Test/B.uasset"])
        for drop, portraits in (("A", None), (None, "Test/")):
            with self.subTest(drop=drop, portraits=portraits):
                with self.assertRaisesRegex(ValueError, "invalid texture block height"):
                    list(trim.collect(store, drop, "Test/", portraits, 1))

    def test_layout(self):
        for w, h in [(2, 4), (18, 16), (48, 72), (102, 258)]:
            pixels = random.Random(w).randbytes(w*h*4)
            tiled = trim.layout(pixels, w, h, encode=True)
            self.assertEqual(trim.raw_swap(trim.raw_swap(tiled)), tiled)
            self.assertEqual(trim.layout(tiled, w, h, encode=False), pixels)
            self.assertEqual(tiled[:min(16, w*4)], pixels[:min(16, w*4)])
            if w > 16:
                self.assertEqual(tiled[64:80], pixels[16:32])

    def test_channels(self):
        pixels = bytes([255, 0, 20, 0, 0, 255, 25, 0, 0, 0, 30, 0, 0, 0, 35, 255])
        result = trim.half(pixels, 2, 2)
        self.assertEqual(result, bytes([64, 64, 28, 64]))
        tiled = trim.layout(result, 1, 1, encode=True)
        self.assertEqual(len(tiled), 512)
        self.assertEqual(trim.layout(tiled, 1, 1, encode=False), result)

    def test_portrait_gobs(self):
        # 544 BC3 blocks per row, 674 rows padded to six 128-row bands.
        self.assertEqual(trim.surface(trim.BC3, 2176, 2696), (136, 16, 6684672))
        self.assertEqual(trim.layout_word(trim.BC3, 2176, 2696), 0x10004)
        pixels = bytearray(8704*674)
        # Direct NVN2 offsets, including the last block in the partial band.
        probes = [(0, 1, 16), (1, 0, 64), (2, 0, 256), (4, 0, 8192),
                  (0, 128, 136*8192), (543, 673, 815*8192+4*512+336)]
        for i, (x, y, _) in enumerate(probes, 1):
            pixels[y*8704+x*16] = i
        tiled = trim.layout(pixels, 2176, 674, encode=True)
        for i, (_, _, offset) in enumerate(probes, 1):
            self.assertEqual(tiled[offset], i)
        self.assertEqual(trim.layout(tiled, 2176, 674, encode=False), pixels)

    def test_mips(self):
        for chain in (True, False):
            d, b = fixture(chain)
            original = trim.Texture(d, b)
            data, bulk = original.trim(d, b)
            new = trim.Texture(data, bulk)
            self.assertEqual(new.width, original.width//2)
            self.assertEqual(new.count, original.count-int(chain))
            self.assertEqual(bulk, b[512*512:])
            self.assertEqual(new.sizes, original.sizes[1:] if chain else [1024])
            self.assertEqual(trim.u(data, new.first-16), 0x10003 if chain else 0x10001)
            bad = bytearray(data)
            bad[new.table+16] ^= 1
            with self.assertRaises(ValueError):
                trim.Texture(bad, bulk)

    def test_bc3_quarter(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest("Pillow is needed for BC3")
        image = Image.new("RGBA", (32, 16), (0, 0, 255, 0))
        image.paste((255, 0, 0, 255), (0, 0, 9, 16))
        small = trim.quarter_rgba(image)
        self.assertEqual(small.getpixel((2, 0)), (255, 0, 0, 64))
        linear = trim.encode_bc3(image)
        tiled = trim.layout(linear, 32, 4, encode=True)
        self.assertEqual(trim.layout(tiled, 32, 4, encode=False), linear)
        result = trim.bc3_quarter(tiled, 32, 16)
        restored = trim.layout(result, 8, 1, encode=False)
        out = Image.frombytes("RGBA", (8, 4), restored, "bcn", 3)
        self.assertEqual(out.getpixel((0, 0)), (255, 0, 0, 255))
        self.assertEqual(out.getpixel((2, 0)), (255, 0, 0, 64))
        self.assertEqual(out.getpixel((3, 0))[3], 0)
        plane = bytes([0, 1, 254, 255]*4)
        block = trim.alpha_block(plane) + bytes(8)
        decoded = Image.frombytes("RGBA", (4, 4), block, "bcn", 3)
        self.assertEqual(decoded.getchannel("A").tobytes(), plane)

    @staticmethod
    def map_fixture(shadow_height=1024, shadow_fmt=trim.G8):
        table = 96
        start = table + 6*32
        head = bytearray(start+3*72)
        struct.pack_into("<I", head, 4, len(head))
        struct.pack_into("<9I", head, 24, start, start, start, *([len(head)]*6))
        struct.pack_into("<Q", head, 76, 4)
        struct.pack_into("<Q", head, 88, 6*32)
        data, bulk = bytearray(), bytearray()
        for i, cls in enumerate((trim.LIGHT, trim.REGISTRY, trim.SHADOW)):
            j = start + 72*i
            struct.pack_into("<Q", head, j+32, cls)
            if cls == trim.REGISTRY:
                x = b"unchanged registry"
            else:
                fmt = trim.BC3 if i == 0 else shadow_fmt
                height = 1024 if i == 0 else shadow_height
                layout = {1024: 4, 128: 4, 64: 3, 32: 2, 16: 1}[height]
                x = bytearray(48)
                x += struct.pack("<4I", 1024, height, 0x40000001, len(fmt)) + fmt
                x += struct.pack("<4I", 0x10000 | layout, 0, 0, 3)
                for level in range(3):
                    idx = i//2*3+level
                    w = 1024 >> level
                    y = height >> level
                    size = w * max(8, y) * (4 if fmt == trim.BGRA else 1)
                    x += trim.word(idx)
                    target = bulk if level < 2 else x
                    struct.pack_into("<QqQII", head, table+32*idx, len(target), -1,
                                     size, 72 if level == 2 else 0x10501, 0)
                    target += bytes([idx])*size
                    x += struct.pack("<III", w, y, 1)
                x += bytes(12)
                struct.pack_into("<Q", x, 24, len(x)-32)
                if not i:
                    x += trim.word(1)
            struct.pack_into("<QQ", head, j, len(data), len(x))
            data += x
        source = bytes(head+data+trim.word(0x9e2a83c1))
        return source, bytes(bulk)

    def test_map_pair(self):
        source, bulk = self.map_fixture()
        new, kept, counts = trim.built_data(source, bulk, True)
        self.assertEqual(counts, [1, 1])
        self.assertEqual(kept, bytes([1])*512**2 + bytes([4])*512**2)
        self.assertIn(b"unchanged registry", new)
        self.assertEqual(len(source)-len(new), 96)
        self.assertEqual(trim.built_data(new, kept), (new, kept, [0, 0]))
        with self.assertRaises(ValueError):
            trim.built_data(new, kept[:-1])

    def test_shadow_promoted_mip_layout(self):
        for fmt in (trim.G8, trim.BGRA):
            for height, exponent in ((16, 0), (32, 1), (64, 2), (128, 3)):
                with self.subTest(fmt=fmt, height=height):
                    source, bulk = self.map_fixture(height, fmt)
                    new, kept, _ = trim.built_data(source, bulk, True)
                    pos = new.index(fmt) + len(fmt)
                    self.assertEqual(struct.unpack_from("<4I", new, pos),
                                     (0x10000 | exponent, 0, 0, 2))
                    self.assertEqual(trim.built_data(new, kept), (new, kept, [0, 0]))
                    stale = bytearray(new)
                    stale[pos] += 1
                    with self.assertRaisesRegex(ValueError, "block height"):
                        trim.built_data(stale, kept)
                    bad = bytearray(new)
                    struct.pack_into("<Q", bad, 96+2*32+16, 512*height)
                    with self.assertRaisesRegex(ValueError, "mip storage"):
                        trim.built_data(bad, kept)

    def test_companion(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        out = Path(tmp.name)
        source = out / "Test.utoc"
        first, second = (out / f"Test_{n}_P.utoc" for n in (999, 998))
        data, bulk = self.map_fixture()
        entries, assets = {}, {}
        for label in ("A", "B"):
            key = label.encode()*8
            entries[key] = (b"imported", bytes(20))
            for kind, ext, payload in ((1, "uasset", data), (2, "ubulk", bulk)):
                assets[f"MAP/{label}_BuiltData.{ext}"] = (key+bytes(3)+bytes([kind]), payload)

        def run(*args):
            with patch.object(sys, "argv", ["trim", *map(str, args)]):
                trim.main()

        with patch.object(trim, "digest", lambda d: hashlib.sha1(d).digest()):
            trim.write(source, "../../../", b"test-cid", entries, assets)
            with self.assertRaisesRegex(ValueError, "no matches"):
                run(source, "--out", out, "--verify")
            with patch.object(trim, "verify", side_effect=ValueError("bad patch")):
                with self.assertRaisesRegex(ValueError, "bad patch"):
                    run(source, "--out", out, "--map-prefix", "MAP/A")
            self.assertFalse(list(out.glob("Test_999_P.*")))
            self.assertFalse(list(out.glob(".ue-*-*")))
            run(source, "--out", out, "--map-prefix", "MAP/A")
            run(source, "--out", out, "--map-prefix", "MAP/", "--patch-suffix", "_998_P",
                "--exclude-utoc", first, "--verify")
            a, b = trim.Store(first), trim.Store(second)
            self.assertNotEqual(a.container, b.container)
            self.assertTrue(a.package_ids().isdisjoint(b.package_ids()))
            self.assertEqual(a.package_ids() | b.package_ids(), set(entries))
            for path in (first, second):
                run(path, "--verify")
            with self.assertRaisesRegex(ValueError, "no matches"):
                run(source, "--out", out, "--map-prefix", "MAP/", "--patch-suffix", "_997_P",
                    "--exclude-utoc", first, "--exclude-utoc", second)

    def test_staged_comparison_checks_tail_and_length(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "0"
            data = b"a" * trim.BLOCK + b"b"
            path.write_bytes(data)
            chunk = trim.ChunkInfo(len(data), b"", path)
            self.assertTrue(chunk.matches(data))
            self.assertFalse(chunk.matches(data[:-1] + b"c"))
            path.write_bytes(data + b"d")
            self.assertFalse(chunk.matches(data))

    def test_triad(self):
        d, _ = fixture()
        key, cid = b"test-key", b"test-cid"
        entries = {key: (b"imported", bytes(20))}
        assets = {"Test/Content/A.uasset": (key+bytes(3)+b"\x01", d)}
        header = trim.container_header(cid, entries)
        self.assertEqual(trim.records(header, cid, {key}), entries)
        # Known BLAKE3-160 fixture digests keep this test dependency-free.
        hashes = {d: bytes.fromhex("e68ee3c6bc70d26a523313c94841d158b58ba91d"),
                  header: bytes.fromhex("bd159aa019cbf3755ebaa4cbbf2dc3f210bf0534")}
        with self.memory_files(), patch.object(trim, "digest", hashes.__getitem__):
            path = Path("Test_999_P.utoc")
            trim.write(path, "../../../", cid, entries, assets)
            trim.verify(path, assets, entries)
            for suffix in (".utoc", ".ucas", ".pak"):
                file = path.with_suffix(suffix)
                content = file.read_bytes()
                file.write_bytes(content[:-1]+bytes([content[-1] ^ 1]))
                with self.assertRaises((ValueError, KeyError)):
                    trim.verify(path)
                file.write_bytes(content)

    @staticmethod
    def memory_files():
        files = {}

        class Sink(io.BytesIO):
            def __init__(self, name):
                super().__init__()
                self.name = name

            def close(self):
                if not self.closed:
                    files[self.name] = self.getvalue()
                super().close()

        def open_file(name, mode="r", **kwargs):
            return io.BytesIO(files[name]) if mode == "rb" else Sink(name)

        return patch.object(Path, "open", open_file)


def inline_v8(width=32, height=32, fmt=trim.BGRA, pixels=None):
    original, _ = fixture()
    h = trim.u(original, 4)
    head = bytearray(original[:h])
    struct.pack_into("<Q", head, 128+32, trim.TEXTURE2D)
    data = bytearray(48)
    data += struct.pack("<4I", width, height, 0x40000001, len(fmt)) + fmt
    data += struct.pack("<5I", trim.layout_word(fmt, width, height), 0, 0, 1, 0)
    if pixels is None:
        pixels = b"\x00\x20\xff\xff" * (width*height)
    tiled = trim.layout(pixels, width, height//4 if fmt == trim.BC3 else height, encode=True)
    struct.pack_into("<QqQII", head, 96, len(data), -1, len(tiled), trim.INLINE, 0)
    data += tiled + struct.pack("<3I", width, height, 1) + bytes(12)
    struct.pack_into("<Q", data, 24, len(data)-32)
    struct.pack_into("<Q", head, 136, len(data))
    return bytes(head + data + trim.word(0x9e2a83c1))


def v3_container(path, chunks, names=(), compress=False):
    directory = trim.encode_directory("../../../", names) if names else b""
    ids, spans, blocks, data, meta = (bytearray() for _ in range(5))
    for key, kind, raw in chunks:
        ids += key + bytes(3) + bytes([kind])
        spans += (len(blocks)//12*4096).to_bytes(5, "big") + len(raw).to_bytes(5, "big")
        for start in range(0, len(raw), 4096):
            block = raw[start:start+4096]
            stored = zlib.compress(block) if compress else block
            blocks += len(data).to_bytes(5, "little") + len(stored).to_bytes(3, "little")
            blocks += len(block).to_bytes(3, "little") + bytes([compress])
            data += stored + bytes(-len(stored) % 16)
        meta += hashlib.sha1(raw).digest() + bytes(12) + bytes([compress])
    methods = b"zlib".ljust(32, b"\0") if compress else b""
    header = trim.ue.IOSTORE_HEADER.pack(trim.ue.IOSTORE_MAGIC, 3, 144, len(chunks), len(blocks)//12,
                                         12, compress, 32, 4096, len(directory), 1, 0, bytes(16),
                                         8 + compress, 2**64-1)
    path.write_bytes(header.ljust(144, b"\0") + ids + spans + blocks + methods + directory + meta)
    path.with_suffix(".ucas").write_bytes(data)


def v3_fixture(root, *, bad_offset=False, compress=False):
    cls = b"testtype"
    v3_container(root/"global.utoc", [(bytes(8), 8, b"\0\x09Texture2D"),
                                     (bytes(8), 7, trim.word(1) + bytes(8) + cls + bytes(16))])
    pos, delta = 160, 40
    data = bytearray(pos)
    struct.pack_into("<4I", data, 44, 64, 136, pos, 0)
    data[96:104] = cls
    struct.pack_into("<6I", data, 136, 0, 2, 0, 0, 0, 1)
    data += bytes(8) + struct.pack("<4I", 32, 32, 1, len(trim.BGRA)) + trim.BGRA
    data += struct.pack("<2I", 0, 1)
    data += struct.pack("<4Iq", 1, trim.INLINE, 4096, 4096, len(data)+24+delta+bad_offset)
    data += bytes([255, 0, 0, 255, 0, 0, 255, 255])*512 + struct.pack("<3I", 32, 32, 1) + bytes(12)
    struct.pack_into("<q", data, pos, len(data)+delta-8)
    struct.pack_into("<QQ", data, 64, pos+delta, len(data)-pos)
    key = b"package1"
    header = (bytes(8) + struct.pack("<IIIQI", 1, 0, 8, 0, 1) + key +
              struct.pack("<IQII", 32, len(data), 1, 1) + bytes(16))
    source = root/"Sample.utoc"
    v3_container(source, [(key, 2, data), (bytes(8), 10, header), (b"otherkey", 1, b"unchanged")],
                 ["T_Field.uasset"], compress)
    return source


def run_cli(*args):
    with patch.object(sys, "argv", ["trim", *map(str, args)]), patch("sys.stdout", new_callable=io.StringIO) as out:
        trim.main()
    return out.getvalue()


class SingleMipGuardTests(unittest.TestCase):
    def test_protected_and_unlisted_paths_never_read(self):
        paths = ["Fonts/A", "Glyph", "T_ColorLUT", "T_NormalMap", "T_Normal", "T_N", "T_BC5",
                 "Character_Mask", "T_ID", "T_Alpha", "UI/Menu", "T_Atlas", "Sprites/Char",
                 "T_Cube", "T_Array", "T_3D", "T_Volume", "T_ORM", "T_Lightmap"]
        names = [p+".uasset" for p in paths]
        indices = {p: i for i, p in enumerate(names + ["Unlisted.uasset"])}
        ids = [struct.pack("<Q", i) for i in indices.values()]
        read = Mock(side_effect=AssertionError("protected path read"))
        with patch("sys.stdout", new_callable=io.StringIO) as out:
            self.assertEqual(list(trim.single_candidates(names, indices, ids, lambda i: (0, 123), read)), [])
        self.assertIn("reason=normal count=4 bytes=492", out.getvalue())
        read.assert_not_called()

    def test_cli_requires_exact_opt_in(self):
        with patch("sys.stderr", new_callable=io.StringIO):
            for args in (("--dry-run",), ("--max-size", "16"), ("--linear-ue4",),
                         ("--single-mip", "A.uasset"), ("--single-mip", "*.uasset", "--dry-run"),
                         ("--single-mip", "A.uasset", "--dry-run", "--bgra-prefix", "A"),
                         ("--single-mip", "A.uasset", "--dry-run", "--max-size", "0")):
                with self.subTest(args=args), self.assertRaises(SystemExit):
                    run_cli("Test.utoc", *args)

    def test_bad_metadata_and_size_rejected(self):
        data = inline_v8()
        for offset in (96, 112, 120, 136, 160, 240+24, 240+56, len(data)-20):
            bad = bytearray(data)
            bad[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                trim.single_v8(bad, 16, True)
        for raw, cap, reason in ((data, 32, "within-cap"), (inline_v8(24), 16, "npot"),
                                 (inline_v8(8, 8), 4, "no-reduction"), (inline_v8(128), 16, "strip"),
                                 (data.replace(trim.BGRA, b"PF_BC5\0".ljust(len(trim.BGRA), b"\0")),
                                  16, "pixel format")):
            with self.subTest(reason=reason), self.assertRaisesRegex(ValueError, reason):
                trim.single_v8(raw, cap, True)


@unittest.skipUnless(find_spec("PIL"), "optional Pillow")
class SingleMipTests(unittest.TestCase):
    def test_linear_light_alpha_and_layout(self):
        # Black + white average to sRGB 188. Hidden blue must not bleed into red.
        row = bytes([0, 0, 0, 255, 255, 255, 255, 255, 255, 0, 0, 0, 0, 0, 255, 128])*8
        data = inline_v8(pixels=row*32)
        new = trim.single_v8(data, 16, True)
        tex = trim.Texture(new)
        self.assertEqual((tex.width, tex.height, tex.count, tex.sizes), (16, 16, 1, [1024]))
        self.assertEqual(len(data)-len(new), 3072)
        self.assertEqual(new[96:112], data[96:112])
        self.assertEqual(trim.u(new, tex.first-16), 0x10001)
        pixels = trim.layout(new[tex.first+4:-28], 16, 16, encode=False)
        self.assertEqual(pixels, bytes([188, 188, 188, 255, 0, 0, 255, 64])*128)
        with self.assertRaisesRegex(ValueError, "binary-alpha"):
            trim.single_v8(inline_v8(pixels=bytes([0, 0, 0, 0, 0, 0, 255, 255])*512), 16, True)

    def test_bc3_roundtrip_and_corrupt_encoder(self):
        from PIL import Image
        image = Image.new("RGBA", (128, 64), (255, 0, 0, 128))
        image.paste((0, 255, 0, 255), (64, 0, 128, 64))
        data = inline_v8(128, 64, trim.BC3, trim.encode_bc3(image))
        new = trim.single_v8(data, 32, True)
        tex = trim.Texture(new)
        self.assertEqual((tex.width, tex.height, tex.count, tex.sizes), (32, 16, 1, [1024]))
        blocks = trim.layout(new[tex.first+4:-28], 32, 4, encode=False)
        decoded = Image.frombytes("RGBA", (32, 16), blocks, "bcn", 3)
        self.assertEqual(decoded.getpixel((0, 0)), (255, 0, 0, 128))
        self.assertEqual(decoded.getpixel((31, 15)), (0, 255, 0, 255))
        with patch.object(trim, "encode_bc3", return_value=bytes(512)):
            with self.assertRaisesRegex(ValueError, "round-trip"):
                trim.single_v8(data, 32, True)

    def test_v3_no_publication_on_growth_or_overlap(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, out = Path(tmp)/"Paks", Path(tmp)/"Output"
            root.mkdir()
            source = v3_fixture(root, compress=True)
            args = (source, "--linear-ue4", "--single-mip", "../../../T_Field.uasset",
                    "--max-size", 16, "--out", out)
            with self.assertRaisesRegex(ValueError, "would not shrink"):
                run_cli(*args)
            self.assertFalse(out.exists())
            toc = bytearray(source.read_bytes())
            offset = trim.ue.iostore_toc(toc).offsets_at+10
            toc[offset:offset+5] = bytes(5)
            source.write_bytes(toc)
            with self.assertRaisesRegex(ValueError, "overlapping"):
                run_cli(*args)
            self.assertEqual(list(Path(tmp).iterdir()), [root])

    def test_v3_replacement_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, out = Path(tmp)/"Paks", Path(tmp)/"Output"
            root.mkdir()
            source = v3_fixture(root)
            args = (source, "--linear-ue4", "--single-mip", "../../../T_Field.uasset",
                    "--max-size", 16, "--verify", "--out", out)
            report = run_cli(*args, "--dry-run")
            self.assertIn("saved=3072", report)
            self.assertFalse(out.exists())
            self.assertIn("Verified 1 UE4", run_cli(*args))
            import o2n_ue_tex_downscale as ue4
            with ue4.container(out/source.name, None) as store:
                data = store.read(0)
                self.assertEqual(store.read(2), b"unchanged")
                self.assertEqual(struct.unpack_from("<Q", store.read(1), 44)[0], len(data))
                self.assertEqual(struct.unpack_from("<QQ", data, 64), (200, len(data)-160))
                self.assertEqual(struct.unpack_from("<q", data, 160)[0], len(data)+32)
                tex = ue4.parse_texture(lambda at, n: data[at:at+n], 160, len(data)-160)
                m, = tex.mips
                self.assertEqual((m.w, m.h, m.offset, m.size), (16, 16, m.at+24+40, 1024))
                self.assertEqual(data[m.at+24:-24], bytes([188, 0, 188, 255])*256)
            with self.assertRaisesRegex(ValueError, "unused"):
                run_cli(*args)
            v3_fixture(root, bad_offset=True)
            self.assertIn("reason=invalid-cooked-offset", run_cli(*args, "--dry-run"))

    def test_dry_run_and_v8_patch(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(trim, "digest", lambda d: hashlib.sha1(d).digest()):
            source, out = Path(tmp)/"Test.utoc", Path(tmp)/"out"
            names = ["Game/T_Rock.uasset", "Game/T_Mask.uasset", "Game/T_Hill.uasset"]
            entries, assets = {}, {}
            data = inline_v8()
            for i, name in enumerate(names):
                key = struct.pack("<Q", i+1)
                entries[key] = (b"", b"")
                assets[name] = (key+bytes(3)+b"\x01", data)
            trim.write(source, "../../../", b"test-cid", entries, assets)
            args = (source, "--single-mip", names[0], "--single-mip", names[1], "--max-size", 16,
                    "--out", out, "--verify")
            report = run_cli(*args, "--dry-run")
            self.assertFalse(out.exists())
            self.assertIn(f"eligible count=1 bytes={len(data)} saved=3072", report)
            self.assertIn(f"reason=mask-id count=1 bytes={len(data)}", report)
            self.assertNotIn(names[2], report)
            run_cli(*args)
            path = out/"Test_999_P.utoc"
            result = trim.Store(path)
            self.assertEqual(result.paths, {names[0]: 0})
            self.assertEqual(result.read(0), trim.single_v8(data, 16, True))
            self.assertEqual(trim.Store(source).read(0), data)
            self.assertIn("Verified 1", run_cli(path, "--verify"))
            report = run_cli(*args, "--dry-run", "--exclude-utoc", path)
            self.assertIn("reason=excluded-package", report)


if __name__ == "__main__":
    unittest.main()
