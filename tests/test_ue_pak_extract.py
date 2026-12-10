import concurrent.futures as cf
import contextlib
import io
from pathlib import Path
import pickle
import struct
import sys
import tempfile
from typing import NamedTuple
import unittest
from unittest import mock


SHADERS = Path(__file__).resolve().parents[1] / "tools" / "shaders"
sys.path.insert(0, str(SHADERS))
import o2n_shextract as sx


class PakMember(NamedTuple):
    name: str
    data: bytes
    flags: int = 0xe0000000
    encoded_offset: int | None = None
    offset: int | None = None


class ShaderEntry(NamedTuple):
    data: bytes
    unpacked: int | None = None
    offset: int | None = None


def fstring(value, wide=False):
    encoding, width = ("utf-16-le", -2) if wide else ("utf-8", 1)
    data = (value + "\0").encode(encoding)
    return struct.pack("<i", len(data) // width) + data


def pak(*members, version=11, encrypted=False, has_hash=True, has_directory=True):
    data, encoded = bytearray(), bytearray()
    directories = bytearray(struct.pack("<I", 2) + fstring("/Empty/") + struct.pack("<I", 0))
    directories += fstring("/Shaders/", wide=True) + struct.pack("<I", len(members))
    for name, payload, flags, encoded_offset, offset in members:
        off = len(data) if offset is None else offset
        directories += fstring(name, wide=not name.isascii())
        directories += struct.pack("<i", len(encoded) if encoded_offset is None else encoded_offset)
        encoded += struct.pack("<I", flags)
        encoded += struct.pack("<I" if flags & 0x80000000 else "<Q", off)
        encoded += struct.pack("<I" if flags & 0x20000000 else "<Q", len(payload))
        compression = (flags >> 23) & 0x3f
        if compression:
            encoded += struct.pack("<I" if flags & 0x40000000 else "<Q", len(payload))
        data += struct.pack("<QQQI20sBI", 0, len(payload), len(payload), compression,
                            b"E" * 20, bool(flags & 0x400000), 0)
        data += payload
    hash_off = len(data)
    if has_hash:
        data += b"test path hash index"
    directory_off = len(data)
    data += directories
    index_off = len(data)
    index = fstring("../../../Test/", wide=True)
    index += struct.pack("<IQI", len(members), 123, has_hash)
    if has_hash:
        index += struct.pack("<QQ20s", hash_off, directory_off - hash_off, b"H" * 20)
    index += struct.pack("<I", has_directory)
    if has_directory:
        index += struct.pack("<QQ20sI", directory_off, len(directories), b"D" * 20, len(encoded))
        index += encoded
    footer = (bytes(16) + bytes([encrypted])
              + struct.pack("<IIQQ20s", 0x5a6f12e1, version, index_off, len(index), b"I" * 20)
              + b"Zlib".ljust(32, b"\0") + b"Oodle".ljust(32, b"\0") + bytes(96))
    return bytes(data + index + footer)


def shader_archive(*entries, version=2):
    data = bytearray()
    table = bytearray(struct.pack("<I", len(entries)))
    for i, (raw, unpacked, offset) in enumerate(entries):
        table += struct.pack("<QIIB", len(data) if offset is None else offset,
                             len(raw), len(raw) if unpacked is None else unpacked, i % 256)
        data += raw
    return (struct.pack("<II", version, 2) + b"M" * 40
            + struct.pack("<I", 3) + b"S" * 60 + struct.pack("<I", 2) + b"R" * 32
            + table + struct.pack("<I", 1) + bytes(16)
            + struct.pack("<I2I", 2, 1, 0) + data)


def shader(stage, number, tail=0):
    ctl = bytearray(0x58)
    struct.pack_into("<II", ctl, 0, 0x98761234, 0xc9)
    code = struct.pack("<II", {"vs": 1, "hs": 2, "ds": 3, "gs": 4, "ps": 5, "cs": 0}[stage] << 10, number)
    struct.pack_into("<I", ctl, 0x30, len(ctl))
    struct.pack_into("<I", ctl, 0x44, len(code))
    ctl[0x56] = 5 if stage == "cs" else 0
    ctl[-1] = tail
    return bytes(ctl), code


def lslgs(stage, pair):
    ctl, code = pair
    magic = b"LSLGS" + stage[0].upper().encode("ascii")
    return magic + b"\0\0" + struct.pack("<I", len(code)) + code + struct.pack("<I", len(ctl)) + ctl


def compressed(data):
    # Encode the shader as literals, then a run of 32 zero bytes and five final literals.
    literals = data + b"\0"
    raw = b"\xff" + bytes([len(literals) - 15]) + literals + b"\x01\0\x0c\x50tail!"
    return ShaderEntry(raw, len(data) + 37)


def glslc(*pairs):
    header = bytearray(0xa8 + 0x98 * len(pairs))
    header[:4] = b"\x91\x68\x86\x19"
    struct.pack_into("<I", header, 0x30, 0xc9)
    struct.pack_into("<I", header, 0x64, len(pairs))
    data = bytearray()
    for i, (ctl, code) in enumerate(pairs):
        section = 0xa8 + 0x98 * i
        struct.pack_into("<3I", header, section, len(ctl) + len(code), len(header) + len(data), 0)
        struct.pack_into("<4I", header, section + 0x30, 0, len(ctl), len(code), len(ctl))
        data += ctl + code
    struct.pack_into("<I", header, 0x5c, len(header) + len(data))
    return bytes(header + data)


def bnsh(pair):
    ctl, code = pair
    header = bytearray(0x160)
    header[:8] = b"BNSH\0\0\0\0"
    header[0x60:0x64] = b"grsc"
    struct.pack_into("<IQ", header, 0x7c, 1, 0x90)
    struct.pack_into("<Q", header, 0xa0, 0x100)
    struct.pack_into("<Q", header, 0x130, 0x140)  # compute stage pointer
    struct.pack_into("<QQII", header, 0x148, len(header), len(header) + len(ctl), len(code), len(ctl))
    return bytes(header) + ctl + code


class UePakExtractionTests(unittest.TestCase):
    def scan(self, archive):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "test.PAK"
            path.write_bytes(archive)
            part = Path(tmp) / "part.bin"
            found = sx.Found(part)
            try:
                sx.scan_one(path, "/test.PAK", len(archive), found)
            finally:
                found.close()
            return found, part.read_bytes() if part.exists() else b""

    def test_v11_directory_and_v2_raw_and_lz4_stages(self):
        stages = ("vs", "ps", "cs", "gs", "hs", "ds")
        pairs = [shader(stage, i) for i, stage in enumerate(stages)]
        raw = [lslgs(stage, pair) for stage, pair in zip(stages, pairs)]
        payload = shader_archive(*(ShaderEntry(data) for data in raw), *(compressed(data) for data in raw))
        archive = pak(PakMember("raw.USHADERBYTECODE", payload),
                      PakMember("\u30b7.ushaderbytecode", payload, 0),
                      PakMember("ignored.bin", b"junk", offset=1 << 30),
                      PakMember("deleted.ushaderbytecode", b"junk", encoded_offset=-1))
        members = list(sx.ue_pak_archives(archive, sx.ue_pak_magic(archive)))
        self.assertEqual([m.name for m in members], ["/Shaders/raw.USHADERBYTECODE",
                                                    "/Shaders/\u30b7.ushaderbytecode"])
        self.assertEqual([m.count for m in members], [12, 12])
        self.assertEqual(archive[members[0].payload:][:len(raw[0])], raw[0])

        # Use distinct shader keys so both entries for each stage have to be extracted.
        lz4_pairs = [shader(stage, i + len(stages)) for i, stage in enumerate(stages)]
        lz4_entries = [compressed(lslgs(stage, pair)) for stage, pair in zip(stages, lz4_pairs)]
        archive = pak(PakMember("raw.USHADERBYTECODE", shader_archive(*(ShaderEntry(data) for data in raw))),
                      PakMember("\u30b7.ushaderbytecode", shader_archive(*lz4_entries), 0), has_hash=False)
        for decode in (sx.lz4_block, sx._lz4_py):
            with self.subTest(decoder=decode.__name__), mock.patch.object(sx, "lz4_block", wraps=decode) as lz4:
                found, part = self.scan(archive)
                self.assertEqual(found.skipped, {})
                self.assertEqual(lz4.call_count, len(stages))
                self.assertEqual(part, b"".join(ctl + code for ctl, code in pairs + lz4_pairs))
                self.assertEqual([row[0] for row in found.index.values()], list(stages) * 2)
                self.assertIn(r"/Shaders/\u30b7.ushaderbytecode[5]", list(found.index.values())[-1][4])

    def test_glslc_and_bnsh_are_scanned_alongside_lslgs(self):
        vs, ps, cs, other_cs = (shader(stage, i) for i, stage in enumerate(("vs", "ps", "cs", "cs")))
        payload = shader_archive(ShaderEntry(lslgs("cs", cs) + glslc(vs, ps)), ShaderEntry(b"prefix" + bnsh(other_cs)))
        found, part = self.scan(pak(PakMember("both.ushaderbytecode", payload)))
        self.assertEqual(found.skipped, {})
        self.assertEqual(part, b"".join(cs + vs + ps + other_cs))
        self.assertEqual(found.programs, {(sx.shader_key(*vs), "-", "-", "-", sx.shader_key(*ps))})
        self.assertTrue(found.index[sx.shader_key(*other_cs)][4].endswith("#BNSH@0x6#var0"))

    def test_pak_level_skips(self):
        member = PakMember("test.ushaderbytecode", shader_archive(ShaderEntry(bnsh(shader("cs", 0)))))
        for options, reason in (({"encrypted": True}, "encrypted Unreal pak index"),
                                ({"version": 7}, "unsupported Unreal pak version 7"),
                                ({"version": 12}, "unsupported Unreal pak version 12"),
                                ({"has_directory": False}, "Unreal pak has no directory index")):
            with self.subTest(options=options):
                found, part = self.scan(pak(member, **options))
                self.assertEqual((found.skipped, found.index, part), ({reason: 1}, {}, b""))

    def test_magic_outside_footer_window_keeps_loose_file_scan(self):
        cs = shader("cs", 9)
        found, part = self.scan(b"\0" + sx.UE_PAK_MAGIC + bytes(256) + bnsh(cs))
        self.assertEqual(found.skipped, {})
        self.assertEqual(part, b"".join(cs))

    def test_bad_members_skip_and_later_members_still_extract(self):
        vs = shader("vs", 10)
        valid = shader_archive(ShaderEntry(lslgs("vs", vs)))
        archive = pak(PakMember("encrypted.ushaderbytecode", valid, 0xe0400000),
                      PakMember("zlib.ushaderbytecode", valid, 0xe0800000),
                      PakMember("oodle.ushaderbytecode", valid, 0x01000000),
                      PakMember("v1.ushaderbytecode", shader_archive(version=1)),
                      PakMember("truncated.ushaderbytecode", valid[:50]),
                      PakMember("bad-toc.ushaderbytecode", valid, encoded_offset=0x7fffffff),
                      PakMember("outside.ushaderbytecode", valid, offset=1 << 40, flags=0),
                      PakMember("good.ushaderbytecode", valid))
        found, part = self.scan(archive)
        self.assertEqual(found.skipped, {"encrypted Unreal pak shader archive": 1,
                                         "unsupported Unreal pak shader archive compression 1": 1,
                                         "unsupported Unreal pak shader archive compression 2": 1,
                                         "unsupported Unreal shader archive version 1": 1,
                                         "truncated Unreal table": 1,
                                         "Unreal table outside the file": 1,
                                         "Unreal pak shader archive outside the data area": 1})
        self.assertEqual(part, b"".join(vs))

    def test_truncated_index_and_outside_directory_skip_cleanly(self):
        archive = bytearray(pak())
        magic = sx.ue_pak_magic(archive)
        (index,) = struct.unpack_from("<Q", archive, magic + 8)
        outside = bytearray(archive)
        struct.pack_into("<Q", outside, magic + 16, 1 << 40)
        bad_directory = bytearray(archive)
        di_off = index + len(fstring("../../../Test/", wide=True)) + 16 + 36 + 4
        struct.pack_into("<Q", bad_directory, di_off, 1 << 40)
        struct.pack_into("<i", archive, index, -0x7fffffff)
        for broken, reason in ((archive, "truncated Unreal table"),
                               (outside, "Unreal pak primary index outside the file"),
                               (bad_directory, "Unreal pak directory index outside the file")):
            with self.subTest(reason=reason):
                found, part = self.scan(broken)
                self.assertEqual((found.skipped, found.index, part), ({reason: 1}, {}, b""))

    def test_bad_entries_and_bad_lslgs_lengths_do_not_stop_the_archive(self):
        cs = shader("cs", 11)
        shader_data = lslgs("cs", cs)
        bad_lengths = []
        for offset, value in ((8, 9), (20, 0x47), (24 + 0x30, 0xfffffffe), (24 + 0x44, 0xffffffff)):
            broken = bytearray(shader_data)
            struct.pack_into("<I", broken, offset, value)
            bad_lengths.append(ShaderEntry(broken))
        payload = shader_archive(ShaderEntry(shader_data, offset=1 << 48),
                                 ShaderEntry(b"\xff", unpacked=100), ShaderEntry(b"\x10x", unpacked=100),
                                 ShaderEntry(shader_data[:32]), *bad_lengths,
                                 ShaderEntry(b"LSLGSC" + sx.NVN2_CTL_MAGIC + shader_data))
        with mock.patch.object(sx, "lz4_block", sx._lz4_py):
            found, part = self.scan(pak(PakMember("test.ushaderbytecode", payload)))
        self.assertEqual(found.skipped, {"Unreal shader entry outside the archive": 1,
                                         "Unreal shader entry LZ4 decompression failed": 1,
                                         "Unreal shader entry size mismatch": 1,
                                         "invalid LSLGS shader bounds": 5})
        self.assertEqual(part, b"".join(cs))

    def test_worker_ranges_merge_in_order_and_deduplicate_across_members(self):
        vs, ps, cs = shader("vs", 20, 1), shader("ps", 21), shader("cs", 22)
        duplicate = shader("vs", 20, 2)
        self.assertEqual(sx.shader_key(*vs), sx.shader_key(*duplicate))
        first = shader_archive(ShaderEntry(lslgs("vs", vs)), ShaderEntry(lslgs("ps", ps)),
                               ShaderEntry(lslgs("vs", duplicate)), ShaderEntry(lslgs("cs", cs)))
        second = shader_archive(ShaderEntry(lslgs("vs", duplicate)), ShaderEntry(lslgs("ps", ps)))
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exefs, romfs = root / "exefs", root / "romfs"
            exefs.mkdir()
            romfs.mkdir()
            (exefs / "main").write_bytes(b"NSO0" + bytes(0xfc))
            path = romfs / "test.pak"
            path.write_bytes(pak(PakMember("first.ushaderbytecode", first),
                                 PakMember("bad.ushaderbytecode", second, 0xe0400000),
                                 PakMember("second.ushaderbytecode", second)))
            with mock.patch.object(sx, "UE_PAK_SPLIT_MIN_BYTES", 1):
                ranges, archives = sx.ue_pak_ranges(path, path.stat().st_size, 3)
                weight = len(lslgs("vs", vs)) * 2
                self.assertEqual(ranges, [(range(0, 2), weight), (range(2, 4), weight), (range(4, 7), weight)])
                self.assertEqual(pickle.loads(pickle.dumps(archives)), archives)
                for workers in (1, 3):
                    argv = ["o2n_shextract.py", "-j", str(workers), str(exefs), str(romfs), str(root / str(workers))]
                    with mock.patch.object(sys, "argv", argv), \
                            mock.patch.object(sx.cf, "ProcessPoolExecutor", cf.ThreadPoolExecutor), \
                            contextlib.redirect_stdout(io.StringIO()) as stdout:
                        sx.main()
                    self.assertIn("2/2 files", stdout.getvalue())
                    if workers == 3:
                        self.assertIn("test.pak (range 3/3)", stdout.getvalue())
            for name in ("shaders.tsv", "programs.tsv", "summary.txt", "parts/1.bin"):
                self.assertEqual((root / "1" / name).read_bytes(), (root / "3" / name).read_bytes(), name)
            self.assertEqual((root / "3/parts/1.bin").read_bytes(), b"".join(vs + ps + cs))
            self.assertIn("1 encrypted Unreal pak shader archive", (root / "3/summary.txt").read_text())


if __name__ == "__main__":
    unittest.main()
