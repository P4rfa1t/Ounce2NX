"""BNTX mip slicing, relocation validation and sparse RomFS overrides."""

from io import BytesIO
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
from types import ModuleType, SimpleNamespace
import unittest
from unittest.mock import patch
import zlib


HOST = Path(__file__).resolve().parents[1] / "tools" / "host"
sys.path.insert(0, str(HOST))
import o2n_bntx_trim as bntx
import o2n_romfs_pack as romfs


def fixture(target, specs, level_bias=0):
    """Build small 64-bit BNTX files with BC1 images and grouped relocations."""
    data = bytearray(0x1000)
    table, strings, dictionary, first_brti, brtd = 0x198, 0x200, 0x238, 0x260, 0xFF0
    struct.pack_into("<4sI6Q", data, 0x20, target, len(specs), table, brtd, dictionary, 0x58, 0, 0)
    struct.pack_into("<4sIQ", data, strings, b"_STR", first_brti - strings, first_brti - strings)
    struct.pack_into("<I", data, strings + 0x10, 1)
    struct.pack_into("<H4s", data, strings + 0x18, 3, b"tex\0")
    data[dictionary:dictionary + 4] = b"_DIC"
    struct.pack_into("<Q", data, dictionary + 16, strings + 0x18)

    metadata_entries = [(0x28, 1, 1, 0), (0x38, 1, 2, 0),
                        (table, 1, len(specs), 0), (dictionary + 16, 1, 1, 0)]
    image_entries = [(0x30, 1, 1, 0)]
    for index, (width, height, levels, kind, layers, alignment) in enumerate(specs):
        p = first_brti + index * 0x300
        end = p + 0x300 if index + 1 < len(specs) else brtd
        mip_table = p + 0x2A0
        struct.pack_into("<Q", data, table + index * 8, p)
        struct.pack_into("<4sIQ", data, p, b"BRTI", end - p, end - p)
        struct.pack_into("<BBHHH7I", data, p + 0x10, 9 if target == b"Ounc" else 1, 2,
                         0, 0, levels, 1, 0x1A06, 0x21, width, height, 1, layers)
        struct.pack_into("<I", data, p + 0x38, 0x100C9 if target == b"Ounc" else 0)
        struct.pack_into("<3Q", data, p + 0x60, strings + 0x18, 0x20, mip_table)
        struct.pack_into("<2Q", data, p + 0x80, p + 0xA0, p + 0x1A0)
        metadata_entries += [(p + 0x60, 1, 3, 0), (p + 0x80, 1, 2, 0)]
        data.extend(bytes(-len(data) % alignment))
        start = len(data)
        for level in range(levels):
            rows = (max(1, height >> level) + 3) // 4
            cols = (max(1, width >> level) + 3) // 4
            gob_rows = next(n for n in (8, 16, 32, 64, 128) if rows <= n or n == 128)
            if level == 0:
                struct.pack_into("<I", data, p + 0x34, gob_rows.bit_length() - 4)
            struct.pack_into("<Q", data, mip_table + 8 * level, len(data))
            size = ((cols + 7) // 8 * 64) * ((rows + gob_rows - 1) // gob_rows * gob_rows)
            data.extend(bytes([32 * (index + 1) + level + level_bias]) * size)
        image_size = len(data) - start
        data.extend(data[start:] * (layers - 1))
        struct.pack_into("<4I", data, p + 0x50, image_size * layers, alignment, 0x05040302, kind)
        image_entries.append((mip_table, 1, levels, 0))

    data.extend(bytes(-len(data) % 0x1000))
    reloc = len(data)
    struct.pack_into("<4sIQ", data, brtd, b"BRTD", 0, reloc - brtd)
    data.extend(struct.pack("<4s3I", b"_RLT", reloc, 2, 0))
    data.extend(struct.pack("<Q4I", 0, 0, brtd, 0, len(metadata_entries)))
    data.extend(struct.pack("<Q4I", 0, brtd, reloc - brtd, len(metadata_entries), len(image_entries)))
    for entry in metadata_entries + image_entries:
        data.extend(struct.pack("<IHBB", *entry))
    struct.pack_into("<8sIHBBIHHII", data, 0, b"BNTX\0\0\0\0",
                     0x40101 if target == b"Ounc" else 0x40000, 0xFEFF,
                     12, 64, strings + 0x1A, 0, strings, reloc, len(data))
    return bytes(data)


BIG = (1024, 1024, 11, 1, 1, 512)
SMALL = (64, 32, 7, 1, 1, 2048)


POOL = (2063, 2100, 12, 1, 1, 512)


def particle(image):
    data = bytearray(4096)
    null = 0xFFFFFFFF
    struct.pack_into("<4s7I", data, 64, b"ESTA", 64, 32, 64, null, 32, 0, 1)
    data[96:100] = b"ESET"
    data.extend(image)
    data.extend(bytes(-len(data) % 16))
    struct.pack_into("<4s7I", data, 128, b"GRTF", len(image), 32, len(data) - 128,
                     null, 4096 - 128, 0, 1)
    struct.pack_into("<4s7I", data, 160, b"GTNT", 16, null, 48, null, 32, 0, 0)
    for tag in (b"PRMA", b"G3PR"):
        data.extend(struct.pack("<4s7I", tag, 0, null, 32, null, null, 0, 0))
    offset = 4096 - len(data) % 4096
    data.extend(struct.pack("<4s7I", b"GRSN", 64, 32, null, null, offset, 0, 0))
    data.extend(bytes(offset - 32))
    data.extend(struct.pack("<4s24xI32s", b"BNSH", 64, b"retained shader"))
    bntx.BNTX_HEADER.pack_into(data, 0, b"VFXB    ", 0x160400, 0xFEFF, 12, 64,
                               32, 0, 64, 0, len(data))
    return data


def model(image):
    data = bytearray(4096)
    data.extend(image)
    data.extend(bytes(-len(data) % 4096))
    reloc = len(data)
    struct.pack_into("<Q", data, 0xB8, 0x188)
    struct.pack_into("<H", data, 0xEC, 1)
    struct.pack_into("<QQ", data, 0x188, 4096, len(image))
    bntx.BLOCK.pack_into(data, 512, b"_STR", 0, reloc - 512)
    data.extend(bntx.RLT_HEADER.pack(b"_RLT", reloc, 5, 0))
    data.extend(bntx.RLT_SECTION.pack(0, 0, 1024, 0, 1))
    data.extend(bntx.RLT_SECTION.pack(0, 1024, 0, 1, 0) * 3)
    data.extend(bntx.RLT_SECTION.pack(0, 4096, reloc - 4096, 1, 1))
    data.extend(bntx.RLT_ENTRY.pack(0xB8, 1, 1, 0))
    data.extend(bntx.RLT_ENTRY.pack(0x188, 1, 1, 0))
    bntx.BNTX_HEADER.pack_into(data, 0, b"FRES    ", 0x90100, 0xFEFF, 12, 0,
                               540, 0, 512, reloc, len(data))
    return data


class EmbeddedTests(unittest.TestCase):
    def test_pool_layout(self):
        offsets = (0, 2662400, 3473408, 3751936, 3825664, 3842048, 3846144,
                   3846656, 3847168, 3847680, 3848192, 3848704)
        for width in (2062, 2063):
            raw = fixture(b"Ounc", ((width, *POOL[1:]),))
            old = bntx.parse_bntx(raw).textures[0]
            self.assertEqual(old.image_size, 3849216)
            self.assertEqual(tuple(x - old.mips[0] for x in old.mips), offsets)
            self.assertEqual(bntx.trim_bntx(raw, 256), (None, 0))
            for cap, cut, shape in ((1050, 1, (1031, 1050, 4)), (525, 2, (515, 525, 4)),
                                    (256, 4, (128, 131, 3))):
                out, n = bntx.trim_bntx(raw, cap, allow_npot=True, verify=True)
                t = bntx.parse_bntx(out).textures[0]
                self.assertEqual((t.width, t.height, t.block_height), shape)
                self.assertEqual((n, len(t.mips)), (1, 12 - cut))
                self.assertEqual(out[t.mips[0]:t.end], raw[old.mips[cut]:old.end])
            bad = bytearray(raw)
            struct.pack_into("<Q", bad, old.mip_table + 8, old.mips[1] + 512)
            self.assertEqual(bntx.trim_bntx(bad, 256, allow_npot=True), (None, 0))

    def test_equal_spans_with_incompatible_gob_height(self):
        raw = bytearray(fixture(b"Ounc", ((1023, 512, 10, 1, 1, 512),)))
        tex = bntx.parse_bntx(raw).textures[0]
        # Both four and eight GOBs divide the 64 rows at level one.
        # The offsets agree but a fresh 511 x 256 surface uses eight GOBs.
        struct.pack_into("<I", raw, tex.offset + 0x34, 2)
        layout = bntx._mip_layout(1023, 512, 10, (4, 4, 8), 2)
        self.assertEqual([size for _, size in layout],
                         [b - a for a, b in zip(tex.mips, (*tex.mips[1:], tex.end))])
        self.assertEqual(bntx.trim_bntx(raw, 511, allow_npot=True), (None, 0))

    def test_containers(self):
        image = fixture(b"Ounc", (POOL, SMALL))
        for build, span in ((particle, bntx._ptcl_span), (model, bntx._bfres_span)):
            raw = build(image)
            self.assertEqual(bntx._trim_embedded(raw, 256, span, False), (None, 0))
            out, n = bntx._trim_embedded(raw, 256, span, True)
            self.assertEqual(n, 1)
            _, start, end, limit = span(out)
            self.assertEqual(out[start:end], bntx.trim_bntx(image, 256, allow_npot=True)[0])
            self.assertEqual((len(raw) - len(out)) % 4096, 0)
            if build is particle:
                self.assertEqual(raw[span(raw)[3]:], out[limit:])
                self.assertEqual(out.index(b"BNSH") % 4096, 0)
            else:
                self.assertEqual(out[limit + 136:], raw[span(raw)[3] + 136:])
                self.assertEqual(bntx._u64(out, 520), limit - 512)

    def test_invalid_container(self):
        image = fixture(b"Ounc", (BIG,))
        for build, span, offsets in (
                (particle, bntx._ptcl_span, (0, 28, 76, 132, 140, 148, 160, -36)),
                (model, bntx._bfres_span, (24, 28, 0xB8, 0xEC, 0x188, 0x190, 520, -8))):
            for offset in offsets:
                with self.subTest(build=build, offset=offset):
                    bad = build(image)
                    bad[offset] ^= 1
                    with self.assertRaises(ValueError):
                        bntx._trim_embedded(bad, 256, span, True)

    def test_exclusions_and_opt_in(self):
        if bntx.zstd is None and bntx.zstandard is None:
            self.skipTest("needs Zstd")
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "root"
            root.mkdir()
            image = fixture(b"Ounc", (POOL,))
            (root / "Gmap_Textures.bntx.zst").write_bytes(bntx._compress(image))
            (root / "omit.bntx").write_bytes(image)
            (root / "effect.ptcl.zst").write_bytes(bntx._compress(particle(image)))
            (root / "model.bfres.zst").write_bytes(bntx._compress(model(image)))
            self.assertEqual(len(bntx._files(root, None)), 2)
            out = Path(temp) / "out"
            args = ["trim-dir", str(root), "--out", str(out), "--max-size", "256",
                    "--allow-npot", "--include-ptcl", "--bfres", "model.bfres.zst",
                    "--exclude-glob", "OM*.bntx", "--verify"]
            self.assertEqual(bntx.main(args), 0)
            self.assertEqual(sorted(p.name for p in out.iterdir()),
                             ["effect.ptcl.zst", "model.bfres.zst"])
            for p in out.iterdir():
                self.assertEqual(bntx.main(["verify", str(p)]), 0)
            with self.assertRaises(ValueError):
                bntx._files(root, None, bfres=[Path("../model.bfres.zst")])


class BntxTests(unittest.TestCase):
    def test_decompression_limit_and_multiple_frames(self):
        if bntx.zstd is None and bntx.zstandard is None:
            self.skipTest("needs a Zstd backend")
        data = bntx._compress(b"a" * 64) + bntx._compress(b"b" * 64)
        self.assertEqual(bntx._decompress(data, 128), b"a" * 64 + b"b" * 64)
        with self.assertRaisesRegex(ValueError, "exceeds"):
            bntx._decompress(data, 127)
        with self.assertRaises(ValueError):
            bntx._decompress(data[:-1], 128)

    def test_bit_exact_slice_and_relocations_for_both_targets(self):
        for target in (b"Ounc", b"NX  "):
            with self.subTest(target=target):
                original = fixture(target, (BIG, SMALL))
                archive = bntx.parse_bntx(original)
                old, old_small = archive.textures
                output, trimmed = bntx.trim_bntx(original, 256, verify=True)
                result = bntx.parse_bntx(output)
                new, new_small = result.textures
                native = fixture(target, ((256, 256, 9, 1, 1, 512),), level_bias=2)
                native_texture = bntx.parse_bntx(native).textures[0]
                self.assertEqual(trimmed, 1)
                self.assertEqual(result.target, target)
                self.assertEqual((new.width, new.height, new.block_height), (256, 256, 3))
                self.assertEqual(len(new.mips), 9)
                self.assertEqual(new.image_size, native_texture.image_size)
                self.assertEqual(tuple(m - new.mips[0] for m in new.mips),
                                 tuple(m - native_texture.mips[0] for m in native_texture.mips))
                self.assertEqual(output[new.mips[0]:new.end], original[old.mips[2]:old.end])
                self.assertEqual(output[new.mips[0]:new.end],
                                 native[native_texture.mips[0]:native_texture.end])
                self.assertEqual(output[new_small.mips[0]:new_small.end],
                                 original[old_small.mips[0]:old_small.end])
                self.assertEqual(new_small.mips[0] % 2048, 0)
                self.assertEqual(result.brtd, archive.brtd)
                self.assertEqual(result.reloc % 0x1000, 0)
                self.assertEqual(struct.unpack_from("<2I", output, 0x18), (result.reloc, len(output)))
                self.assertEqual(struct.unpack_from("<Q", output, result.brtd + 8)[0],
                                 result.reloc - result.brtd)
                self.assertEqual(output[new.mip_table + 72:new.mip_table + 88], bytes(16))
                self.assertEqual(set(result.data_pointers),
                                 {0x30, *range(new.mip_table, new.mip_table + 72, 8),
                                  *range(new_small.mip_table, new_small.mip_table + 56, 8)})

    def test_skip_unsupported_shapes_and_incomplete_chains(self):
        for spec in ((1024, 511, 10, 1, 1, 512), (1024, 1024, 1, 1, 1, 512),
                     (1024, 1024, 2, 1, 1, 512), (512, 512, 10, 5, 1, 512),
                     (512, 512, 10, 5, 2, 512), (512, 512, 10, 3, 6, 512)):
            with self.subTest(spec=spec):
                self.assertEqual(bntx.trim_bntx(fixture(b"Ounc", (spec,)), 256), (None, 0))
        output, _ = bntx.trim_bntx(fixture(b"Ounc", ((512, 4, 10, 1, 1, 512),)), 96)
        tex = bntx.parse_bntx(output).textures[0]
        self.assertEqual((tex.width, tex.height, tex.block_height), (64, 1, 0))

    def test_reject_invalid_structure(self):
        raw = fixture(b"Ounc", (BIG, SMALL))
        archive = bntx.parse_bntx(raw)
        tex, second = archive.textures
        last_entry = len(raw) - 8
        corruptions = (
            (0x1C, "<I", len(raw) - 1, "file size"),
            (archive.brtd + 8, "<Q", 16, "BRTD block"),
            (archive.reloc + 4, "<I", 0, "_RLT header"),
            (archive.reloc + 48, "<I", archive.brtd + 16, "_RLT section 1"),
            (archive.reloc + 56, "<I", 0, "_RLT section 1"),
            (last_entry, "<I", tex.mip_table, "_RLT pointer"),
            (last_entry + 6, "<B", len(second.mips) - 1, "missing _RLT pointers"),
            (tex.mip_table + 8, "<Q", tex.mips[0], "invalid mip offsets"),
            (tex.mip_table + 8, "<Q", tex.mips[1] + 1, "unaligned block-linear mip"),
            (second.offset + 0x50, "<I", len(raw), "out-of-range BRTD images"),
        )
        for pos, fmt, value, message in corruptions:
            with self.subTest(pos=pos, message=message):
                bad = bytearray(raw)
                struct.pack_into(fmt, bad, pos, value)
                with self.assertRaisesRegex(ValueError, message):
                    bntx.parse_bntx(bad)

    def test_zstd_round_trip_and_override_cli(self):
        if bntx.zstd is None and bntx.zstandard is None:
            self.skipTest("needs a Zstd backend")
        self._override_case(compressed=True)

    def test_mocked_backports_zstd_round_trip(self):
        backend = ModuleType("backports.zstd")
        backend.ZstdError = zlib.error
        backend.compress = lambda data: struct.pack("<I", len(data)) + zlib.compress(data)
        backend.decompress = lambda data: zlib.decompress(data[4:])
        backend.ZstdFile = lambda file, mode: BytesIO(backend.decompress(file.read()))
        backend.get_frame_info = lambda data: SimpleNamespace(
            decompressed_size=struct.unpack_from("<I", data)[0])
        self._backports_round_trip(backend)

    def test_real_backports_zstd_round_trip(self):
        try:
            from backports import zstd
        except ImportError:
            self.skipTest("needs backports.zstd")
        self._backports_round_trip(zstd)

    def _backports_round_trip(self, backend):
        backports = ModuleType("backports")
        backports.zstd = backend
        with patch.dict(sys.modules, {"compression": None, "zstandard": None,
                                      "backports": backports, "backports.zstd": backend}):
            tool = runpy.run_path(str(HOST / "o2n_bntx_trim.py"))
        self.assertIs(tool["zstd"], backend)
        self.assertIsNone(tool["zstandard"])

        raw = fixture(b"Ounc", (BIG,))
        encoded = backend.compress(raw)
        self.assertEqual(tool["_decompress"](encoded, len(raw)), raw)
        with self.assertRaisesRegex(ValueError, "exceeds"):
            tool["_decompress"](encoded, len(raw) - 1)

        with tempfile.TemporaryDirectory() as temp:
            root, out = (Path(temp) / name for name in ("romfs", "override"))
            root.mkdir()
            name = "texture.bntx.zst"
            (root / name).write_bytes(encoded)
            self.assertEqual(tool["main"](["trim-dir", str(root), "--out", str(out),
                                           "--max-size", "256", "--verify"]), 0)
            replacement = (out / name).read_bytes()
        expected, _ = bntx.trim_bntx(raw, 256, verify=True)
        self.assertEqual(backend.decompress(replacement), expected)
        self.assertEqual(backend.get_frame_info(replacement).decompressed_size, len(expected))

    def test_plain_bntx_override_cli(self):
        self._override_case(compressed=False)

    def _override_case(self, compressed):
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            root, override, image = (work / name for name in ("romfs", "override", "image"))
            (root / "Map").mkdir(parents=True)
            name = "texture.bntx.zst" if compressed else "texture.bntx"
            source = root / "Map" / name
            raw = fixture(b"Ounc", (BIG,))
            encoded = bntx._compress(raw) if compressed else raw
            source.write_bytes(encoded)
            (root / "Map" / "unchanged.bntx").write_bytes(fixture(b"NX  ", (SMALL,)))
            (root / "root.txt").write_text("base", encoding="utf-8")
            cmd = [sys.executable, "-I", "-B", str(HOST / "o2n_bntx_trim.py"),
                   "trim-dir", str(root), "--out", str(override), "--max-size", "256",
                   "--sub", "Map", "--workers", "2", "--verify"]
            subprocess.run([*cmd, "--dry-run"], check=True, capture_output=True)
            self.assertFalse(override.exists())
            broken = root / "Map" / "broken.bntx"
            broken.write_bytes(b"BNTX")
            result = subprocess.run(cmd, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b"broken.bntx", result.stderr)
            self.assertFalse(override.exists())
            broken.unlink()
            subprocess.run(cmd, check=True, capture_output=True)
            self.assertEqual(sorted(p.name for p in (override / "Map").iterdir()), [name])
            replacement_path = override / "Map" / name
            subprocess.run([*cmd[:4], "verify", str(replacement_path)], check=True, capture_output=True)
            replacement = replacement_path.read_bytes()
            rebuilt = bntx._decompress(replacement) if compressed else replacement
            if compressed and bntx.zstd is not None:
                self.assertEqual(bntx.zstd.get_frame_info(replacement).decompressed_size, len(rebuilt))
            self.assertLess(len(replacement), len(encoded))
            self.assertEqual(bntx.parse_bntx(rebuilt).textures[0].width, 256)
            self.assertEqual(source.read_bytes(), encoded)

            lower = work / "lower"
            (lower / "Map").mkdir(parents=True)
            (lower / "Map" / name).write_bytes(b"lower priority")
            (lower / "missing.txt").write_bytes(b"override-only files are ignored")
            pack_cmd = [sys.executable, "-I", "-B", str(HOST / "o2n_romfs_pack.py"),
                        str(root), str(image), "--chunk-size", "16384", "--override", str(lower),
                        "--override", str(override)]
            subprocess.run(pack_cmd, check=True, capture_output=True)
            manifest = romfs.parse_manifest((image / romfs.MANIFEST).read_bytes())
            blob = b"".join((image / name).read_bytes() for name, _ in manifest.chunks())
            header = struct.unpack_from("<10Q", blob)
            off, size = header[7:9]
            extracted = {}
            for _ in range(3):
                _, _, start, length, _, name_len = struct.unpack_from("<IIQQII", blob, off)
                basename = blob[off + 0x20:off + 0x20 + name_len].decode()
                extracted[basename] = blob[0x200 + start:0x200 + start + length]
                off += (0x20 + name_len + 3) & -4
            self.assertEqual(off, header[7] + size)
            self.assertEqual(extracted[name], replacement)
            self.assertEqual(extracted["root.txt"], b"base")
            self.assertEqual(extracted["unchanged.bntx"], (root / "Map/unchanged.bntx").read_bytes())
            subprocess.run(pack_cmd, check=True, capture_output=True)
            self.assertEqual(romfs.parse_manifest((image / romfs.MANIFEST).read_bytes()), manifest)
            subprocess.run(pack_cmd[:-2], check=True, capture_output=True)
            self.assertNotEqual(romfs.parse_manifest((image / romfs.MANIFEST).read_bytes()), manifest)


if __name__ == "__main__":
    unittest.main()
