import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile


ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("o2n_fetch_test", ROOT / "tools/engine/o2n_fetch.py")
fetch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fetch)
COMMIT = "a" * 40
SOURCE = {"commit": COMMIT, "ref": "test"}


def make_archive(path, generation):
    files = {"build/o2n-game.nso": (generation + " runtime").encode(),
             "build/Ounce2NX.nro": (generation + " settings").encode(),
             "external/bin/tool": (generation + " tool").encode()}
    osn, arch = fetch.system_tag()
    manifest = {"commit": COMMIT, "os": osn, "arch": arch,
                "files": {name: hashlib.sha256(data).hexdigest() for name, data in files.items()}}
    with zipfile.ZipFile(path, "w") as archive:
        archive.writestr("manifest.json", json.dumps(manifest))
        for name, data in files.items():
            archive.writestr(name, data)
    return files


def install(archive, checkout, digest):
    with tempfile.TemporaryDirectory(prefix=".test-toolkit-", dir=checkout) as work:
        return fetch.install_toolkit(str(archive), "synthetic.zip", digest, str(checkout), SOURCE, work)


def worker(checkout, archive, interrupt=True):
    if not interrupt:
        install(Path(archive), Path(checkout), "new-digest")
        return
    replace = fetch.os.replace

    def interrupt(src, dst):
        replace(src, dst)
        if dst == str(Path(checkout) / "build" / "Ounce2NX.nro"):
            os._exit(23)

    fetch.os.replace = interrupt
    install(Path(archive), Path(checkout), "new-digest")


class NativeToolkitParityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        spec = importlib.util.spec_from_file_location("toolkit_test", ROOT / "scripts/build-toolkit.py")
        cls.toolkit = importlib.util.module_from_spec(spec)
        with mock.patch.object(sys, "path", sys.path.copy()):
            spec.loader.exec_module(cls.toolkit)

    def setUp(self):
        platform = mock.patch.multiple(self.toolkit, WINDOWS=True, MACOS=False,
                                       EXE=".exe", LIBUSB="libusb-1.0.dll")
        platform.start()
        self.addCleanup(platform.stop)

    def test_msys_entry_point_delegates_to_unified_builder(self):
        args = ["--check", "unused.exe", "--allow-libs"]
        canonical = subprocess.run([sys.executable, "-I", "-B", str(ROOT / "scripts/build-toolkit.py"), *args],
                                   check=True, capture_output=True, text=True)
        shim = subprocess.run([sys.executable, "-I", "-B", str(ROOT / "scripts/build-toolkit-msys.py"), *args],
                              check=True, capture_output=True, text=True)
        self.assertIn("dependency checks skipped", canonical.stdout)
        self.assertEqual(shim.stdout, canonical.stdout)
        self.assertEqual(shim.stderr, canonical.stderr)

    def test_windows_collect_requires_media_and_usb_tools(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            paths = ("build/o2n-game.nso", "build/Ounce2NX.nro", "external/bin/hacbrewpack.exe",
                     "external/bin/o2n-zbic.exe", "external/bin/npdmtool.exe", "external/bin/nacptool.exe",
                     "external/bin/o2n-mtp.exe", "external/bin/o2n-uam.exe", "external/xlate/o2n_xlate.dll",
                     "external/xlate/coreclr.dll", "external/xlate/o2n_xlate.exe",
                     "scripts/build-zbic.sh", "tools/host/o2n_zbic.c", "tools/host/o2n_zbic.py",
                     "third_party/zbic/LICENSE", "third_party/zbic/PROVENANCE.md", "third_party/zbic/zstd.c",
                     "third_party/zbic/zstd.h", "third_party/zbic/zstd_errors.h")
            extra = ("ffmpeg.exe", "ffprobe.exe", "o2n-astc.exe", "libusb-1.0.dll")
            for name in paths + tuple("external/bin/" + name for name in extra):
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"mimalloc" if path.name == "o2n-uam.exe" else b"test")
            with mock.patch.object(self.toolkit, "ROOT", str(root)), \
                    mock.patch.object(self.toolkit.o2n_nso, "built_with_stock_uam", return_value=False):
                files = dict(self.toolkit.collect(str(root / "build")))
                for name in extra:
                    self.assertIn("external/bin/" + name, files)
                    path = root / "external/bin" / name
                    path.unlink()
                    with self.assertRaisesRegex(SystemExit, name.replace(".", r"\.")):
                        self.toolkit.collect(str(root / "build"))
                    path.write_bytes(b"test")

    def test_source_archives_enter_manifest_and_checksums(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "runtime-source"
            source.write_bytes(b"runtime")

            def write_archive(name):
                def write(out):
                    (Path(out) / name).write_bytes(name.encode())
                    return name, {"source": name}
                return write

            with mock.patch.object(self.toolkit, "system_tag", return_value=("windows", "x86_64")), \
                    mock.patch.object(self.toolkit, "collect", return_value=[]), \
                    mock.patch.object(self.toolkit, "windows_switch_tools", return_value={}), \
                    mock.patch.object(self.toolkit, "licences"), \
                    mock.patch.object(self.toolkit.o2n_avc_source, "verify", return_value=str(source)), \
                    mock.patch.object(self.toolkit, "hacbrewpack_source", side_effect=write_archive("hacbrewpack-source.zip")), \
                    mock.patch.object(self.toolkit, "ffmpeg_source", side_effect=write_archive("ffmpeg-source.zip")), \
                    mock.patch.object(self.toolkit, "libusb_source", side_effect=write_archive("libusb-source.zip")), \
                    mock.patch.object(sys, "argv", ["build-toolkit", "--commit", COMMIT,
                                                   "--out", str(root), "--allow-libs"]):
                self.toolkit.main()
            with zipfile.ZipFile(root / "ounce2nx-toolkit-windows-x86_64.zip") as archive:
                manifest = json.loads(archive.read("manifest.json"))
            sums = (root / "SHA256SUMS").read_text(encoding="utf-8")
            for part in ("hacbrewpack", "ffmpeg", "libusb"):
                name = manifest["sources"][part]["source"]
                self.assertIn(hashlib.sha256((root / name).read_bytes()).hexdigest() + "  " + name, sums)

    def test_windows_licences_include_libusb(self):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(self.toolkit, "ROOT", tmp), \
                mock.patch.object(self.toolkit, "fix_windows_licence_names") as fix_names, \
                mock.patch.object(self.toolkit.subprocess, "run") as run:
            run.return_value.returncode = 0
            self.toolkit.licences([])
            self.assertIn("windows-tools", run.call_args.args[0])
            fix_names.assert_called_once_with(os.path.join(tmp, "build", "toolkit-licenses"))


class ToolkitPublicationTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        root = Path(self.tmp.name)
        self.checkout = root / "checkout"
        self.checkout.mkdir()
        self.old_archive = root / "old.zip"
        self.new_archive = root / "new.zip"
        self.old_files = make_archive(self.old_archive, "old")
        self.new_files = make_archive(self.new_archive, "new")
        install(self.old_archive, self.checkout, "old-digest")
        self.old_record = (self.checkout / fetch.TOOLKIT_FILE).read_bytes()
        self.extra = self.checkout / "build" / "user-file"
        self.extra.write_bytes(b"personal data")

    def assert_old(self):
        for name, content in self.old_files.items():
            self.assertEqual((self.checkout / name).read_bytes(), content)
        self.assertEqual((self.checkout / fetch.TOOLKIT_FILE).read_bytes(), self.old_record)
        self.assertEqual(self.extra.read_bytes(), b"personal data")
        self.assertTrue(fetch.toolkit_installed(str(self.checkout), COMMIT, "old-digest"))

    def test_normal_install_and_validation(self):
        install(self.new_archive, self.checkout, "new-digest")
        for name, content in self.new_files.items():
            self.assertEqual((self.checkout / name).read_bytes(), content)
        self.assertTrue(fetch.toolkit_installed(str(self.checkout), COMMIT, "new-digest"))
        self.assertEqual(self.extra.read_bytes(), b"personal data")
        (self.checkout / "external/bin/tool").write_bytes(b"damaged")
        self.assertFalse(fetch.toolkit_installed(str(self.checkout), COMMIT, "new-digest"))

    def test_locked_file_rolls_back_earlier_replacements(self):
        replace = fetch.os.replace
        locked = str(self.checkout / "build/o2n-game.nso")

        def fail(src, dst):
            if dst == locked:
                raise PermissionError("file is in use")
            return replace(src, dst)

        with mock.patch.object(fetch.os, "replace", side_effect=fail):
            with self.assertRaises(PermissionError):
                install(self.new_archive, self.checkout, "new-digest")
        self.assert_old()

    def test_unclean_exit_recovers_on_bundled_validation(self):
        result = subprocess.run([sys.executable, "-I", "-B", "-X", "utf8", __file__,
                                 "interrupt", str(self.checkout), str(self.new_archive)], check=False)
        self.assertEqual(result.returncode, 23)
        self.assertTrue((self.checkout / fetch.TOOLKIT_JOURNAL).is_dir())
        self.assertTrue(fetch.toolkit_installed(str(self.checkout), COMMIT, "old-digest"))
        self.assert_old()
        install(self.new_archive, self.checkout, "new-digest")
        self.assertTrue(fetch.toolkit_installed(str(self.checkout), COMMIT, "new-digest"))

    def test_engine_start_recovers_interrupted_install(self):
        result = subprocess.run([sys.executable, "-I", "-B", "-X", "utf8", __file__,
                                 "interrupt", str(self.checkout), str(self.new_archive)], check=False)
        self.assertEqual(result.returncode, 23)
        subprocess.run([sys.executable, "-I", "-B", "-X", "utf8",
                        str(ROOT / "tools/engine/o2n_engine.py"), "--repo", str(self.checkout), "hello"],
                       capture_output=True, check=False)
        self.assert_old()

    def test_parallel_installers(self):
        processes = [subprocess.Popen([sys.executable, "-I", "-B", "-X", "utf8", __file__,
                                       "publish", str(self.checkout), str(self.new_archive)])
                     for _ in range(3)]
        for process in processes:
            self.assertEqual(process.wait(timeout=30), 0)
        self.assertTrue(fetch.toolkit_installed(str(self.checkout), COMMIT, "new-digest"))
        self.assertEqual(self.extra.read_bytes(), b"personal data")

    def test_damaged_or_unrelated_journal_cannot_replace_user_files(self):
        journal = self.checkout / fetch.TOOLKIT_JOURNAL
        journal.mkdir()
        state = journal / "state.json"
        for record in ({"kind": "missing", "name": "settings.ini"},
                       {"kind": "file", "name": "build/o2n-game.nso", "sha256": "0" * 64}):
            (self.checkout / "settings.ini").write_bytes(b"personal")
            (journal / "0").write_bytes(b"damaged")
            state.write_text(json.dumps([record]), encoding="utf-8")
            with self.assertRaises(fetch.Failure):
                fetch.recover_toolkit(str(self.checkout))
            self.assertEqual((self.checkout / "settings.ini").read_bytes(), b"personal")
            self.assertEqual((self.checkout / "build/o2n-game.nso").read_bytes(), b"old runtime")

    def test_failed_restore_keeps_journal_for_retry(self):
        result = subprocess.run([sys.executable, "-I", "-B", "-X", "utf8", __file__,
                                 "interrupt", str(self.checkout), str(self.new_archive)], check=False)
        self.assertEqual(result.returncode, 23)
        with mock.patch.object(fetch.os, "replace", side_effect=PermissionError("busy")):
            with self.assertRaises(PermissionError):
                fetch.recover_toolkit(str(self.checkout))
        self.assertTrue((self.checkout / fetch.TOOLKIT_JOURNAL).is_dir())
        fetch.recover_toolkit(str(self.checkout))
        self.assert_old()


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] in ("interrupt", "publish"):
        worker(sys.argv[2], sys.argv[3], sys.argv[1] == "interrupt")
    else:
        unittest.main()
