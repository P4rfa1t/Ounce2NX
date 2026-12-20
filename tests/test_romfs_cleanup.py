"""RomFS image cleanup survives interruptions and preserves active data."""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "tools" / "host"))
import sdftp
import o2n_romfs_pack as pack


class ImageCleanupTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.card = sdftp.o2n_card.LocalCard(self.temp.name)
        self.directory = "/switch/ounce2nx/games/test/romfs.o2n-img"
        self.old = pack.Manifest("0123456789abcdef", 5, 5, (5,))
        self.new = pack.Manifest("fedcba9876543210", 6, 6, (6,))
        self.journal = self.directory + "/manifest.previous.o2n"
        self.marker = self.directory + "/" + pack.MANIFEST
        self.old_chunk = self.directory + "/" + next(self.old.chunks())[0]
        self.new_chunk = self.directory + "/" + next(self.new.chunks())[0]
        self.card.put_bytes(b"old!!", self.old_chunk)
        self.card.put_bytes(self.old.encode(), self.journal)

    def test_interrupted_cleanup_resumes(self):
        self.card.put_bytes(b"new!!!", self.new_chunk)
        self.card.put_bytes(self.new.encode(), self.marker)
        with patch.object(self.card, "remove", return_value=False):
            with self.assertRaises(sdftp.o2n_card.CardError):
                sdftp.recover_image_cleanup(self.card, self.directory)
        self.assertTrue(self.card.exists(self.old_chunk))
        self.assertTrue(self.card.exists(self.journal))
        sdftp.recover_image_cleanup(self.card, self.directory)
        self.assertFalse(self.card.exists(self.old_chunk))
        self.assertFalse(self.card.exists(self.journal))
        self.assertTrue(self.card.exists(self.new_chunk))

    def test_switch_away_discards_unpublished_journal(self):
        self.card.put_bytes(self.old.encode(), self.marker)
        src = Path(self.temp.name) / "source"
        src.mkdir()
        (src / "data").write_bytes(b"data")
        prof = {"folder": "test", "version": 1}
        for mode in ("loose", "indexed"):
            self.card.put_bytes(self.old.encode(), self.marker)
            self.card.put_bytes(self.old.encode(), self.journal)
            with patch.object(sdftp, "romfs_source", return_value=str(src)), \
                    patch.object(sdftp, "romfs_destination", return_value=self.directory.rsplit("/", 1)[0]), \
                    patch.object(sdftp, "romfs_units", return_value=(None, self.directory.rsplit("/", 1)[0] + "/romfs", [])), \
                    patch.object(sdftp, "push_romfs_pack"):
                sdftp.push_romfs(self.card, prof, False, profile="unused", mode=mode)
            self.assertFalse(self.card.exists(self.journal))
            self.assertFalse(self.card.exists(self.marker))
            sdftp.recover_image_cleanup(self.card, self.directory)

    def test_incomplete_or_unpublished_replacement_keeps_old(self):
        self.card.put_bytes(self.old.encode(), self.marker)
        sdftp.recover_image_cleanup(self.card, self.directory)
        self.assertTrue(self.card.exists(self.old_chunk))
        self.card.put_bytes(self.new.encode(), self.marker)
        with self.assertRaises(sdftp.o2n_card.CardError):
            sdftp.recover_image_cleanup(self.card, self.directory)
        self.assertTrue(self.card.exists(self.old_chunk))
        self.assertTrue(self.card.exists(self.journal))


if __name__ == "__main__":
    unittest.main()
