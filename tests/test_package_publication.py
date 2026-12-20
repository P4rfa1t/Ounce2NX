import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
spec = importlib.util.spec_from_file_location("pack_game_publication", ROOT / "scripts" / "pack-game.py")
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)


def worker(mode, dest, source):
    if mode == "interrupt":
        replace = pack.os.replace

        def stop_after_nsp(src, dst):
            replace(src, dst)
            if dst == dest:
                os._exit(23)

        pack.os.replace = stop_after_nsp
    pack.publish_nsp(source, dest, {"runtime": Path(source).name, "icon": None})


class PackagePublicationTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.dest = str(self.root / "game.nsp")
        self.old = self.root / "old"
        self.new = self.root / "new"
        self.old.write_bytes(b"old package")
        self.new.write_bytes(b"new package")
        pack.publish_nsp(str(self.old), self.dest, {"runtime": "old", "icon": None})

    def test_copy_failure_preserves_pair(self):
        before = Path(self.dest + ".json").read_bytes()
        with mock.patch.object(pack.shutil, "copyfile", side_effect=OSError("disk full")):
            with self.assertRaises(OSError):
                pack.publish_nsp(str(self.new), self.dest, {})
        self.assertEqual(Path(self.dest).read_bytes(), b"old package")
        self.assertEqual(Path(self.dest + ".json").read_bytes(), before)

    def test_metadata_replace_failure_rolls_back(self):
        replace = pack.os.replace
        failed = [False]

        def fail_once(src, dst):
            if dst == self.dest + ".json" and not failed[0]:
                failed[0] = True
                raise OSError("occupied")
            return replace(src, dst)

        with mock.patch.object(pack.os, "replace", side_effect=fail_once):
            with self.assertRaises(OSError):
                pack.publish_nsp(str(self.new), self.dest, {})
        self.assertEqual(Path(self.dest).read_bytes(), b"old package")
        self.assertEqual(pack.validated_nsp_record(self.dest)["runtime"], "old")

    def test_interrupted_publish_recovers_on_read(self):
        result = subprocess.run([sys.executable, "-I", "-B", "-X", "utf8", __file__,
                                 "interrupt", self.dest, str(self.new)], check=False)
        self.assertEqual(result.returncode, 23)
        self.assertEqual(pack.validated_nsp_record(self.dest)["runtime"], "old")
        self.assertEqual(Path(self.dest).read_bytes(), b"old package")

    def test_changed_or_legacy_package_is_not_validated(self):
        Path(self.dest).write_bytes(b"corrupt")
        self.assertIsNone(pack.validated_nsp_record(self.dest))
        Path(self.dest + ".json").write_text(json.dumps({"runtime": "old"}), encoding="utf-8")
        self.assertIsNone(pack.validated_nsp_record(self.dest))

    def test_parallel_publication_keeps_matching_pair(self):
        sources = []
        for i in range(8):
            source = self.root / str(i)
            source.write_bytes(("package-" + str(i)).encode())
            sources.append(source)
        processes = [subprocess.Popen([sys.executable, "-I", "-B", "-X", "utf8", __file__,
                                       "publish", self.dest, str(source)]) for source in sources]
        for process in processes:
            self.assertEqual(process.wait(timeout=30), 0)
        record = pack.validated_nsp_record(self.dest)
        self.assertIsNotNone(record)
        self.assertEqual(Path(self.dest).read_bytes(), ("package-" + record["runtime"]).encode())

    def test_failed_build_cleans_only_its_unique_work_directory(self):
        dirs = []
        profile = {"title_id": 1, "local_ini": "", "name": "sample", "folder": "sample"}

        def build(*args):
            dirs.append(args[-1])
            raise RuntimeError("synthetic build failure")

        with mock.patch.object(pack, "read_profile", return_value=profile), \
             mock.patch.object(pack, "check_title_id"), mock.patch.object(pack, "check_dump"), \
             mock.patch.object(pack, "check_runtime_uam"), mock.patch.object(pack, "host_tool", return_value=sys.executable), \
             mock.patch.object(pack.o2n_profile, "nsp_path", return_value=self.dest), \
             mock.patch.object(pack.o2n_profile, "user_path", return_value=sys.executable), \
             mock.patch.object(pack.os.path, "isfile", return_value=True), \
             mock.patch.object(pack, "_pack_in_work", side_effect=build):
            for _ in range(2):
                with self.assertRaises(RuntimeError):
                    pack.cmd_pack(["sample"])
        self.assertNotEqual(dirs[0], dirs[1])
        self.assertTrue(all(not os.path.exists(path) for path in dirs))
        self.assertEqual(Path(self.dest).read_bytes(), b"old package")


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] in ("publish", "interrupt"):
        worker(*sys.argv[1:])
    else:
        unittest.main()
