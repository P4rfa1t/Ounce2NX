import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
spec = importlib.util.spec_from_file_location("pack_game_h7_h8", ROOT / "scripts" / "pack-game.py")
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)


class PublicationTests(unittest.TestCase):
    def test_failure_restores_all_artifacts(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            dest = root / "game.nsp"
            targets = [dest, root / "game.nsp.json", root / "game.nsp.base",
                       root / "game Update.nsp", root / "game Update.nsp.json"]
            for index, target in enumerate(targets):
                target.write_bytes(("old%d" % index).encode())
            source = root / "new.nsp"
            source.write_bytes(b"new title")
            layout = root / "new.base"
            layout.write_bytes(b"new layout")
            replace = os.replace

            def fail_layout(src, target):
                if str(target) == str(targets[2]) and "extra-" in str(src):
                    raise OSError("injected failure")
                return replace(src, target)

            with patch.object(pack.os, "replace", side_effect=fail_layout):
                with self.assertRaises(OSError):
                    pack.publish_nsp(str(source), str(dest), {},
                                     [(str(targets[2]), str(layout)),
                                      (str(targets[3]), None), (str(targets[4]), None)])
            for index, target in enumerate(targets):
                self.assertEqual(target.read_bytes(), ("old%d" % index).encode())

    def test_success_pairs_metadata_and_clears_old_update(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, dest = root / "new", root / "game.nsp"
            source.write_bytes(b"new title")
            update = root / "game Update.nsp"
            update.write_bytes(b"old update")
            pack.publish_nsp(str(source), str(dest), {"test": True}, [(str(update), None)])
            self.assertFalse(update.exists())
            self.assertEqual(pack.validated_nsp_record(str(dest))["test"], True)
            self.assertEqual(json.loads((root / "game.nsp.json").read_text())["nsp_sha256"],
                             pack.sha256_of(str(dest)))

    def test_invalid_journal_cannot_remove_another_file(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            journal = root / "game.nsp.publication"
            journal.mkdir()
            target = root / "notes"
            target.write_bytes(b"keep")
            (journal / "state.json").write_text(json.dumps({
                "names": ["game.nsp", "game.nsp.json", "notes"], "present": [False] * 3}))
            with self.assertRaises(OSError):
                pack.recover_publication(str(root / "game.nsp"))
            self.assertEqual(target.read_bytes(), b"keep")

    def test_unique_work_and_ownership_check(self):
        with tempfile.TemporaryDirectory() as root:
            first, token = pack.owned_work(root, "work-")
            second, second_token = pack.owned_work(root, "work-")
            self.assertNotEqual(first, second)
            Path(first, "user-data").write_text("keep")
            pack.remove_owned_work(first, "wrong")
            self.assertTrue(Path(first, "user-data").exists())
            pack.remove_owned_work(first, token)
            pack.remove_owned_work(second, second_token)
            self.assertFalse(Path(first).exists())
            self.assertFalse(Path(second).exists())


if __name__ == "__main__":
    unittest.main()
