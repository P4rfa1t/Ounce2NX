import concurrent.futures as cf
import contextlib
import hashlib
import io
from pathlib import Path
import pickle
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


TEST_KEY = bytes(range(32))
MISSING_KEY = sx.UE_AES_ERROR + "set ue_aes_key_file in local.ini (--ue-aes-key-file for the extractor)"


class PakMember(NamedTuple):
    name: str
    data: bytes
    flags: int = 0xe0000000
    encoded_offset: int | None = None
    offset: int | None = None
    block_size: int = 128


class ShaderEntry(NamedTuple):
    data: bytes
    unpacked: int | None = None
    offset: int | None = None


def fstring(value, wide=False):
    encoding, width = ("utf-16-le", -2) if wide else ("utf-8", 1)
    data = (value + "\0").encode(encoding)
    return struct.pack("<i", len(data) // width) + data


def seal(data):
    padded = data.ljust((len(data) + 15) & ~15, b"\0")
    with sx.Aes(TEST_KEY) as aes:
        return padded, aes.crypt(padded, decrypt=False)


def pak(*members, version=11, encrypted=False, has_hash=True, has_directory=True):
    data, encoded = bytearray(), bytearray()
    directories = bytearray(struct.pack("<I", 2) + fstring("/Empty/") + struct.pack("<I", 0))
    directories += fstring("/Shaders/", wide=True) + struct.pack("<I", len(members))
    for name, payload, flags, encoded_offset, offset, block_size in members:
        off = len(data) if offset is None else offset
        directories += fstring(name, wide=not name.isascii())
        directories += struct.pack("<i", len(encoded) if encoded_offset is None else encoded_offset)
        compression = (flags >> 23) & 0x3f
        encrypted_entry = bool(flags & 0x400000)
        if compression in (1, 3):
            compress = zlib.compress if compression == 1 else sx._zstd.compress
            blocks = [compress(payload[i:i + block_size]) for i in range(0, len(payload), block_size)]
        elif compression:
            blocks = [payload]
        else:
            blocks = []
        if compression:
            flags |= (len(blocks) << 6) | 0x3f
        encoded += struct.pack("<I", flags)
        if compression:
            encoded += struct.pack("<I", block_size)
        encoded += struct.pack("<I" if flags & 0x80000000 else "<Q", off)
        encoded += struct.pack("<I" if flags & 0x40000000 else "<Q", len(payload))
        stored = sum(map(len, blocks)) if compression else len(payload)
        data += struct.pack("<QQQI20s", 0, stored, len(payload), compression, b"E" * 20)
        if compression:
            encoded += struct.pack("<I" if flags & 0x20000000 else "<Q", stored)
            data += struct.pack("<I", len(blocks))
            start = 0x35 + 4 + 16 * len(blocks)
            stored_blocks = []
            for block in blocks:
                stored_block = seal(block)[1] if encrypted_entry else block
                data += struct.pack("<QQ", start, start + len(block))
                start += len(stored_block)
                stored_blocks.append(stored_block)
            if len(blocks) > 1 or encrypted_entry:
                encoded += b"".join(struct.pack("<I", len(block)) for block in blocks)
            stored_payload = b"".join(stored_blocks)
        else:
            stored_payload = seal(payload)[1] if encrypted_entry else payload
        data += struct.pack("<BI", encrypted_entry, block_size if compression else 0)
        data += stored_payload
    hash_off = len(data)
    path_hash = struct.pack("<I", 0)
    if has_hash:
        path_hash, stored_hash = seal(path_hash) if encrypted else (path_hash, path_hash)
        data += stored_hash
    directory_off = len(data)
    directories, stored_directory = seal(directories) if encrypted else (directories, directories)
    data += stored_directory
    index_off = len(data)
    index = fstring("../../../Test/", wide=True)
    index += struct.pack("<IQI", len(members), 123, has_hash)
    if has_hash:
        index += struct.pack("<QQ20s", hash_off, len(path_hash), hashlib.sha1(path_hash).digest())
    index += struct.pack("<I", has_directory)
    if has_directory:
        index += struct.pack("<QQ20sI", directory_off, len(directories), hashlib.sha1(directories).digest(),
                             len(encoded))
        index += encoded + struct.pack("<I", 0)
    index, stored_index = seal(index) if encrypted else (index, index)
    footer = (bytes(16) + bytes([encrypted])
              + struct.pack("<IIQQ20s", 0x5a6f12e1, version, index_off, len(index), hashlib.sha1(index).digest())
              + b"Zlib".ljust(32, b"\0") + b"Oodle".ljust(32, b"\0")
              + b"Zstd".ljust(32, b"\0") + bytes(64))
    return bytes(data + stored_index + footer)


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


def inline_row(entry, frequency):
    data, raw_size, _ = entry
    return (hashlib.sha1(data).digest() + struct.pack("<I", len(data)) + data +
            struct.pack("<IB", len(data) if raw_size is None else raw_size, frequency))


def iostore(export, other, block_size=128):
    # Offsets are big endian and begin partway through the first block.
    prefix = b"header"
    logical = prefix + export
    second = (len(logical) + block_size - 1) // block_size * block_size
    logical = logical.ljust(second, b"\0") + other
    ids = bytes(11) + b"\x02" + bytes(11) + b"\x03"
    offsets = b"".join(n.to_bytes(5, "big") for n in (len(prefix), len(export), second, len(other)))
    ucas, blocks = bytearray(), bytearray()
    for i in range(0, len(logical), block_size):
        raw = logical[i:i + block_size]
        method = int(i > 0)
        stored = zlib.compress(raw) if method else raw
        blocks += (len(ucas).to_bytes(5, "little") + len(stored).to_bytes(3, "little") +
                   len(raw).to_bytes(3, "little") + bytes([method]))
        ucas += seal(stored)[1]
    _, directory = seal(fstring("../../../Test/") + struct.pack("<III", 0, 0, 0))
    header = sx.IOSTORE_HEADER.pack(sx.IOSTORE_MAGIC, 3, 144, 2, len(blocks) // 12, 12,
                                    1, 32, block_size, len(directory), 1, 0, bytes(16), 0x0b, (1 << 64) - 1)
    toc = header.ljust(144, b"\0") + ids + offsets + blocks + b"Zlib".ljust(32, b"\0") + directory
    return toc, ucas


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
    def scan(self, archive, key=None):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "test.PAK"
            path.write_bytes(archive)
            part = Path(tmp) / "part.bin"
            key_file = Path(tmp) / "fixture.keys" if key is not None else None
            if key_file is not None:
                key_file.write_bytes(key)
            found = sx.Found(part)
            try:
                sx.scan_one(path, "/test.PAK", len(archive), found, key_file)
            finally:
                found.close()
            return found, part.read_bytes() if part.exists() else b""

    def test_native_aes_known_answer_and_local_key_file(self):
        plain = bytes.fromhex("00112233445566778899aabbccddeeff")
        cipher = bytes.fromhex("8ea2b7ca516745bfeafc49904b496089")
        with sx.Aes(TEST_KEY) as aes:
            self.assertEqual(aes.crypt(cipher * 2), plain * 2)
            self.assertEqual(aes.crypt(plain, decrypt=False), cipher)
            self.assertEqual(aes.crypt(cipher), plain)
        with tempfile.TemporaryDirectory() as tmp:
            ini = Path(tmp) / "local.ini"
            key_path = Path(tmp) / "fixture.keys"
            ini.write_text("# profile\nue_aes_key_file = fixture.keys # synthetic only\n", encoding="utf-8")
            key_path.write_text("0x" + TEST_KEY.hex() + "\n", encoding="ascii")
            self.assertEqual(sx.read_key(sx.key_file_from_ini(ini)), TEST_KEY)
            key_path.write_bytes(b"invalid")
            with self.assertRaisesRegex(ValueError, "32 raw bytes or 64 hex digits"):
                sx.read_key(key_path)

    def test_runtime_capture_round_trip_and_validation(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            ctl, code = shader("vs", 45)
            key = sx.shader_key(ctl, code)
            path = folder / f"shader-{key}.nvn2"
            path.write_bytes(ctl + code)
            out = folder / "recovered"
            with contextlib.redirect_stdout(io.StringIO()):
                sx.import_captures(folder, out)
            self.assertEqual((out / "parts/0.bin").read_bytes(), ctl + code)
            self.assertIn(key + "\tvs\t0.bin\t0\t88\t8", (out / "shaders.tsv").read_text())
            with self.assertRaises(FileExistsError):
                sx.import_captures(folder, out)
            with self.assertRaisesRegex(ValueError, "key mismatch"):
                sx.read_capture(path, "0" * 16)
            path.write_bytes(ctl + code[:-1])
            with self.assertRaisesRegex(ValueError, "lengths"):
                sx.read_capture(path, key)
            ctl, code = shader("cs", 46)
            path.write_bytes(ctl + code)
            with self.assertRaisesRegex(ValueError, "compute header"):
                sx.read_capture(path, sx.shader_key(ctl, code))

    def test_compound_ray_record_does_not_hide_following_graphics(self):
        control, _ = shader("cs", 50)
        ray = inline_row(ShaderEntry(b"LSLGS1" + control * 2), 7)
        ps = shader("ps", 51)
        data = ray + inline_row(ShaderEntry(lslgs("ps", ps)), 3)
        found, part = self.scan(pak(PakMember("GlobalShaderCache.bin", data)))
        self.assertEqual(part, b"".join(ps))
        self.assertEqual(found.skipped, {"Unreal shader frequency 7 (ray miss, unsupported)": 1})

    def test_encrypted_v11_global_cache_inline_rows(self):
        vs, ps, ray = shader("vs", 32), shader("ps", 33), shader("cs", 34)
        vs_row = inline_row(compressed(lslgs("vs", vs)), 0)
        ps_row = inline_row(ShaderEntry(lslgs("ps", ps)), 3)
        ray_row = inline_row(compressed(lslgs("cs", ray)), 8)
        data = struct.pack("<I", 1) + vs_row + struct.pack("<I", 2) + ps_row + ray_row
        for flags in (0xe0400000, 0xe0c00000, 0xe1c00000):
            if flags == 0xe1c00000 and sx._zstd is None:
                continue
            with self.subTest(flags=flags):
                archive = pak(PakMember("Engine/GlobalShaderCache-Test.bin", data, flags), encrypted=True)
                found, part = self.scan(archive, TEST_KEY)
                self.assertEqual(part, b"".join(vs + ps))
                self.assertEqual(found.skipped, {"Unreal shader frequency 8 (ray hit group, unsupported)": 1})
                missing, part = self.scan(archive)
                self.assertEqual((missing.skipped, part), ({MISSING_KEY: 1}, b""))
                wrong, part = self.scan(archive, bytes(32))
                self.assertEqual(part, b"")
                self.assertEqual(wrong.skipped, {
                    sx.UE_AES_ERROR + "PAK primary index SHA-1 mismatch. Check the key and dump.": 1})
        archive = pak(PakMember("inline.ushaderbytecode", data))
        found, part = self.scan(archive)
        self.assertEqual(part, b"".join(vs + ps))

    def test_encrypted_secondary_index_hashes(self):
        raw = lslgs("vs", shader("vs", 42))
        archive = pak(PakMember("GlobalShaderCache.bin", inline_row(ShaderEntry(raw), 0)), encrypted=True)
        magic = sx.ue_pak_magic(archive)
        primary, size = struct.unpack_from("<QQ", archive, magic + 8)
        with sx.Aes(TEST_KEY) as aes:
            index = aes.crypt(archive[primary:primary + size])
        path_hash = len(fstring("../../../Test/", wide=True)) + 16
        for field, section in ((path_hash, "path-hash"), (path_hash + 40, "directory")):
            with self.subTest(section=section):
                offset = struct.unpack_from("<Q", index, field)[0]
                damaged = bytearray(archive)
                damaged[offset] ^= 1
                found, part = self.scan(damaged, TEST_KEY)
                self.assertEqual(part, b"")
                self.assertEqual(found.skipped, {
                    sx.UE_AES_ERROR + "PAK %s index SHA-1 mismatch. Check the key and dump." % section: 1})

    def test_missing_oodle_is_not_reported_as_a_key_error(self):
        archive = pak(PakMember("GlobalShaderCache.bin", bytes(500), 0xe0c00000))
        archive = archive[:-160] + b"Oodle".ljust(32, b"\0") + archive[-128:]
        sx.ooz_decoder.cache_clear()
        with mock.patch("ctypes.CDLL", side_effect=OSError):
            with self.assertRaises(sx.MissingOodle) as error:
                sx.ooz_decoder()
        with mock.patch.object(sx, "ooz_decoder", side_effect=error.exception):
            found, _ = self.scan(archive, TEST_KEY)
        self.assertTrue(str(error.exception).startswith("Unreal Oodle:"))
        self.assertEqual(found.skipped, {str(error.exception): 1})

    def test_native_oodle_stored_blocks(self):
        # Oodle's copy flag allows a real stream with entirely synthetic bytes.
        lib = "o2n_ooz.dll" if sys.platform == "win32" else "libo2n_ooz.so"
        if not (SHADERS.parents[1] / "external/bin" / lib).exists():
            self.skipTest("optional Oodle decoder is not built")
        for codec in (6, 10):
            self.assertEqual(sx.ue_inflate(bytes([0xcc, codec]) + b"fixture", "oodle", 7), b"fixture")
        with self.assertRaisesRegex(ValueError, "invalid Unreal Oodle"):
            sx.ue_inflate(b"\xcc\x06short", "oodle", 7)

    def test_method_one_uses_footer_and_streams_assets(self):
        vs, ps = shader("vs", 123), shader("ps", 124)
        archive = pak(PakMember("a.ushaderbytecode", shader_archive(ShaderEntry(lslgs("vs", vs))),
                                0xe0800000, block_size=51),
                      PakMember("b.uasset", inline_row(ShaderEntry(lslgs("ps", ps)), 3),
                                0xe0800000, block_size=27))
        # Stand in for the optional native library with synthetic Zlib blocks.
        def decode(src, length, dst, size):
            self.assertEqual(length, len(src))
            dst.raw = zlib.decompress(src)
            return len(dst.raw)

        with mock.patch.object(sx, "ooz_decoder", return_value=decode) as decoder:
            found, part = self.scan(archive[:-160] + b"Oodle".ljust(32, b"\0") + archive[-128:])
            self.assertGreater(decoder.call_count, 2)
        self.assertEqual(part, b"".join(vs + ps))
        self.assertEqual(found.skipped, {})
        with mock.patch.object(sx, "ooz_decoder", return_value=lambda *args: 0):
            with self.assertRaisesRegex(ValueError, "invalid Unreal Oodle"):
                sx.ue_inflate(b"invalid", "oodle", 12)

    def test_iostore_shader_groups(self):
        vs, ps = shader("vs", 25), shader("ps", 26)
        first = lslgs("vs", vs)[8:]
        raw = first + lslgs("ps", ps)[8:]
        group = zlib.compress(raw)
        group_id = b"G" * 11 + b"\x09"
        library = (struct.pack("<III", 1, 0, 2) + bytes(40) + struct.pack("<I", 1) + group_id
                   + struct.pack("<IIQQ", 0, 2, 0, (len(first) << 34) | 3)
                   + struct.pack("<5I", 1, 0, 2, len(raw), len(group))
                   + struct.pack("<3I", 2, 0, 1))
        # Reuse encrypted, mixed stored/Zlib blocks with the library across blocks.
        toc, ucas = iostore(library, group, 64)
        for version, width in ((7, 33), (8, 24)):
            header = bytearray(toc[:144])
            header[16] = version
            struct.pack_into("<I", header, 84, 2)
            struct.pack_into("<I", header, 96, 1)
            blob = (header + bytes(11) + b"\x08" + group_id + toc[168:188]
                    + struct.pack("<3I", 1, 2, 0) + toc[188:] + bytes(2 * width))
            parsed = sx.iostore_toc(blob)
            self.assertEqual(parsed.blocks_at, 200)
            self.assertEqual(parsed.methods, ("", "zlib"))
            self.assertEqual(parsed.directory_at + parsed.directory_size + 2 * width, len(blob))
            with self.assertRaisesRegex(ValueError, "truncated"):
                sx.iostore_toc(blob[:-1])
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "test.utoc"
                path.write_bytes(blob)
                path.with_suffix(".ucas").write_bytes(ucas)
                key = Path(tmp) / "key"
                key.write_bytes(TEST_KEY)
                found = sx.Found(Path(tmp) / "part")
                original = sx.ue_inflate

                def inflate(data, method, size):
                    return original(data, "zlib" if method == "oodle" else method, size)

                with mock.patch.object(sx, "ue_inflate", side_effect=inflate):
                    sx.iostore_shaders(path, "test", [path.with_suffix(".ucas")], found, key)
                found.close()
                self.assertEqual(found.skipped, {})
                self.assertEqual(set(found.index), {sx.shader_key(*vs), sx.shader_key(*ps)})
        with self.assertRaisesRegex(ValueError, "mismatched"):
            sx.iostore_library(library, {}, None, "test", None)
        with self.assertRaisesRegex(ValueError, "shader index"):
            with mock.patch.object(sx, "ue_inflate", return_value=raw):
                sx.iostore_library(library[:-4] + struct.pack("<I", 2),
                                   {group_id: (0, len(group), 1)}, lambda _: [group], "test", None)

    def test_iostore_streams_only_type_two_and_pairs_once(self):
        vs, cs, ignored = shader("vs", 43), shader("cs", 44), shader("ps", 45)
        row = inline_row(compressed(lslgs("vs", vs)), 0)
        fake = b"\xffLSLGS" + bytes(18)
        export = bytes(100) + row + fake + inline_row(ShaderEntry(lslgs("cs", cs)), 5) + row
        other = inline_row(ShaderEntry(lslgs("ps", ignored)), 3) + bnsh(ignored)
        toc, ucas = iostore(export, other)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            romfs, exefs = root / "romfs", root / "exefs"
            romfs.mkdir()
            exefs.mkdir()
            (romfs / "test.UTOC").write_bytes(toc)
            (romfs / "test.ucas").write_bytes(ucas)
            (exefs / "main").write_bytes(b"NSO0" + bytes(0xfc))
            key_path = root / "fixture.keys"
            key_path.write_bytes(TEST_KEY)
            with mock.patch.object(sx, "INLINE_WINDOW", 64):
                files = sx.romfs_files(romfs)
                jobs = list(sx.romfs_jobs(files, (), 1, {}))
                self.assertEqual(len(jobs), 1)
                self.assertEqual(len(jobs[0].companions), 1)
                self.assertEqual(Path(jobs[0].companions[0]).read_bytes(), ucas)
                for name, key, expected in (("ok", key_path, None), ("missing", None, MISSING_KEY),
                                            ("wrong", root / "wrong.keys",
                                             sx.UE_AES_ERROR + "invalid IoStore directory. Check the key and dump.")):
                    with self.subTest(name=name):
                        (root / "wrong.keys").write_bytes(bytes(32))
                        part = root / name
                        records, _, _ = sx.scan_task(sx.ScanTask(tuple(jobs), part, len(ucas)), (), key)
                        _, _, index, skipped = records[0]
                        if expected is None:
                            self.assertEqual(part.read_bytes(), b"".join(vs + cs))
                            self.assertEqual(set(index), {sx.shader_key(*vs), sx.shader_key(*cs)})
                            self.assertEqual(skipped, {})
                        else:
                            self.assertEqual((index, skipped), ({}, {expected: 1}))
                argv = ["o2n_shextract.py", "-j", "1", "--ue-aes-key-file", str(key_path),
                        str(exefs), str(romfs), str(root / "extract")]
                with mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()), \
                        mock.patch.object(sx.cf, "ProcessPoolExecutor", cf.ThreadPoolExecutor):
                    sx.main()
                rows = (root / "extract/shaders.tsv").read_text().splitlines()
                self.assertEqual(len(rows), 3)
                self.assertTrue(all(".UTOC#export[0]@" in row for row in rows[1:]))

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

    def test_unreadable_pak_falls_back_except_on_aes_error(self):
        pair = shader("cs", 0)
        member = PakMember("test.ushaderbytecode", shader_archive(ShaderEntry(bnsh(pair))))
        for options, reason in (({"encrypted": True}, MISSING_KEY),
                                ({"version": 7}, "unsupported Unreal pak version 7"),
                                ({"version": 12}, "unsupported Unreal pak version 12"),
                                ({"has_directory": False}, "Unreal pak has no directory index")):
            with self.subTest(options=options):
                found, part = self.scan(pak(member, **options))
                self.assertEqual(found.skipped, {reason: 1})
                if options.get("encrypted"):
                    self.assertEqual((found.index, part), ({}, b""))
                else:
                    self.assertEqual(set(found.index), {sx.shader_key(*pair)})
                    self.assertEqual(part, b"".join(pair))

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
                      PakMember("unknown.ushaderbytecode", valid, 0x02000000),
                      PakMember("v1.ushaderbytecode", shader_archive(version=1)),
                      PakMember("truncated.ushaderbytecode", valid[:50]),
                      PakMember("bad-toc.ushaderbytecode", valid, encoded_offset=0x7fffffff),
                      PakMember("outside.ushaderbytecode", valid, offset=1 << 40, flags=0),
                      PakMember("good.ushaderbytecode", valid))
        found, part = self.scan(archive)
        self.assertEqual(found.skipped, {MISSING_KEY: 1,
                                         "unsupported Unreal pak shader archive compression 4": 1,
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
        for modified in (archive, bad_directory):
            modified[magic + 24:magic + 44] = hashlib.sha1(modified[index:magic - 17]).digest()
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
            self.assertIn("1 " + MISSING_KEY, (root / "3/summary.txt").read_text())


if __name__ == "__main__":
    unittest.main()
