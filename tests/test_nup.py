"""Exercise NUP selection, profile creation and extraction with synthetic files."""

from contextlib import ExitStack
import hashlib
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch


REPO = Path(__file__).resolve().parents[1]
for folder in ("tools/engine", "tools/host"):
    sys.path.insert(0, str(REPO / folder))

import o2n_engine
import o2n_nup as nup


SWITCH_1_PROGRAM = (1 << 56) | (7 << 13)
SWITCH_2_PROGRAM = (4 << 56) | (7 << 13)


ASSET = b"ab" * 16 + bytes(range(32)) + b"tail"


def lz4b(*blocks):
    """Build a 32-byte-block extent from already encoded blocks."""
    offsets = [16 + 8 * (len(blocks) + 1)]
    for block in blocks:
        offsets.append(offsets[-1] + len(block))
    return (struct.pack("<4sIII", b"LZ4B", 5, len(blocks), 0)
            + struct.pack("<%dQ" % len(offsets), *offsets) + b"".join(blocks))


def asset_extent():
    # Two literals, a 25-byte match at distance two, then five literals.
    return lz4b(b"\x2fab\x02\x00\x06\x50babab", ASSET[32:64], ASSET[64:])


def make_nup(path, packages, *, asset=b"data", encoded=None):
    """Write packages given as (kind, version, program ID, trees present)."""
    strings = bytearray()
    dirs, files, slots, records = [], [], [], []

    def name(value):
        entry = len(strings), len(value)
        strings.extend(value)
        return entry

    def directory(label, children):
        index = len(dirs)
        dirs.append(nup.DIR.pack(*name(label), len(slots), len(children), 0))
        slots.extend(children)
        return index

    def file(label, data):
        index = len(files)
        files.append((name(label), data, (encoded or {}).get(label, (0, 0, data))))
        return ~index  # file slots are offset by the directory count below

    for kind, version, pid, trees in packages:
        exefs = romfs = nup.NO_DIR
        if "exefs" in trees:
            npdm = bytearray(0x98)
            struct.pack_into("<4s", npdm, 0, b"META")
            struct.pack_into("<I", npdm, 0x70, 0x80)
            struct.pack_into("<4s12xQ", npdm, 0x80, b"ACI0", pid)
            exefs = directory(b"exefs", [file(b"main.npdm", npdm), file(b"main", b"code")])
        if "romfs" in trees:
            romfs = directory(b"romfs", [file(b"asset.bin", asset)])
        root = directory(b"", [d for d in (exefs, romfs) if d != nup.NO_DIR])
        flags = nup.STANDALONE if kind == nup.UPDATE and all(
            p[0] != nup.BASE for p in packages) else 0
        records.append(nup.PKG.pack(pid, root, exefs, romfs, version, kind, flags, 0, 0, 0, 0))

    child_table = b"".join(struct.pack("<I", s if s >= 0 else len(dirs) + ~s) for s in slots)
    pool_offset = (nup.TOC.size + nup.PKG.size * len(records) + nup.DIR.size * len(dirs)
                   + nup.FILE.size * len(files) + len(child_table))
    toc_size = pool_offset + len(strings)
    blob = (nup.SUPER.size + toc_size + 15) & ~15
    payload = bytearray()
    extents = []
    for label, data, (codec, flags, stored) in files:
        payload.extend(b"\0" * (-len(payload) % 16))
        extents.append(nup.FILE.pack(*label, len(data), blob + len(payload), len(stored),
                                     hashlib.sha256(data).digest(), codec, flags, 0))
        payload.extend(stored)
    toc = nup.TOC.pack(b"TOC\x01", len(records), len(dirs), len(files), pool_offset, len(strings), 0)
    toc += b"".join(records + dirs + extents) + child_table + strings
    header = nup.SUPER.pack(b"NUP\x01", nup.SUPER.size, 1, nup.SUPER.size, len(toc),
                            hashlib.sha256(toc).digest(), blob, blob + len(payload), len(records),
                            0, bytes(16), bytes(32))
    path.write_bytes((header + toc).ljust(blob, b"\0") + payload)


class NupTests(unittest.TestCase):
    def setUp(self):
        tree = tempfile.TemporaryDirectory()
        self.addCleanup(tree.cleanup)
        self.root = Path(tree.name)
        self.archive = self.root / "Sample [misleading].nup"
        self.out = self.root / "extracted"
        contexts = ExitStack()
        self.addCleanup(contexts.close)
        contexts.enter_context(patch.dict(os.environ, O2N_NUP=""))
        contexts.enter_context(patch.multiple(o2n_engine, REPO=str(self.root), emit=lambda *a, **kw: None,
                                              nup_python=lambda need_zstd: sys.executable))

    def test_lz4b_profile_and_extraction(self):
        # Encode the initial zero run with an overlapping distance-one match.
        first = b"\x5fMETA\0\x01\0\x03\x50" + bytes(5)
        fourth = bytes(16) + struct.pack("<I", 0x80) + bytes(12)
        last = struct.pack("<4s12xQ", b"ACI0", SWITCH_2_PROGRAM)
        npdm = lz4b(first, bytes(32), bytes(32), fourth, last)
        make_nup(self.archive, [(nup.BASE, 0, SWITCH_2_PROGRAM, ("exefs", "romfs"))],
                 asset=ASSET, encoded={b"main.npdm": (2, 0, npdm), b"asset.bin": (2, 0, asset_extent())})
        with patch.object(nup, "zstd", None), patch.object(nup, "lz4_block", None), \
                nup.Nup(self.archive) as archive:
            self.assertEqual(nup.program_id(archive.packages[0].npdm()), SWITCH_2_PROGRAM)
        src = str(self.archive)
        self.assertEqual(o2n_engine.cmd_nup_info([src])["packages"][0]["kind"], "base")
        created = o2n_engine.cmd_new_game([src, "Sample"])
        result = o2n_engine.cmd_nup([created["folder"], src, str(self.out)])
        exefs = Path(result["exefs"])
        self.assertEqual(nup.program_id((exefs / "main.npdm").read_bytes()), SWITCH_2_PROGRAM)
        self.assertEqual((exefs.parent / "romfs/asset.bin").read_bytes(), ASSET)

    def test_unsupported_codec_and_flags(self):
        for codec, flags, detail in ((3, 0, "codec 3"), (2, 1, "flags 1")):
            with self.subTest(codec=codec, flags=flags):
                make_nup(self.archive, [(nup.BASE, 0, SWITCH_2_PROGRAM, ("romfs",))],
                         encoded={b"asset.bin": (codec, flags, b"data")})
                with self.assertRaisesRegex(nup.Error, detail) as err:
                    nup.Nup(self.archive)
                self.assertEqual(err.exception.code, "unsupported_codec")
                with self.assertRaises(o2n_engine.Failure) as failure:
                    o2n_engine.cmd_nup_info([str(self.archive)])
                self.assertEqual(failure.exception.code, "unsupported_codec")
                self.assertEqual(failure.exception.fix, o2n_engine.NUP_FIX["unsupported_codec"])
                self.assertNotIn("damaged", failure.exception.fix)

    def test_standalone_update_creates_matching_profile_and_unpacks(self):
        make_nup(self.archive, [(nup.UPDATE, 42, SWITCH_2_PROGRAM, ("exefs", "romfs"))])
        package, = o2n_engine.cmd_nup_info([str(self.archive)])["packages"]
        self.assertEqual((package["kind"], package["version"], package["standalone"]),
                         ("update", 42, True))
        with nup.Nup(self.archive) as container:
            with self.assertRaisesRegex(nup.Error, "holds no base game, only update 42"):
                nup.pick(container, 0)
        created = o2n_engine.cmd_new_game([str(self.archive), "Sample"])
        profile = o2n_engine.game_info(created["folder"])
        self.assertEqual(created["version"], 42)
        self.assertEqual(profile["version"], 42)
        self.assertEqual(profile["local"]["exefs"], "")
        result = o2n_engine.cmd_nup([created["folder"], str(self.archive), str(self.out)])
        exefs = Path(result["exefs"])
        self.assertEqual(exefs.parent.relative_to(result["root"]), Path("updates", "42"))
        self.assertEqual((exefs / "main").read_bytes(), b"code")
        self.assertEqual((exefs.parent / "romfs" / "asset.bin").read_bytes(), b"data")
        self.assertEqual(result["versions"], [42])
        self.assertTrue(o2n_engine.dump_check(o2n_engine.game_info(created["folder"]))[0])

    def test_new_game_uses_newest_version_of_selected_program(self):
        trees = ("exefs", "romfs")
        make_nup(self.archive, [(nup.UPDATE, 75, SWITCH_1_PROGRAM, trees),
                                (nup.UPDATE, 42, SWITCH_2_PROGRAM, trees),
                                (nup.UPDATE, 99, SWITCH_2_PROGRAM, ())])
        created = o2n_engine.cmd_new_game([str(self.archive), "Sample"])
        self.assertEqual(created["version"], 42)
        self.assertEqual(o2n_engine.game_info(created["folder"])["version"], 42)

    def test_base_package_with_nonzero_raw_version_still_uses_zero(self):
        make_nup(self.archive, [(nup.BASE, 42, SWITCH_2_PROGRAM, ("exefs", "romfs"))])
        package, = o2n_engine.cmd_nup_info([str(self.archive)])["packages"]
        self.assertEqual((package["kind"], package["version"]), ("base", 42))
        created = o2n_engine.cmd_new_game([str(self.archive), "Sample"])
        self.assertEqual(created["version"], 0)
        self.assertEqual(o2n_engine.game_info(created["folder"])["version"], 0)
        result = o2n_engine.cmd_nup([created["folder"], str(self.archive), str(self.out)])
        self.assertEqual(Path(result["exefs"]).parent.name, "base")
        self.assertEqual(result["versions"], [0])

    def test_explicit_version_does_not_depend_on_exefs_path(self):
        exefs = self.root / "flat" / "exefs"
        exefs.mkdir(parents=True)
        (exefs / "main.npdm").touch()
        created = o2n_engine.make_new_game(str(exefs), "Sample", version=42)
        self.assertEqual(o2n_engine.game_info(created["folder"])["version"], 42)

    def test_standalone_update_without_romfs_requires_game_data(self):
        make_nup(self.archive, [(nup.UPDATE, 42, SWITCH_2_PROGRAM, ("exefs",))])
        with nup.Nup(self.archive) as container:
            selected, base = nup.pick(container, 42)
            with self.assertRaisesRegex(nup.Error, "has no romfs"):
                nup.plan(container, selected, base)
