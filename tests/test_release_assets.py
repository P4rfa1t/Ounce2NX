import hashlib
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / "scripts"
sys.path.insert(0, str(SCRIPTS))
import o2n_avc_source


def load_release():
    spec = importlib.util.spec_from_file_location("release_files", SCRIPTS / "release-files.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class ReleaseAssetsTest(unittest.TestCase):
    def test_refresh_includes_added_assets_and_replaces_stale_sums(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            (folder / "tool.zip").write_bytes(b"tool")
            (folder / "patch.zip").write_bytes(b"patch")
            (folder / "SHA256SUMS").write_text("stale\n", encoding="utf-8")
            subprocess.run([sys.executable, "-I", str(SCRIPTS / "release-files.py"),
                            "--update-sums", temp], check=True)
            lines = (folder / "SHA256SUMS").read_text(encoding="utf-8").splitlines()
            self.assertEqual(lines, [hashlib.sha256(data).hexdigest() + "  " + name
                                     for name, data in (("patch.zip", b"patch"),
                                                        ("tool.zip", b"tool"))])

    def test_checks_coverage_after_late_upload(self):
        release = load_release()
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / 'tool.zip').write_bytes(b'tools')
            release.write_sums(tmp)
            (folder / 'extra-Patch.zip').write_bytes(b'patch')
            with self.assertRaises(SystemExit):
                release.check_sums(tmp)
            release.write_sums(tmp)
            release.check_sums(tmp)
            (folder / 'tool.zip').write_bytes(b'changed')
            with self.assertRaises(SystemExit):
                release.check_sums(tmp)

    def test_initial_release_includes_patch_archives(self):
        release = load_release()
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            patches = folder / 'parts' / 'patches'
            patches.mkdir(parents=True)
            for name in ('a-Patch.zip', 'b-Patch.zip'):
                with zipfile.ZipFile(patches / name, 'w') as archive:
                    archive.writestr('readme', name)
            out = folder / 'dist'
            with mock.patch.object(release, 'PARTS', {}), \
                    mock.patch.object(sys, 'argv', ['release-files', str(patches.parent), str(out)]):
                release.main()
            self.assertEqual((out / 'SHA256SUMS').read_text().splitlines(), [
                hashlib.sha256(p.read_bytes()).hexdigest() + '  ' + p.name for p in sorted(patches.iterdir())])

    def test_rejects_invalid_assets_without_replacing_sums(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            (folder / "SHA256SUMS").write_text("old\n", encoding="utf-8")
            (folder / "empty.zip").touch()
            with self.assertRaises(SystemExit):
                load_release().write_sums(temp)
            self.assertEqual((folder / "SHA256SUMS").read_text(), "old\n")

    def test_runtime_source_checksum_and_missing_source(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / o2n_avc_source.NAME
            with self.assertRaises(ValueError):
                o2n_avc_source.verify(path)
            path.write_bytes(b"source")
            with self.assertRaises(ValueError):
                o2n_avc_source.verify(path)
            with mock.patch.object(o2n_avc_source, "SHA256", hashlib.sha256(b"source").hexdigest()):
                self.assertEqual(o2n_avc_source.verify(path), os.fspath(path))


if __name__ == "__main__":
    unittest.main()
