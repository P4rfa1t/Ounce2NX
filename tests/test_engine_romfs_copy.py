"""RomFS copy fingerprints and representation reconciliation."""

import os
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "engine"))
sys.path.insert(0, str(ROOT / "scripts"))
import o2n_engine as engine
import sdftp


class Card:
    def __init__(self):
        self.files = {}
        self.dirs = set()

    def size(self, path):
        return len(self.files[path]) if path in self.files else None

    def read(self, path):
        return self.files.get(path)

    def is_dir(self, path):
        return path in self.dirs


class RomfsCopyTests(unittest.TestCase):
    def test_fingerprint_tracks_effective_content(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "base"
            overlay = Path(tmp) / "slim-test"
            root.mkdir()
            overlay.mkdir()
            base = root / "a"
            base.write_bytes(b"one")
            first = engine.romfs_source_stamp(str(root), None)
            base.write_bytes(b"two")
            self.assertNotEqual(first, engine.romfs_source_stamp(str(root), None))
            (overlay / "a").write_bytes(b"alt")
            effective = engine.romfs_source_stamp(str(root), str(overlay))
            base.write_bytes(b"old")
            self.assertEqual(effective, engine.romfs_source_stamp(str(root), str(overlay)))
            (overlay / "a").write_bytes(b"new")
            self.assertNotEqual(effective, engine.romfs_source_stamp(str(root), str(overlay)))
            (root / "b").write_bytes(b"x")
            added = engine.romfs_source_stamp(str(root), str(overlay))
            (root / "b").unlink()
            self.assertNotEqual(added, engine.romfs_source_stamp(str(root), str(overlay)))

    def test_indexed_and_old_records_require_all_parts(self):
        card = Card()
        dest = sdftp.romfs_destination("sample", 0)
        directory = dest + "/" + sdftp.ROMFS_PACK_DIR
        pk = sdftp.o2n_romfs_pack
        entries = [("a", 3, 0, False)]
        offsets, total, sizes = pk.layout(entries)
        card.files[directory + "/index"] = pk.index_bytes(entries, offsets, total, sizes)
        card.files[directory + "/0"] = bytes(sizes[0])
        for record in ({"version": 0, "image_id": None, "layout": "indexed"},
                       {"version": 0, "image_id": None}, {}):
            targets = [("romfs", directory)]
            self.assertTrue(engine.romfs_copy_present(sdftp, card, "sample", record, targets))
            del card.files[directory + "/0"]
            self.assertFalse(engine.romfs_copy_present(sdftp, card, "sample", record, targets))
            card.files[directory + "/0"] = bytes(sizes[0])
        card.files[directory + "/index"] = b"bad"
        self.assertFalse(engine.romfs_copy_present(sdftp, card, "sample",
                                                   {"version": 0, "image_id": None}, []))

    def test_loose_layout_and_layout_record(self):
        card = Card()
        dest = sdftp.romfs_destination("sample", 0)
        card.dirs.add(dest + "/romfs")
        rec = engine.romfs_copy_layout(sdftp, card, "sample", {"version": 0, "image_id": None})
        self.assertEqual(rec["layout"], "loose")
        self.assertTrue(engine.romfs_copy_present(sdftp, card, "sample", rec, []))
        card.files[dest + "/" + sdftp.ROMFS_PACK_DIR + "/index"] = b"bad"
        self.assertFalse(engine.romfs_copy_present(sdftp, card, "sample", rec, []))


if __name__ == "__main__":
    unittest.main()
