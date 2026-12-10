"""BNTX mip slicing, relocation validation and sparse RomFS overrides."""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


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


class BntxTests(unittest.TestCase):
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
            self.skipTest("needs compression.zstd or zstandard")
        self._override_case(compressed=True)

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
