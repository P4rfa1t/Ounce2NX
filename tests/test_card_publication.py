import os
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import o2n_card
import sdftp


class RemoteCard(o2n_card.LocalCard):
    promote = o2n_card.Card.promote

    def __init__(self, root):
        super().__init__(root)
        self.fail = False
        self.disconnected = False

    def rename(self, src, dst):
        if self.disconnected:
            raise OSError("disconnected")
        if self.fail and src.endswith(".part"):
            self.disconnected = True
            raise OSError("disconnected")
        super().rename(src, dst)


class MtpLocal(o2n_card.MtpCard, o2n_card.LocalCard):
    def __init__(self, root):
        o2n_card.LocalCard.__init__(self, root)
        self.tmpdir = root


class InterruptCard(o2n_card.LocalCard):
    def __init__(self, root, fail_at):
        super().__init__(root)
        self.fail_at = fail_at
        self.count = 0
        self.offline = False

    def rename(self, src, dst):
        if self.offline:
            raise OSError("disconnected")
        if src.endswith(".o2n-shader-stage") or dst.endswith(".o2n-shader-backup"):
            self.count += 1
            if self.count == self.fail_at:
                self.offline = True
                raise OSError("disconnected")
        super().rename(src, dst)

    def size(self, path):
        if self.offline:
            raise OSError("disconnected")
        return super().size(path)


def pack(payload):
    return b"O2NSHPK1" + struct.pack("<IIQII", 1, 0, 1, 32, len(payload)) + payload


class CardPublicationTests(unittest.TestCase):
    def test_category_removal_and_reinstall(self):
        with tempfile.TemporaryDirectory() as root:
            card = o2n_card.LocalCard(root)
            game = Path(root) / sdftp.ROOT.lstrip("/") / "games/sample"
            for _ in range(2):
                for folder in (game, game / "base", game / "updates/42"):
                    (folder / "romfs.overlay.o2n-img").mkdir(parents=True)
                    (folder / "romfs.overlay.o2n-img/block").write_bytes(b"data")
                    (folder / "overlay-manifest.ini").write_bytes(b"manifest")
                (game / "shaders.id").write_bytes(b"identity")
                (game / "shaders.id.part").write_bytes(b"partial")
                targets = sdftp.remove_game(card, "sample", ["romfs"])
                self.assertEqual(len(targets), 6)
                self.assertTrue((game / "shaders.id").exists())
                for folder in (game, game / "base", game / "updates/42"):
                    self.assertFalse((folder / "romfs.overlay.o2n-img").exists())
                    self.assertFalse((folder / "overlay-manifest.ini").exists())
                targets = sdftp.remove_game(card, "sample", ["pack"])
                self.assertEqual(len(targets), 2)
                self.assertFalse((game / "shaders.id").exists())
                self.assertFalse((game / "shaders.id.part").exists())

    def test_remove_all_preserves_installer_nsps(self):
        with tempfile.TemporaryDirectory() as root:
            card = o2n_card.LocalCard(root)
            game = Path(root) / sdftp.ROOT.lstrip("/") / "games/sample"
            (game / "base").mkdir(parents=True)
            (game / "base/game.ini").write_bytes(b"runtime")
            (game / "settings.ini.part").write_bytes(b"partial settings")
            install = game.parent.parent / "install"
            install.mkdir()
            installers = {
                "Sample.nsp": b"base installer",
                "Update.nsp": b"update installer",
                "Sample.nsp.part": b"partial base installer",
                "Update.nsp.part": b"partial update installer",
            }
            for name, data in installers.items():
                (install / name).write_bytes(data)
            targets = [("all", sdftp.ROOT + "/games/sample")]
            self.assertEqual(sdftp.rm_targets(card, "sample", ["all"]), targets)
            self.assertEqual(sdftp.remove_game(card, "sample", ["all"], dry=True), targets)
            self.assertTrue(game.exists())
            with patch.object(sdftp, "read_profile", return_value={"folder": "sample"}):
                sdftp.cmd_rm_game(card, ["sample", "all", "--yes"])
            self.assertFalse(game.exists())
            self.assertEqual({p.name: p.read_bytes() for p in install.iterdir()}, installers)
            self.assertEqual(sdftp.rm_targets(card, "sample", ["all"]), [])

    def test_settings_recovery_blocks_removal(self):
        with tempfile.TemporaryDirectory() as root:
            card = o2n_card.LocalCard(root)
            game = Path(root) / sdftp.ROOT.lstrip("/") / "games/sample"
            pending = game / "settings.ini.o2n-pending"
            pending.mkdir(parents=True)
            (game / "settings.ini").write_bytes(b"current")
            with self.assertRaises(SystemExit):
                sdftp.rm_targets(card, "sample", ["settings"])
            pending.rmdir()
            self.assertEqual(sdftp.rm_targets(card, "sample", ["settings"]),
                             [("settings", sdftp.ROOT + "/games/sample/settings.ini")])

    def test_mtp_compares_same_length_content(self):
        with tempfile.TemporaryDirectory() as root:
            card = MtpLocal(root)
            path = o2n_card.ROOT + "/game/file"
            card.mkdirs(os.path.dirname(path))
            Path(card.at(path)).write_bytes(b"old!")
            local = Path(root) / "source"
            local.write_bytes(b"new!")
            self.assertFalse(card.same(str(local), 0, 4, path, False))
            card.put(str(local), path)
            self.assertEqual(Path(card.at(path)).read_bytes(), b"new!")

    def test_failed_promotion_and_reconnect_recover_old_file(self):
        with tempfile.TemporaryDirectory() as root:
            card = RemoteCard(root)
            path = o2n_card.ROOT + "/game/file"
            card.mkdirs(os.path.dirname(path))
            Path(card.at(path)).write_bytes(b"old")
            Path(card.at(path + ".part")).write_bytes(b"new")
            card.fail = True
            with self.assertRaises(OSError):
                card.promote(path + ".part", path)
            self.assertFalse(Path(card.at(path)).exists())
            self.assertEqual(Path(card.at(path + ".o2n-backup")).read_bytes(), b"old")
            card = RemoteCard(root)
            card.recover_promotion(path)
            self.assertEqual(Path(card.at(path)).read_bytes(), b"old")


    def test_shader_switch_recovers_after_every_interruption(self):
        for failure in range(1, 10):
            with self.subTest(failure=failure), tempfile.TemporaryDirectory() as root:
                card_root = Path(root) / "card"
                card_root.mkdir()
                source = Path(root) / "input"
                source.mkdir()
                (source / "shaders.pack").write_bytes(pack(b"new0"))
                (source / "shaders.1.pack").write_bytes(pack(b"new1"))
                (source / "shaders.fix.pack").write_bytes(pack(b"newf"))
                card = InterruptCard(str(card_root), failure)
                folder = o2n_card.ROOT + "/games/test"
                card.mkdirs(folder)
                old = {"shaders.pack": pack(b"old0"), "shaders.1.pack": pack(b"old1"),
                       "shaders.2.pack": pack(b"old2"), "shaders.fix.pack": pack(b"oldf"),
                       "shaders.sbuf": b"old-table", "shaders.gsfold": b"old-fold"}
                for name, data in old.items():
                    Path(card.at(folder + "/" + name)).write_bytes(data)
                prof = {"shader_pack": str(source / "shaders.pack"), "folder": "test"}
                with self.assertRaises(OSError):
                    sdftp.push_pack(card, prof)
                card = o2n_card.LocalCard(str(card_root))
                self.assertTrue(card.exists(folder + "/shaders.publish.pending"))
                sdftp.recover_shader_publication(card, folder)
                self.assertFalse(card.exists(folder + "/shaders.publish.pending"))
                for name, data in old.items():
                    self.assertEqual(Path(card.at(folder + "/" + name)).read_bytes(), data)
                sdftp.push_pack(card, prof)
                self.assertEqual(Path(card.at(folder + "/shaders.pack")).read_bytes(), pack(b"new0"))
                for name in ("shaders.2.pack", "shaders.sbuf", "shaders.gsfold"):
                    self.assertFalse(card.exists(folder + "/" + name))

    def test_invalid_compressed_part_and_missing_standalone_tables(self):
        with tempfile.TemporaryDirectory() as root:
            primary = Path(root) / "shaders.pack"
            primary.write_bytes(pack(b"good"))
            prof = {"shader_pack": str(primary), "folder": "test"}
            (Path(root) / "shaders.1.pack").write_bytes(pack(b"tiny").replace(b"SHPK1", b"SHPK2"))
            with self.assertRaises(SystemExit):
                sdftp.shader_preflight(prof)
            for push in (sdftp.push_gsfold, sdftp.push_sbuf):
                with self.assertRaises(SystemExit):
                    push(None, prof, True)

    def test_preflight_rejects_invalid_identity_before_writes(self):
        with tempfile.TemporaryDirectory() as root:
            card_root = Path(root) / "card"
            card_root.mkdir()
            source = Path(root) / "input"
            source.mkdir()
            (source / "shaders.pack").write_bytes(pack(b"new0"))
            (source / "shaders.id").write_bytes(b"invalid")
            card = o2n_card.LocalCard(str(card_root))
            with self.assertRaises(SystemExit):
                sdftp.push_pack(card, {"shader_pack": str(source / "shaders.pack"), "folder": "test"})
            self.assertFalse(card.exists(o2n_card.ROOT + "/games/test"))


if __name__ == "__main__":
    unittest.main()
