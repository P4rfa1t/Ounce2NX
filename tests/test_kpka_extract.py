import concurrent.futures as cf
import contextlib
import io
from pathlib import Path
import struct
import sys
import tempfile
from typing import NamedTuple
import unittest
from unittest import mock
import zlib


SHADERS = Path(__file__).resolve().parents[1] / "tools" / "shaders"
sys.path.insert(0, str(SHADERS))
import o2n_shextract as sx


class Member(NamedTuple):
    stored: bytes
    flags: int = 0
    size: int | None = None
    offset: int | None = None


def pak(*members, major=4, minor=2, feature=0x20):
    table = bytearray(struct.pack("<4sBBHII", b"KPKA", major, minor, feature,
                                  len(members), 0x12345678))
    data = bytearray()
    for i, (stored, flags, size, offset) in enumerate(members):
        off = 16 + 48 * len(members) + len(data) if offset is None else offset
        rsz = len(stored) if size is None else size
        table.extend(struct.pack("<IIQQQQQ", i, i + 42, off, len(stored), rsz, flags, i + 99))
        data.extend(stored)
    return bytes(table + data)


def blocked(data, block_size=128, compress=False):
    blocks = []
    for i in range(0, len(data), block_size):
        raw = data[i:i + block_size].ljust(block_size, b"\0")
        blocks.append(sx._zstd.compress(raw) if compress and i else raw)
    table = struct.pack("<II", block_size, len(blocks))
    off = 64 + 8 + len(blocks) * 8
    for block in blocks:
        table += struct.pack("<Q", off | len(block) << 42)
        off += len(block)
    archive = pak(Member(b"".join(blocks), 0x01000400, len(data), 0))
    return archive[:64] + table + archive[64:]


def shader(stage, number, copy=0):
    ctl = bytearray(0x58)
    ctl[:8] = b"\x34\x12\x76\x98\xc9\0\0\0"
    sph = {"vs": 1 << 10, "ps": 5 << 10, "cs": 0}[stage]
    code = struct.pack("<II", sph, number)
    struct.pack_into("<I", ctl, 0x30, len(ctl))
    struct.pack_into("<I", ctl, 0x44, len(code))
    if stage == "cs":
        ctl[0x56] = 5
    ctl[-1] = copy
    return bytes(ctl), code


def sdf(*shaders):
    return b"SDF\0" + b"".join(ctl + code for ctl, code in shaders)


def glslc(*shaders):
    header = bytearray(0xa8 + 0x98 * len(shaders))
    header[:4] = b"\x91\x68\x86\x19"
    struct.pack_into("<I", header, 0x30, 0xc9)
    struct.pack_into("<I", header, 0x64, len(shaders))
    data = bytearray()
    for i, (ctl, code) in enumerate(shaders):
        section = 0xa8 + 0x98 * i
        struct.pack_into("<3I", header, section, len(ctl) + len(code), len(header) + len(data), 0)
        struct.pack_into("<4I", header, section + 0x30, 0, len(ctl), len(code), len(ctl))
        data.extend(ctl + code)
    struct.pack_into("<I", header, 0x5c, len(header) + len(data))
    return bytes(header + data)


def bnsh(*stages):
    header = bytearray(0x140 + 0x20 * len(stages))
    header[:8] = b"BNSH\0\0\0\0"
    header[0x60:0x64] = b"grsc"
    struct.pack_into("<IQ", header, 0x7c, 1, 0x90)
    struct.pack_into("<Q", header, 0xa0, 0x100)
    data = bytearray()
    for i, (stage_index, (ctl, code)) in enumerate(stages):
        record = 0x140 + 0x20 * i
        ctl_at = len(header) + len(data)
        struct.pack_into("<Q", header, 0x108 + stage_index * 8, record)
        struct.pack_into("<QQII", header, record + 8, ctl_at, ctl_at + len(ctl), len(code), len(ctl))
        data.extend(ctl + code)
    return bytes(header + data)


def deflated(data, flags=0x51, size=None):
    encoder = zlib.compressobj(wbits=-15)
    stored = encoder.compress(data) + encoder.flush()
    return Member(stored, flags, len(data) if size is None else size)


class KpkaExtractionTests(unittest.TestCase):
    def test_control_variants(self):
        ctl, code = shader("cs", 41)
        a = bytearray(ctl.ljust(0xbc, b"\0"))
        struct.pack_into("<I", a, 0x30, len(a))
        b = a.copy()
        a[0x58], b[0x58] = 8, 16
        self.assertEqual(sx.legacy_key(a, code), sx.legacy_key(b, code))
        self.assertNotEqual(sx.shader_key(a, code), sx.shader_key(b, code))
        self.assertNotEqual(sx.variant_tag(a, "gs"), sx.variant_tag(a[:0x5a] + b"\1", "gs"))
        with tempfile.TemporaryDirectory() as tmp:
            found = sx.Found(Path(tmp) / "0.bin")
            found.add("first", a, code)
            found.add("second", b, code)
            found.close()
            keys = {k: (k, st, "0.bin", *rest) for k, (st, *rest) in found.index.items()}
            self.assertEqual(len(keys), 2)
            sx.preserve_singletons(keys, tmp, set())
            self.assertNotIn(sx.legacy_key(a, code), keys)
            keys.pop(sx.shader_key(b, code))
            sx.preserve_singletons(keys, tmp, set())
            self.assertEqual(list(keys), [sx.legacy_key(a, code)])

    def scan(self, archive):
        with tempfile.TemporaryDirectory() as tmp:
            path, part = Path(tmp) / "test.pak", Path(tmp) / "part.bin"
            path.write_bytes(archive)
            found = sx.Found(part)
            try:
                sx.scan_one(path, "/test.pak", len(archive), found)
            finally:
                found.close()
            return found, part.read_bytes() if part.exists() else b""

    def test_block_index_raw_and_split_signatures(self):
        pair = shader("cs", 30)
        for data in (sdf(pair), b"x" * 126 + glslc(pair), b"x" * 125 + bnsh((5, pair))):
            with self.subTest(prefix=data[:4]):
                found, part = self.scan(blocked(data))
                self.assertEqual(found.skipped, {})
                self.assertEqual(part, b"".join(pair))

    @unittest.skipIf(sx._zstd is None, "zstd module unavailable")
    def test_block_index_mixed_zstd_and_raw(self):
        pair = shader("ps", 31)
        found, part = self.scan(blocked(b"x" * 126 + glslc(pair), compress=True))
        self.assertEqual(found.skipped, {})
        self.assertEqual(part, b"".join(pair))

    def test_ocio_inline_compute(self):
        pair = shader("cs", 42)
        data = b"OCIO" + bytes(124) + b"".join(pair)
        for archive in (blocked(data), pak(deflated(data, 0x1001))):
            found, part = self.scan(archive)
            self.assertEqual(part, b"".join(pair))
            self.assertIn("#OCIO@0x80", found.index[sx.shader_key(*pair)][4])

    def test_invalid_block_descriptors(self):
        data = blocked(sdf(shader("cs", 32)))
        for bad in (data[:68], data[:77], data[:-1], data[:72] + bytes(8) + data[80:],
                    data[:68] + bytes(4) + data[72:], data[:64] + bytes(4) + data[68:]):
            found, part = self.scan(bad)
            self.assertEqual(part, b"")
            self.assertEqual(sum(found.skipped.values()), 1)
            self.assertIn("block", next(iter(found.skipped)))

    def test_v42_header_and_raw_deflate_sdf_stages(self):
        vs, ps, cs = shader("vs", 1), shader("ps", 2), shader("cs", 3)
        archive = pak(Member(sdf(vs, ps), 0x400), deflated(sdf(cs), 0x1001))
        self.assertEqual(sx.kpka_entry_count(archive), 2)
        found, part = self.scan(archive)
        self.assertEqual(found.skipped, {})
        self.assertEqual(part, b"".join(ctl + code for ctl, code in (vs, ps, cs)))
        off = 0
        for stage, (ctl, code) in zip(("vs", "ps", "cs"), (vs, ps, cs)):
            row = found.index[sx.shader_key(ctl, code)]
            self.assertEqual(row[:4], (stage, off, len(ctl), len(code)))
            self.assertIn("/test.pak#KPKA@", row[4])
            self.assertIn("#SDF@", row[4])
            off += len(ctl) + len(code)

    @unittest.skipIf(sx._zstd is None, "zstd module unavailable")
    def test_zstd_entries_and_invalid_zstd(self):
        vs, ps = shader("vs", 4), shader("ps", 5)
        first, second = sdf(vs), sdf(ps)
        found, part = self.scan(pak(Member(sx._zstd.compress(first), 0x52, len(first)),
                                    Member(b"invalid zstd", 2, len(first)),
                                    Member(sx._zstd.compress(second), 0x802, len(second))))
        self.assertEqual(found.skipped, {"KPKA entry decompression failed": 1})
        self.assertEqual(part, b"".join(vs + ps))

    def test_glslc_and_bnsh_programs_inside_archive_entries(self):
        vs, ps = shader("vs", 6), shader("ps", 7)
        other_vs, other_ps = shader("vs", 8), shader("ps", 9)
        cs = shader("cs", 10)
        # A GLSLC output inside SDF still contributes its graphics program.
        found, _ = self.scan(pak(Member(sdf(cs) + glslc(vs, ps)),
                                 deflated(b"prefix" + bnsh((0, other_vs), (4, other_ps)))))
        self.assertEqual(found.skipped, {})
        self.assertEqual(set(found.index), {sx.shader_key(*s) for s in (vs, ps, other_vs, other_ps, cs)})
        self.assertEqual(found.programs, {(sx.shader_key(*v), "-", "-", "-", sx.shader_key(*p))
                                          for v, p in ((vs, ps), (other_vs, other_ps))})
        self.assertIn("#BNSH@0x6#var0", found.index[sx.shader_key(*other_ps)][4])

    def test_sdf_rejects_bad_bounds_and_advances_past_valid_code(self):
        vs, ps, cs = shader("vs", 11), shader("ps", 12), shader("cs", 13)
        short_ctl = bytearray(ps[0])
        struct.pack_into("<I", short_ctl, 0x30, 0x47)
        overrun = bytearray(ps[0])
        struct.pack_into("<I", overrun, 0x44, 0xffffffff)
        wrong_version = bytearray(ps[0])
        wrong_version[4] = 0xc8
        code = vs[1] + b"".join(ps)
        outer_ctl = bytearray(vs[0])
        struct.pack_into("<I", outer_ctl, 0x44, len(code))
        data = (b"SDF\0" + short_ctl + overrun + wrong_version + ps[1] + outer_ctl + code
                + b"".join(cs) + vs[0][:8])
        found, part = self.scan(pak(Member(data), Member(b"not SDF\0" + b"".join(ps))))
        self.assertEqual(found.skipped, {"invalid SDF shader bounds": 3})
        self.assertEqual(set(found.index), {sx.shader_key(outer_ctl, code), sx.shader_key(*cs)})
        self.assertEqual(part, outer_ctl + code + b"".join(cs))

    def test_unreadable_tables_fall_back_to_loose_shaders(self):
        pair = shader("vs", 14)
        payload = glslc(pair)
        for archive, reason in (
                (b"KPKA\x04\x02", "KPKA header cut short"),
                (pak(Member(payload), major=3), "unsupported KPKA header"),
                (pak(Member(payload), feature=0x28), "encrypted KPKA table"),
                (struct.pack("<4sBBHII", b"KPKA", 4, 2, 0x20, 0xffffffff, 0) + payload,
                 "KPKA table outside the file")):
            with self.subTest(reason=reason):
                found, part = self.scan(archive)
                self.assertEqual(found.skipped, {reason: 1})
                if payload in archive:
                    self.assertEqual(set(found.index), {sx.shader_key(*pair)})
                    self.assertEqual(part, b"".join(pair))
                else:
                    self.assertEqual((found.index, part), ({}, b""))
        found, part = self.scan(pak())
        self.assertEqual((found.skipped, found.index, part), ({}, {}, b""))

    def test_invalid_entries_are_skipped_and_scan_continues(self):
        vs = shader("vs", 15)
        payload = sdf(vs)
        archive = pak(Member(b"broken deflate", 1, size=len(payload)),
                      Member(payload, 0x1f),
                      Member(payload, offset=16),
                      Member(payload, offset=1 << 40),
                      Member(payload, size=len(payload) + 1),
                      deflated(payload, size=len(payload) + 1),
                      Member(b"broken deflate", 1, size=sx.KEY_CTL - 1),
                      Member(b"broken zstd", 2, size=sx.KEY_CTL - 1),
                      Member(b"broken zstd", 2, size=len(payload)),
                      Member(payload))
        with mock.patch.object(sx, "zstd_decompress", return_value=None) as decode:
            found, part = self.scan(archive)
        decode.assert_called_once_with(b"broken zstd")
        self.assertEqual(found.skipped, {"KPKA entry decompression failed": 1,
                                         "unknown KPKA compression 15": 1,
                                         "KPKA entry outside the data area": 2,
                                         "KPKA entry size mismatch": 2,
                                         "KPKA zstd entry (no zstd module)": 1})
        self.assertEqual(set(found.index), {sx.shader_key(*vs)})
        self.assertEqual(part, b"".join(vs))

    def test_parallel_ranges_merge_in_toc_order_and_deduplicate(self):
        vs, ps, cs = shader("vs", 16, 1), shader("ps", 17), shader("cs", 18)
        duplicate = shader("vs", 16, 2)
        self.assertEqual(sx.shader_key(*vs), sx.shader_key(*duplicate))
        size = len(sdf(vs))
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exefs, romfs = root / "exefs", root / "romfs"
            exefs.mkdir()
            romfs.mkdir()
            (exefs / "main").write_bytes(b"NSO0" + bytes(0xfc))
            path = romfs / "test.pak"
            archive = pak(Member(sdf(vs)), Member(bytes(size), 3), Member(sdf(duplicate)),
                          Member(sdf(ps)), Member(sdf(cs)), Member(bytes(size)))
            path.write_bytes(archive)
            with mock.patch.object(sx, "KPKA_SPLIT_MIN_BYTES", 1):
                self.assertEqual(sx.kpka_ranges(path, len(archive), 3),
                                 [(range(i, i + 2), size * 2) for i in (0, 2, 4)])
                self.assertEqual(sx.kpka_ranges(path, len(archive), 1), [])
                skewed = root / "skewed.pak"
                skewed.write_bytes(pak(Member(bytes(100)), Member(bytes(100)), Member(bytes(1000))))
                self.assertEqual(sx.kpka_ranges(skewed, skewed.stat().st_size, 3),
                                 [(range(2), 200), (range(2, 3), 1000)])

            for workers in (1, 3):
                out = root / str(workers)
                argv = ["o2n_shextract.py", "-j", str(workers), str(exefs), str(romfs), str(out)]
                with mock.patch.object(sys, "argv", argv), \
                        mock.patch.object(sx, "KPKA_SPLIT_MIN_BYTES", 1), \
                        mock.patch.object(sx.cf, "ProcessPoolExecutor", cf.ThreadPoolExecutor), \
                        contextlib.redirect_stdout(io.StringIO()) as stdout:
                    sx.main()
                if workers == 3:
                    self.assertIn("test.pak (range 3/3)", stdout.getvalue())
                self.assertIn("2/2 files", stdout.getvalue())
            for name in ("shaders.tsv", "programs.tsv", "summary.txt", "parts/1.bin"):
                self.assertEqual((root / "1" / name).read_bytes(), (root / "3" / name).read_bytes(), name)
            self.assertEqual((root / "3/parts/1.bin").read_bytes(), b"".join(vs + ps + cs))
            self.assertIn("      1 unknown KPKA compression 3", (root / "3/summary.txt").read_text())


if __name__ == "__main__":
    unittest.main()
