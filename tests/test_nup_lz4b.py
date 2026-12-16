import contextlib
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import uuid


ROOT = Path(__file__).resolve().parents[1]


def load(relative_path):
    path = ROOT / relative_path
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


nup = load("tools/host/o2n_nup.py")
engine = load("tools/engine/o2n_engine.py")
PROGRAM_ID = 0x1234
NPDM_TAIL = struct.pack("<I12x4s12xQ", 0x80, b"ACI0", PROGRAM_ID)
NPDM = b"META" + bytes(108) + NPDM_TAIL
NPDM_BLOCK = b"\x5fMETA\0\x01\0\x58\xf0\x19" + NPDM_TAIL
LONG_MATCH = b"\x1fA\x01\0\xff\xe8\x50tail!"  # Distance 1, 506 match bytes.
RAW_BLOCK = bytes(range(256)) * 2
SHORT_MATCH = b"\x34abc\x03\0\x50tail!"  # Distance 3, 8 match bytes.
ASSET = b"A" * 507 + b"tail!" + RAW_BLOCK + b"abcabcabcabtail!"


def lz4b(shift, *blocks):
    offsets = [16 + 8 * (len(blocks) + 1)]
    for block in blocks:
        offsets.append(offsets[-1] + len(block))
    return (struct.pack("<4sIII", b"LZ4B", shift, len(blocks), 0) +
            struct.pack("<" + "Q" * len(offsets), *offsets) + b"".join(blocks))


ASSET_EXTENT = lz4b(9, LONG_MATCH, RAW_BLOCK, SHORT_MATCH)
BACKENDS = [("fallback", None)]
if nup.lz4_block is not None:
    BACKENDS.append(("native", nup.lz4_block))


def write_nup(path, *, asset_extent=ASSET_EXTENT, asset_codec=nup.CODEC_LZ4B, cflags=0,
              asset_sha=None):
    pool = b"exefs\0romfs\0main.npdm\0asset.bin\0"
    pkg = nup.PKG.pack(PROGRAM_ID, 0, 1, 2, 0, nup.BASE, 0, 0, 0, 0, 0)
    dirs = b"".join(nup.DIR.pack(pool.index(name), len(name), first, count, 0)
                    for name, first, count in ((b"", 0, 2), (b"exefs", 2, 1), (b"romfs", 3, 1)))
    slots = struct.pack("<4I", 1, 2, 3, 4)
    pool_off = nup.TOC.size + len(pkg) + len(dirs) + 2 * nup.FILE.size + len(slots)
    toc_size = pool_off + len(pool)
    blob_off = (nup.SUPER.size + toc_size + 15) & ~15
    files, blob = [], bytearray()
    for name, data, extent, codec, flags, sha in (
        (b"main.npdm", NPDM, lz4b(8, NPDM_BLOCK), nup.CODEC_LZ4B, 0, None),
        (b"asset.bin", ASSET, asset_extent, asset_codec, cflags, asset_sha),
    ):
        blob.extend(bytes(-len(blob) % 16))
        files.append(nup.FILE.pack(pool.index(name), len(name), len(data), blob_off + len(blob),
                                   len(extent), sha or hashlib.sha256(data).digest(), codec, flags, 0))
        blob.extend(extent)
    toc = (nup.TOC.pack(b"TOC\x01", 1, 3, 2, pool_off, len(pool), 0) + pkg + dirs +
           b"".join(files) + slots + pool)
    header = nup.SUPER.pack(b"NUP\x01", nup.SUPER.size, 0, nup.SUPER.size, toc_size,
                            hashlib.sha256(toc).digest(), blob_off, blob_off + len(blob),
                            1, 0, bytes(16), bytes(32))
    path.write_bytes(header + toc + bytes(blob_off - len(header) - len(toc)) + blob)


class NupLz4bTests(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.gettempdir()) / f"o2n-nup-test-{uuid.uuid4().hex}"
        # Keep inherited permissions on Windows so sandboxed subprocesses can open the fixtures.
        self.folder.mkdir(mode=0o755)
        self.addCleanup(shutil.rmtree, self.folder)
        self.path = self.folder / "sample.nup"
        env = patch.dict(os.environ, O2N_NUP=str(ROOT / "tools/host/o2n_nup.py"))
        env.start()
        self.addCleanup(env.stop)

    def run_cli(self, *args):
        with contextlib.redirect_stdout(io.StringIO()) as output:
            result = nup.main([*map(str, args), "--json"])
        self.assertEqual(result, 0, output.getvalue())
        return json.loads(output.getvalue().splitlines()[-1])

    def test_info_and_extract(self):
        write_nup(self.path)
        for name, backend in BACKENDS:
            with self.subTest(backend=name), patch.object(nup, "lz4_block", backend), \
                    patch.object(nup, "zstd", None):
                with nup.Nup(self.path) as package:
                    self.assertEqual(package.packages[0].npdm(), NPDM)
                    output, ticks = io.BytesIO(), []
                    self.assertEqual(package.copy(1, output, ticks.append), len(ASSET))
                    self.assertEqual(output.getvalue(), ASSET)
                    self.assertEqual(ticks, [512, 1024, len(ASSET)])
                info = self.run_cli("info", self.path)
                self.assertFalse(info["zstd"])
                self.assertEqual(info["packages"][0]["program_id"], f"{PROGRAM_ID:016x}")
                destination = self.folder / name
                self.assertEqual(self.run_cli("extract", self.path, destination)["written"], 2)
                self.assertEqual((destination / "base/exefs/main.npdm").read_bytes(), NPDM)
                self.assertEqual((destination / "base/romfs/asset.bin").read_bytes(), ASSET)

        info = engine.cmd_nup_info([str(self.path)])
        self.assertEqual(info["packages"][0]["program_id"], f"{PROGRAM_ID:016x}")

    def test_raw_lz4_blocks(self):
        data = b"x" * 300
        self.assertEqual(nup._lz4_decompress_block(b"\xf0\xff\x1e" + data, len(data)), data)
        malformed = (
            (b"", 0), (b"\xf0\xff", 300), (b"\x40ab", 4), (b"\x20ab", 1),
            (b"\x10a", 2), (b"\x10a\x01", 5), (b"\x10a\0\0", 5),
            (b"\x10a\x02\0", 5), (b"\x1fa\x01\0\xff", 300),
            (b"\x10a\x01\0", 4), (b"\x10a\x01\0", 5),
        )
        for block, size in malformed:
            with self.subTest(block=block, size=size):
                with self.assertRaises(nup.Error) as err:
                    nup._lz4_decompress_block(block, size)
                self.assertEqual(err.exception.code, "bad_nup")

    def test_damaged_extent(self):
        def field(fmt, offset, value):
            extent = bytearray(ASSET_EXTENT)
            struct.pack_into(fmt, extent, offset, value)
            return extent

        cases = {
            "short header": ASSET_EXTENT[:15], "magic": field("<4s", 0, b"FAIL"),
            "shift zero": field("<I", 4, 0), "shift too large": field("<I", 4, 25),
            "count": field("<I", 8, 2), "flags": field("<I", 12, 1),
            "short table": ASSET_EXTENT[:47], "first offset": field("<Q", 16, 49),
            "last offset": field("<Q", 40, len(ASSET_EXTENT) - 1),
            "equal offsets": field("<Q", 24, 48),
            "offset past end": field("<Q", 24, len(ASSET_EXTENT) + 1),
            "oversized block": lz4b(9, LONG_MATCH, RAW_BLOCK, bytes(17)),
            "bad block": lz4b(9, b"\x10A\0\0", RAW_BLOCK, SHORT_MATCH),
            "short output": lz4b(9, b"\x50short", RAW_BLOCK, SHORT_MATCH),
            "SHA-256": ASSET_EXTENT,
        }
        for name, backend in BACKENDS:
            for case, extent in cases.items():
                with self.subTest(backend=name, case=case), patch.object(nup, "lz4_block", backend):
                    write_nup(self.path, asset_extent=extent,
                              asset_sha=bytes(32) if case == "SHA-256" else None)
                    with nup.Nup(self.path) as package, self.assertRaises(nup.Error) as err:
                        package.read(1)
                    self.assertEqual(err.exception.code, "bad_nup")

    def test_unsupported_codec_and_flags(self):
        for codec, flags, message in ((3, 0, "uses codec 3"),
                                      (nup.CODEC_LZ4B, 1, "unsupported codec flags 1")):
            with self.subTest(codec=codec, flags=flags):
                write_nup(self.path, asset_codec=codec, cflags=flags)
                with self.assertRaisesRegex(nup.Error, message) as err:
                    with nup.Nup(self.path):
                        pass
                self.assertEqual(err.exception.code, "unsupported_codec")
                with self.assertRaisesRegex(engine.Failure, message) as err:
                    engine.cmd_nup_info([str(self.path)])
                self.assertEqual(err.exception.code, "unsupported_codec")
                self.assertEqual(err.exception.fix, engine.NUP_FIX["unsupported_codec"])
                self.assertNotIn("damaged", err.exception.fix.lower())

    def test_zstd_only_required_for_zstd(self):
        write_nup(self.path, asset_codec=nup.CODEC_ZSTD)
        with patch.object(nup, "zstd", None), nup.Nup(self.path) as package:
            self.assertEqual(package.packages[0].npdm(), NPDM)
            with self.assertRaises(nup.Error) as err:
                package.read(1)
            self.assertEqual(err.exception.code, "no_zstd")

        with patch.object(engine, "nup_python", return_value=sys.executable) as python:
            engine.nup_tool(["info", str(self.path)])
            python.assert_called_once_with(False)
        with patch.object(engine, "nup_python", return_value=None):
            with self.assertRaises(engine.Failure) as err:
                engine.nup_tool(["info", str(self.path)], need_zstd=True)
        self.assertEqual(err.exception.code, "no_zstd")
        self.assertEqual(err.exception.fix, engine.NUP_FIX["no_zstd"])
