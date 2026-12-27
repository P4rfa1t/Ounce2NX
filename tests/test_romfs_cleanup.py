"""RomFS transfers preserve active data through interrupted copies and cleanup."""
import errno
import os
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


class LooseRomfsTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.src = root / "romfs"
        self.src.mkdir()
        (self.src / "first").write_bytes(b"new")
        nested = self.src / "nested"
        nested.mkdir()
        (nested / "second").write_bytes(b"new contents")
        mount = root / "card"
        mount.mkdir()
        self.card = sdftp.o2n_card.LocalCard(str(mount))
        self.prof = {"folder": "sample", "version": 0, "exefs": str(root / "exefs")}
        self.game = sdftp.romfs_destination("sample", 0)
        dlc_id = "%016x" % 0x1001
        self.dlc = {"id": dlc_id, "index": 1, "on": True, "romfs": str(self.src)}
        self.loose = "%s/games/sample/dlc/%s/romfs" % (sdftp.ROOT, dlc_id)
        self.packed = self.loose + sdftp.ROMFS_PACK_SUFFIX
        self.index = self.packed + "/" + sdftp.ROMFS_PACK_INDEX
        self.part = self.packed + "/0"
        previous = root / "previous"
        previous.mkdir()
        (previous / "first").write_bytes(b"old")
        built = root / "built"
        pack.build(str(previous), str(built), log=lambda line: None)
        self.old_index = (built / "index").read_bytes()
        self.old_part = (built / "0").read_bytes()
        self.card.put_bytes(self.old_index, self.index, quiet=True)
        self.card.put_bytes(self.old_part, self.part, quiet=True)

    def push_dlc(self):
        sdftp.push_dlc(self.card, self.prof, [self.dlc], full=True)

    def assert_pack_active(self):
        self.assertEqual(self.card.read(self.index), self.old_index)
        self.assertEqual(self.card.read(self.part), self.old_part)

    def test_disconnect_then_retry(self):
        send = self.card.send

        def disconnect(local, base, size, part, progress):
            self.assert_pack_active()
            if part.endswith("/second.part"):
                Path(self.card.at(part)).write_bytes(b"new")
                raise ConnectionError("simulated disconnect")
            return send(local, base, size, part, progress)

        with patch.object(self.card, "send", side_effect=disconnect):
            with self.assertRaises(SystemExit):
                self.push_dlc()
        self.assert_pack_active()
        self.assertEqual(self.card.read(self.loose + "/first"), b"new")
        self.assertFalse(self.card.exists(self.loose + "/nested/second"))
        # The remaining file can reuse the space occupied by its partial copy.
        with patch.object(self.card, "free_bytes", return_value=len(b" contents")):
            self.push_dlc()
        self.assertFalse(self.card.exists(self.packed))
        self.assertEqual(self.card.read(self.loose + "/nested/second"), b"new contents")

    def test_insufficient_space_before_and_during_copy(self):
        with patch.object(self.card, "free_bytes", return_value=3), \
                patch.object(self.card, "put", wraps=self.card.put) as put:
            with self.assertRaisesRegex(sdftp.o2n_card.CardError, "not enough free space"):
                self.push_dlc()
            put.assert_not_called()
        self.assert_pack_active()
        self.assertFalse(self.card.exists(self.loose))

        with patch.object(self.card, "free_bytes", return_value=None), \
                patch.object(self.card, "send", side_effect=OSError(errno.ENOSPC, "card is full")):
            with self.assertRaises(SystemExit):
                self.push_dlc()
        self.assert_pack_active()

    def test_cannot_remove_index_keeps_pack(self):
        remove = self.card._remove
        with patch.object(self.card, "_remove", side_effect=lambda path: path != self.index and remove(path)):
            with self.assertRaisesRegex(sdftp.o2n_card.CardError, "cannot retire"):
                self.push_dlc()
        self.assert_pack_active()
        self.assertEqual(self.card.read(self.loose + "/nested/second"), b"new contents")

    def test_unreadable_subdirectory_aborts_inventory_and_transfers(self):
        scan = os.scandir

        def unreadable(path):
            if Path(path) == self.src / "nested":
                raise PermissionError(errno.EACCES, "cannot scan", path)
            return scan(path)

        def transfer():
            sdftp.transfer_romfs(self.card, self.prof, True, "unused", "loose", None,
                                 str(self.src), self.game, {}, None)

        with patch.object(os, "scandir", side_effect=unreadable), \
                patch.object(self.card, "put", wraps=self.card.put) as put:
            for operation in (self.push_dlc, transfer, lambda: sdftp.dlc_tree(self.src),
                              lambda: pack.tree(self.src)):
                with self.subTest(operation=operation), self.assertRaisesRegex(PermissionError, "nested"):
                    operation()
            put.assert_not_called()
        self.assert_pack_active()

    def test_base_retires_higher_priority_image_marker_last(self):
        index = self.game + "/" + sdftp.ROMFS_PACK_DIR + "/index"
        image = self.game + "/" + pack.IMAGE_DIR
        marker = image + "/" + pack.MANIFEST
        manifest = pack.Manifest("0123456789abcdef", 5, 5, (5,))
        chunk = image + "/" + next(manifest.chunks())[0]
        self.card.put_bytes(self.old_index, index, quiet=True)
        self.card.put_bytes(self.old_part, index.rsplit("/", 1)[0] + "/0", quiet=True)
        self.card.put_bytes(b"old!!", chunk, quiet=True)
        self.card.put_bytes(manifest.encode(), marker, quiet=True)
        overlay = self.src.parent / "overlay"
        overlay.mkdir()
        (overlay / "first").write_bytes(b"converted")
        remove = self.card._remove

        def check_publication(path):
            if path == index or path == marker:
                self.assertEqual(self.card.read(self.game + "/romfs/first"), b"converted")
                self.assertEqual(self.card.read(self.game + "/romfs/nested/second"), b"new contents")
            if path == index:
                self.assertEqual(self.card.read(marker), manifest.encode())
            if path == marker:
                self.assertFalse(self.card.exists(index))
            return remove(path)

        with patch.object(self.card, "_remove", side_effect=check_publication):
            sdftp.transfer_romfs(self.card, self.prof, True, "unused", "loose", None,
                                 str(self.src), self.game, {}, str(overlay))
        self.assertFalse(self.card.exists(marker))
        self.assertFalse(self.card.exists(index))
        self.assertEqual(self.card.read(chunk), b"old!!")


if __name__ == "__main__":
    unittest.main()
