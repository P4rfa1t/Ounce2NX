"""Regression coverage for the Windows host-tool workflows."""

from contextlib import nullcontext, redirect_stdout
import hashlib
from io import StringIO
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch
import zipfile


REPO = Path(__file__).resolve().parents[1]
for folder in ("scripts", "tools/engine", "tools/host", "tools/shaders"):
    sys.path.insert(0, str(REPO / folder))

import o2n_card
import o2n_engine
import o2n_fetch
import o2n_movies
import o2n_shbuild
import o2n_shextract


class TemporaryTreeTests(unittest.TestCase):
    def setUp(self):
        tree = tempfile.TemporaryDirectory()
        self.addCleanup(tree.cleanup)
        self.root = Path(tree.name)


class EngineTests(TemporaryTreeTests):
    def test_build_nsp_with_and_without_sync(self):
        nsp = self.root / "sample.nsp"
        nsp.write_bytes(b"package")
        packer = Mock()
        info = {"folder": "sample"}
        engine = o2n_engine
        for sync_available in (False, True):
            with self.subTest(sync_available=sync_available):
                system = SimpleNamespace(path=os.path)
                if sync_available:
                    system.sync = Mock()
                with patch.multiple(engine, os=system, profile_dir=Mock(return_value="profile"),
                                    check_output=Mock(), refuse_wrong_dump=Mock(),
                                    game_info=Mock(return_value=info), emit=Mock(),
                                    script=Mock(return_value=packer), scripts_output=nullcontext,
                                    nsp_path=Mock(return_value=nsp)):
                    self.assertEqual(engine.cmd_build_nsp(["sample"]), {"nsp": nsp, "size": 7})
                    packer.cmd_pack.assert_called_once_with(["profile"])
                    self.assertEqual([c.kwargs["done"] for c in engine.emit.call_args_list], [0, 1])
                if sync_available:
                    system.sync.assert_called_once_with()
                packer.reset_mock()

    def test_version_from_exefs(self):
        packer = o2n_engine.script("pack_game", "pack-game.py")
        cases = {
            r"R:\dump\updates\42\exefs": 42,
            "R:\\dump\\updates\\42\\exefs\\": 42,
            "/dump/updates/42/exefs/": 42,
            "updates/42/exefs": 42,
            r"R:\dump\base\exefs": 0,
            "/dump/base/exefs/": 0,
            "/dump/updates/42/exefs-copy": 0,
        }
        for path, expected in cases.items():
            with self.subTest(path=path):
                self.assertEqual(packer.version_from_exefs(path), expected)

    def test_explicit_keys_path_expands_home(self):
        with patch.dict(os.environ, O2N_KEYS="~/keys/custom.keys"):
            self.assertEqual(o2n_engine.keys_path(), os.path.expanduser("~/keys/custom.keys"))

    def test_uam_changed_resolves_windows_executable(self):
        uam = self.root / "external" / "bin" / "o2n-uam"
        uam.parent.mkdir(parents=True)
        exe = uam.with_suffix(".exe")
        for path in (uam, exe):
            path.touch()
        root = str(self.root)
        with patch.object(o2n_shbuild, "os", SimpleNamespace(path=os.path, name="nt")), \
                patch.multiple(o2n_engine, REPO=root, shbuild_mod=lambda: o2n_shbuild), \
                patch.object(o2n_shbuild, "uam_reaches", return_value=True) as reaches:
            self.assertEqual(o2n_shbuild.uam_path(root, str(uam)), str(exe))
            self.assertTrue(o2n_engine.uam_changed("sample", {"uam": "old", "uam_id": "id"}))
            reaches.assert_called_once_with(str(exe), "old", "id")

    def test_uam_changed_reads_utf8_tools_stamp(self):
        build = self.root / "build"
        build.mkdir()
        (build / "tools.json").write_text('{"uam":"old","uam_id":"工具"}', encoding="utf-8")
        self.assertEqual(o2n_engine.read_tools_stamp(build), ("old", "工具"))

    def make_dump(self, folder, build_id):
        exefs = folder / "exefs"
        exefs.mkdir(parents=True)
        (folder / "romfs").mkdir()
        (exefs / "main.npdm").touch()
        module = bytearray(0x70)
        module[:4] = b"NSO0"
        module[0x40:0x60] = build_id
        (exefs / "main").write_bytes(module)
        return exefs

    def test_scan_dump_validates_flat_and_base_merged_update(self):
        profile = self.root / "profile"
        profile.mkdir()
        build_id = b"\x42" * 32
        (profile / "profile.ini").write_text(f"version = 42\nmodule_id = main {build_id.hex()}\n",
                                             encoding="utf-8")
        info = {"folder": "sample", "version": 42, "versions": [42], "several_versions": False}
        flat = self.root / "flat"
        nested = self.root / "nested"
        flat_exefs = self.make_dump(flat, build_id)
        base_exefs = self.make_dump(nested / "base", build_id)
        with patch.object(o2n_engine, "profile_dir", return_value=str(profile)):
            for path, root, exefs, named in ((flat, flat, flat_exefs, None),
                                             (nested, nested, base_exefs, None),
                                             (base_exefs, nested, base_exefs, 0)):
                with self.subTest(path=path):
                    found_root, candidates, picked = o2n_engine.scan_dump(info, str(path))
                    self.assertEqual((found_root, picked), (str(root), named))
                    self.assertEqual(candidates, [{"version": None, "exefs": str(exefs),
                                                   "ok": True, "detail": str(exefs)}])
            wrong = self.root / "wrong"
            self.make_dump(wrong / "base", b"\x01" * 32)
            _, candidates, _ = o2n_engine.scan_dump(info, str(wrong))
            self.assertEqual(len(candidates), 1)
            self.assertFalse(candidates[0]["ok"])

    def test_shader_extraction_caps_default_and_explicit_windows_workers(self):
        exefs = self.root / "exefs"
        exefs.mkdir()
        (exefs / "main").touch()
        romfs = self.root / "romfs"
        romfs.mkdir()
        with patch.object(o2n_shextract.os, "cpu_count", return_value=128), \
                patch.object(o2n_shextract.cf, "ProcessPoolExecutor", side_effect=InterruptedError) as pool:
            for platform, options, expected in (("nt", [], 61), ("nt", ["-j", "100"], 61),
                                                ("nt", ["-j", "8"], 8), ("posix", [], 128)):
                with self.subTest(platform=platform, options=options), \
                        patch.object(o2n_shextract.os, "name", platform), \
                        patch.object(sys, "argv", ["extract", *options, str(exefs), str(romfs),
                                                   str(self.root / "out")]):
                    with self.assertRaises(InterruptedError):
                        o2n_shextract.main()
                    pool.assert_called_once_with(expected)
                    pool.reset_mock()


class LocalCardTests(TemporaryTreeTests):
    def setUp(self):
        super().setUp()
        self.card = o2n_card.LocalCard(self.root)
        self.path = o2n_card.ROOT + "/save.bin"
        self.destination = Path(self.card.at(self.path))
        self.destination.parent.mkdir(parents=True)
        self.destination.write_bytes(b"old")
        self.source = self.root / "source.bin"
        self.source.write_bytes(b"new")

    def test_promotes_card_upload_with_one_atomic_replace(self):
        replace = os.replace

        def promote(src, dst):
            self.assertEqual(Path(src).read_bytes(), b"new")
            self.assertEqual(Path(dst).read_bytes(), b"old")
            return replace(src, dst)

        with patch.object(o2n_card.os, "replace", side_effect=promote) as call, \
                redirect_stdout(StringIO()):
            self.card.put(self.source, self.path, full=True)
        part = self.card.at(self.card.part_of(self.path))
        call.assert_called_once_with(part, str(self.destination))
        self.assertEqual(self.destination.read_bytes(), b"new")
        self.assertFalse(Path(part).exists())

    def test_failed_replace_keeps_previous_file(self):
        with patch.object(o2n_card.os, "replace", side_effect=PermissionError):
            with self.assertRaises(PermissionError):
                self.card.put(self.source, self.path, full=True)
        self.assertEqual(self.destination.read_bytes(), b"old")
        self.assertEqual(Path(self.card.at(self.card.part_of(self.path))).read_bytes(), b"new")

    def test_windows_path_boundaries(self):
        for name in ("../escape", r"path\escape", "R:escape", "name:stream", "dir./file", "dir /file"):
            with self.subTest(name=name), patch.object(o2n_card.os, "name", "nt"):
                with self.assertRaises(o2n_card.CardError):
                    self.card.at(o2n_card.ROOT + "/" + name)
        with patch.object(o2n_card.os, "name", "nt"):
            for path in ("//server/share", "R:relative"):
                with self.assertRaises(o2n_card.CardError):
                    self.card.at(path)
            with self.assertRaises(o2n_card.CardError):
                o2n_card.LocalCard("R:relative")

    def test_link_cannot_escape_owned_subtree(self):
        link = self.destination.parent / "link"
        outside = self.destination.parent.with_name(self.destination.parent.name + "-other")
        outside.mkdir()
        if os.name == "nt":
            import _winapi
            _winapi.CreateJunction(str(outside), str(link))
        else:
            link.symlink_to(outside, target_is_directory=True)
        aliases = [o2n_card.ROOT, o2n_card.ROOT.replace("/ounce2nx", "//ounce2nx")]
        if os.name == "nt":
            aliases.append(o2n_card.ROOT.upper())
        for alias in aliases:
            with self.subTest(alias=alias), self.assertRaises(o2n_card.CardError):
                self.card.at(alias + "/link/file")


class MovieCacheTests(TemporaryTreeTests):
    def test_changed_same_size_movie_is_extracted_and_encoded_again(self):
        original = self.root / "movie.bin"
        src = str(self.root / "extracted.webm")
        dst = str(self.root / "encoded.webm")
        movie = o2n_movies.Movie("movie.bin", original.name, 10, 2, 6)
        movie.info["video"] = {"width": 1280, "height": 720, "r_frame_rate": "30/1"}
        options = SimpleNamespace(max=(1280, 720), crf=30, speed=4, fps=30, max_rate=4)

        def encode(_options, _movie, source, output, digest):
            data = Path(source).read_bytes()
            self.assertEqual(digest, hashlib.sha256(data).hexdigest())
            Path(output).write_bytes(data.upper())

        def process(data):
            original.write_bytes(b"xx" + data + b"yy")
            o2n_movies.extract(self.root, movie, src)
            o2n_movies.encode(options, movie, src, dst)
            self.assertEqual(Path(dst).read_bytes(), data.upper())

        with patch.object(o2n_movies, "encode_now", side_effect=encode) as encoder:
            process(b"first!")
            with patch.object(o2n_movies.os, "replace", wraps=os.replace) as replace:
                process(b"first!")
                replace.assert_not_called()
            self.assertEqual(encoder.call_count, 1)
            process(b"second")
            self.assertEqual(encoder.call_count, 2)
        stamp = json.loads(Path(dst + ".json").read_text(encoding="utf-8"))
        self.assertEqual(stamp["src_sha256"], hashlib.sha256(b"second").hexdigest())

    def test_interrupted_encode_invalidates_the_previous_stamp(self):
        src, dst = (str(self.root / name) for name in ("src.webm", "enc.webm"))
        movie = o2n_movies.Movie("src.webm", "src.webm", 6, 0, 6)
        movie.info["video"] = {"width": 1280, "height": 720, "r_frame_rate": "30/1"}
        options = SimpleNamespace(max=(1280, 720), crf=30, speed=4, fps=30, max_rate=4)

        def encode(_options, _movie, source, output, _digest):
            data = Path(source).read_bytes()
            Path(output).write_bytes(data.upper())
            if data == b"second":
                raise InterruptedError

        with patch.object(o2n_movies, "encode_now", side_effect=encode) as encoder:
            Path(src).write_bytes(b"first!")
            o2n_movies.encode(options, movie, src, dst)
            Path(src).write_bytes(b"second")
            with self.assertRaises(InterruptedError):
                o2n_movies.encode(options, movie, src, dst)
            self.assertFalse(Path(dst + ".json").exists())
            Path(src).write_bytes(b"first!")
            o2n_movies.encode(options, movie, src, dst)
            self.assertEqual(encoder.call_count, 3)
        self.assertEqual(Path(dst).read_bytes(), b"FIRST!")

    def test_remote_source_is_reused_only_with_matching_digest(self):
        src, dst = (str(self.root / name) for name in ("src.webm", "enc.webm"))
        movie = o2n_movies.Movie("src.webm", "src.webm", 6, 0, 6)
        digest = hashlib.sha256(b"second").hexdigest()
        options = SimpleNamespace(remote="encoder", remote_dir="scratch")
        for have, upload in ((hashlib.sha256(b"first!").hexdigest(), True), (digest, False)):
            def remote(cmd):
                if cmd[-1].startswith("sha256sum "):
                    return have + "  -\n"
                if cmd[-1] == dst + ".part":
                    Path(cmd[-1]).write_bytes(b"encoded")
                return ""

            with self.subTest(upload=upload), \
                    patch.object(o2n_movies, "packets", return_value=({}, [], {})), \
                    patch.object(o2n_movies, "ffmpeg_args", return_value=(["ffmpeg"], (0, 0))), \
                    patch.object(o2n_movies, "run", side_effect=remote) as run:
                o2n_movies.encode_now(options, movie, src, dst, digest)
                uploads = [c.args[0] for c in run.call_args_list if c.args[0][:3] == ["scp", "-q", src]]
                self.assertEqual(bool(uploads), upload)
                self.assertEqual(Path(dst).read_bytes(), b"encoded")

    def test_movie_run_applies_windows_encoding_and_creation_flags(self):
        argv = ["ffprobe", "sample.webm"]
        flag = 0x08000000
        response = subprocess.CompletedProcess(argv, 0, "视频", "")
        with patch.object(o2n_movies.os, "name", "nt"), \
                patch.object(subprocess, "CREATE_NO_WINDOW", flag, create=True), \
                patch.object(subprocess, "run", return_value=response) as run:
            self.assertEqual(o2n_movies.run(argv, timeout=10), "视频")
        run.assert_called_once_with(argv, timeout=10, capture_output=True, encoding="utf-8",
                                    errors="replace", creationflags=flag)


class BundledToolkitTests(TemporaryTreeTests):
    def setUp(self):
        super().setUp()
        self.commit = "a" * 40
        self.parent = self.root / "installed"
        self.target = self.parent / "checkouts" / ("app-" + self.commit[:12])
        self.target.mkdir(parents=True)
        (self.target / o2n_fetch.SOURCE_FILE).write_text(json.dumps({"commit": self.commit}),
                                                        encoding="utf-8")
        self.payload = self.root / "payload"
        self.payload.mkdir()
        (self.payload / "source.zip").touch()  # The existing checkout needs no source unpack.
        self.assets = dict.fromkeys((*o2n_fetch.TOOLKIT_CRITICAL, "external/bin/o2n-mtp.exe"), b"asset")

    def make_payload(self):
        hashes = {name: hashlib.sha256(data).hexdigest() for name, data in self.assets.items()}
        manifest = dict(commit=self.commit, os="windows", arch="x86_64", files=hashes)
        with zipfile.ZipFile(self.payload / "toolkit.zip", "w") as archive:
            archive.writestr("manifest.json", json.dumps(manifest))
            for name, data in self.assets.items():
                archive.writestr(name, data)
        payload = dict(owner="owner", repo="app", commit=self.commit, python="python")
        for key in ("source", "toolkit"):
            name = key + ".zip"
            payload[key] = name
            payload[key + "_sha256"] = o2n_fetch.file_sha256(self.payload / name)
        (self.payload / "payload.json").write_text(json.dumps(payload), encoding="utf-8")

    def install(self):
        with patch.object(o2n_fetch, "system_tag", return_value=("windows", "x86_64")), \
                patch.object(o2n_fetch, "install_python", return_value="python"), \
                patch.object(o2n_fetch, "emit"):
            return o2n_fetch.cmd_bundled([self.payload, self.parent])

    def test_matching_stamp_is_reinstalled_when_files_are_missing(self):
        self.make_payload()
        self.install()
        stamp = self.target / o2n_fetch.TOOLKIT_FILE
        for name in self.assets:
            with self.subTest(name=name):
                path = self.target / name
                old_stamp = stamp.read_bytes()
                path.unlink()
                self.assertEqual(stamp.read_bytes(), old_stamp)
                self.install()
                self.assertEqual(path.read_bytes(), self.assets[name])
        with patch.object(o2n_fetch, "install_toolkit") as install:
            self.install()
            install.assert_not_called()

    def test_archive_missing_switch_artifact_is_rejected(self):
        missing = "build/o2n-game.nso"
        del self.assets[missing]
        self.make_payload()
        with self.assertRaises(o2n_fetch.Failure) as ctx:
            self.install()
        self.assertEqual(ctx.exception.code, "bad_toolkit")
        self.assertIn(missing, str(ctx.exception))
        self.assertFalse((self.target / o2n_fetch.TOOLKIT_FILE).exists())


if __name__ == "__main__":
    unittest.main()
