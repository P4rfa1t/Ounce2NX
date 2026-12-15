import contextlib
import io
from pathlib import Path
import struct
import sys
import unittest
from importlib.util import find_spec

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "host"))
import o2n_ue_tex_downscale as tool


def pack(fmt, *args):
    return struct.pack("<" + fmt, *args)


CLASS = b"testtype"
MAP = 64
START = MAP + 72 + 24
DELTA = 40


def asset(levels, fmt="PF_BC7", packed=1):
    raw = bytearray(START)
    struct.pack_into("<4I", raw, 44, MAP, MAP+72, START, 0)
    raw[MAP+32:MAP+40] = CLASS
    raw[MAP+72:] = pack("6I", 0, 2, 0, 0, 0, 1)
    raw.extend(bytes(8))
    name = fmt.encode() + b"\0"
    raw.extend(pack("4I", levels[0][0], levels[0][0], packed, len(name)) + name)
    raw.extend(pack("II", 0, len(levels)))
    bulk = bytearray()
    for i, (width, flags) in enumerate(levels):
        target = bulk if flags == tool.EXTERNAL else raw
        size = tool.linear_size(fmt, width, width)
        offset = len(bulk) if target is bulk else len(raw)+24+DELTA
        raw.extend(pack("4Iq", 1, flags, size, size, offset))
        target.extend(bytes([i+1])*size)
        raw.extend(pack("3I", width, width, 1))
    raw.extend(bytes(12))
    struct.pack_into("<q", raw, START, len(raw)+DELTA-8)
    struct.pack_into("<QQ", raw, MAP, START+DELTA, len(raw)-START)
    return bytes(raw), bytes(bulk)


def parse(raw):
    return tool.parse_texture(lambda at, n: raw[at:at+n], START, len(raw)-START)


def fixture(aes):
    raw, bulk = asset([(32, tool.EXTERNAL), (16, tool.EXTERNAL), (8, tool.INLINE)])
    package = b"package1"
    header = (bytes(8) + pack("IIIQI", 1, 0, 8, 0, 1) + package +
              pack("IQII", 32, len(raw), 1, 1) + bytes(16))
    ids = b"".join(package + bytes(3) + bytes([kind]) for kind in (2, 3, 10, 1))
    file = io.BytesIO()
    spans = blocks = b""
    for i, payload in enumerate((raw, bulk, header, b"unchanged")):
        spans += (i*4096).to_bytes(5, "big") + len(payload).to_bytes(5, "big")
        blocks += file.tell().to_bytes(5, "little") + len(payload).to_bytes(3, "little")*2 + b"\0"
        padded = payload.ljust(tool.ue.aes_aligned(len(payload)), b"\0")
        file.write(aes.crypt(padded, decrypt=False) if aes else padded)
    no = tool.NONE
    directory = (pack("6I", 0, 1, no, no, no, 0) + pack("6I", 1, 0, no, 0, 1, 9) + b"T.uasset\0")
    directory = directory.ljust(tool.ue.aes_aligned(len(directory)), b"\0")
    if aes:
        directory = aes.crypt(directory, decrypt=False)
    head = tool.ue.IOSTORE_HEADER.pack(tool.ue.IOSTORE_MAGIC, 3, 144, 4, 4, 12, 1, 32,
                                       4096, len(directory), 1, 0, bytes(16), 11 if aes else 9,
                                       (1 << 64)-1)
    data = (head.ljust(144, b"\0") + ids + spans + blocks + b"zlib".ljust(32, b"\0")
            + directory + bytes(4*33))
    return tool.Store(data, tool.ue.iostore_toc(data), [file], aes)


class TextureTests(unittest.TestCase):
    def test_single(self):
        raw, _ = asset([(2048, tool.INLINE)])
        t = parse(raw)
        self.assertEqual(t.size, 4194304)
        self.assertEqual(t.savings(1024), 3145728)
        self.assertEqual(t.savings(512), 3932160)

    def test_unknown_platform_extension_rejected(self):
        raw, _ = asset([(16, tool.INLINE)], packed=0x40000001)
        with self.assertRaisesRegex(ValueError, "platform"):
            parse(raw)

    def test_layout_is_not_inferred_from_size(self):
        raw, _ = asset([(1024, tool.INLINE)], "PF_DXT5")
        source = fixture(None)
        args = tool.arguments(["plan", ".", "--max-size", "512"])
        self.assertIn("linear-dxt", tool.action(source, 0, True, parse(raw), args))
        args.linear_dxt = True
        self.assertEqual(tool.action(source, 0, True, parse(raw), args), "encode")
        source.paths[0] = "UI/T.uasset"
        self.assertEqual(tool.action(source, 0, True, parse(raw), args), "protected")

    def test_signed_container_rejected(self):
        source = fixture(None)
        source.data = bytearray(source.data)
        source.data[80] |= 4
        with self.assertRaisesRegex(ValueError, "unsigned"):
            tool.validate_writer(source)

    def test_first_mip_mismatch(self):
        raw, _ = asset([(32, tool.INLINE)])
        broken = bytearray(raw)
        struct.pack_into("<I", broken, parse(raw).mips[0].at-8, 1)
        with self.assertRaisesRegex(ValueError, "first mip"):
            parse(broken)

    def test_inline_chain(self):
        raw, _ = asset([(32, tool.INLINE), (16, tool.INLINE), (8, tool.INLINE)])
        new, bulk = tool.rewrite(raw, b"", MAP, START, parse(raw), 16)
        t = parse(new)
        self.assertFalse(bulk)
        self.assertEqual((t.first, len(t.mips), t.size), (1, 2, 320))
        self.assertEqual(struct.unpack_from("<II", new, t.at), (32, 32))
        self.assertEqual((t.mips[0].w, t.mips[0].h), (16, 16))
        self.assertEqual(t.mips[0].offset, t.mips[0].at+24+DELTA)
        self.assertEqual(struct.unpack_from("<q", new, START)[0], len(new)+DELTA-8)
        self.assertEqual(new[t.mips[0].at+24:][:256], bytes([2])*256)

    def test_bad_bulk(self):
        raw, bulk = asset([(32, tool.EXTERNAL), (16, tool.EXTERNAL)])
        with self.assertRaisesRegex(ValueError, "bulk"):
            tool.rewrite(raw, bulk[:-1], MAP, START, parse(raw), 16)

    def test_filters(self):
        for path in ("foo/UI/t", "a/FONT/a", "T_ColorLUT", "portrait", "bustup", "T_UI_map"):
            self.assertTrue(tool.excluded(path))
        self.assertFalse(tool.excluded("Field/Building"))
        self.assertTrue(tool.excluded("Field/Building", ["field/*"]))

    def test_census(self):
        stats = tool.Census()
        for levels in ([(32, tool.INLINE)], [(32, tool.EXTERNAL), (16, tool.INLINE)]):
            stats.add("Field", parse(asset(levels)[0]), False, 16)
        self.assertEqual(stats.rows["total"], [2, 2304, 0, 0, 1792, 1, 1024])
        self.assertEqual(stats.rows["format/PF_BC7"], stats.rows["path/Field"])

    def test_arguments(self):
        with contextlib.redirect_stderr(io.StringIO()):
            for argv in ([], ["trim", "."], ["trim", ".", "--out", "same"],
                         ["plan", ".", "--max-size", "0"], ["census"]):
                with self.assertRaises(SystemExit):
                    tool.arguments(argv)
        self.assertEqual(tool.arguments(["plan", ".", "--max-size", "512"]).max_size, 512)

    @unittest.skipUnless(find_spec("PIL"), "optional Pillow")
    def test_dxt(self):
        for fmt in ("PF_DXT1", "PF_DXT5"):
            raw, _ = asset([(32, tool.INLINE)], fmt)
            new, _ = tool.rewrite(raw, b"", MAP, START, parse(raw), 16)
            t = parse(new)
            self.assertEqual((t.mips[0].w, t.size), (16, tool.linear_size(fmt, 16, 16)))

    def roundtrip(self, aes):
        source = fixture(aes)
        [(i, h, pos, solo, tex)] = tool.textures(source, CLASS)
        self.assertTrue(solo)
        changes = {i: (h, pos, tex)}
        output = io.BytesIO()
        data, digests = tool.build(source, changes, 16, output)
        result = tool.Store(data, tool.ue.iostore_toc(data), [output], aes)
        tool.verify(source, result, changes, digests)
        self.assertEqual(result.read(1), bytes([2])*256)
        self.assertEqual(result.read(3), b"unchanged")
        self.assertEqual(result.paths[0], "T.uasset")
        self.assertEqual(parse(result.read(0)).mips[0].offset, 0)
        self.assertEqual(len(source.read(1)), 1280)
        digests[0] = bytes(32)
        with self.assertRaisesRegex(ValueError, "readback"):
            tool.verify(source, result, changes, digests)

    def test_plain_container(self):
        self.roundtrip(None)

    def test_encrypted_container(self):
        with tool.ue.Aes(bytes(range(32))) as aes:
            self.roundtrip(aes)


if __name__ == "__main__":
    unittest.main()
