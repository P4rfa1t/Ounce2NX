"""Regression coverage for the Windows host-tool workflows."""

from contextlib import nullcontext, redirect_stderr, redirect_stdout
import hashlib
from io import StringIO
import json
import os
from pathlib import Path
import struct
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


class RemoveGameTests(TemporaryTreeTests):
    def setUp(self):
        super().setUp()
        self.profile = self.root / "games" / "example"
        (self.profile / "patches").mkdir(parents=True)
        self.dump = self.root / "dump" / "exefs"
        self.dump.mkdir(parents=True)
        (self.dump / "main").write_bytes(b"fixture")
        (self.profile / "profile.ini").write_text("name = Example\nfolder = example\nversion = 0\n")
        (self.profile / "local.ini").write_text(f"exefs = {self.dump}\n", encoding="utf-8")
        # The state command loads the checkout's shader build helper.
        helper = Path("tools/shaders/o2n_shbuild.py")
        (self.root / helper.parent).mkdir(parents=True)
        (self.root / helper).write_bytes((REPO / helper).read_bytes())
        self.git("init", "-q")

    def git(self, *args):
        subprocess.run(["git", *args], cwd=self.root, check=True, capture_output=True)

    def engine(self, *args, error=None):
        env = dict(os.environ, O2N_WORK=str(self.root / "work"), O2N_OUTPUT=str(self.root / "out"))
        proc = subprocess.run([sys.executable, "-I", "-B", "-X", "utf8",
                               REPO / "tools/engine/o2n_engine.py", "--repo", self.root, *args],
                              env=env, capture_output=True, encoding="utf-8")
        events = [json.loads(line) for line in proc.stdout.splitlines()]
        self.assertEqual(proc.returncode, int(error is not None), (events, proc.stderr))
        self.assertEqual(events[-1], {"t": "end", "ok": error is None})
        if error:
            self.assertEqual(events[-2]["code"], error)
        else:
            return events[-2]["data"]

    def test_cleanup_then_remove_and_refresh(self):
        nsp = self.root / "out/titles/Example.nsp"
        nsp.parent.mkdir(parents=True)
        nsp.write_bytes(b"test")
        work = self.root / "work/example/extract"
        work.mkdir(parents=True)
        (work / "part").write_bytes(b"test")
        (work / "shader-images.txt").touch()
        (self.profile / "copied.json").write_text("{}")
        self.assertTrue(self.engine("state", "example")["remove"]["profile"])
        self.engine("remove-local", "example", "nsp,work")
        self.assertFalse(nsp.exists())
        self.assertFalse((work / "part").exists())
        self.assertTrue((work / "shader-images.txt").exists())
        self.assertEqual(self.engine("games")["games"][0]["folder"], "example")
        plan = self.engine("remove-local", "example", "profile", "--dry-run")
        self.assertEqual(plan["would"], [{"part": "profile", "path": str(self.profile)}])
        self.assertTrue(self.profile.exists())
        (self.profile / "profile.ini").chmod(0o444)
        self.assertTrue(self.engine("remove-local", "example", "profile")["profile_removed"])
        self.assertEqual(self.engine("games")["games"], [])
        self.assertFalse(self.profile.exists())
        self.assertEqual((self.dump / "main").read_bytes(), b"fixture")

    def test_tracked_custom_and_traversal_refused(self):
        extra = self.profile / "patches/custom.ini"
        extra.touch()
        self.engine("remove-local", "example", "profile", error="not_ours")
        extra.unlink()
        self.git("add", "games/example/profile.ini")
        self.assertFalse(self.engine("state", "example")["remove"]["profile"])
        self.engine("remove-local", "example", "profile", error="not_ours")
        self.engine("remove-local", "../example", "profile", error="bad_folder")
        self.assertTrue((self.profile / "local.ini").exists())

    def test_downloaded_checkout_requires_user_marker(self):
        (self.root / ".git").rename(self.root / "git-backup")
        self.engine("remove-local", "example", "profile", error="not_ours")
        with (self.profile / "profile.ini").open("a") as f:
            f.write(o2n_engine.USER_PROFILE + "\n")
        self.engine("remove-local", "example", "profile")
        self.assertEqual(self.engine("games")["games"], [])

    @unittest.skipUnless(os.name == "nt", "Windows sharing modes")
    def test_locked_config_reports_failure_and_can_retry(self):
        with (self.profile / "local.ini").open("rb"):
            self.engine("remove-local", "example", "profile", error="remove_failed")
        self.assertTrue((self.profile / "profile.ini").exists())
        self.engine("remove-local", "example", "profile")
        self.assertEqual(self.engine("games")["games"], [])

    def test_linked_profile_refused(self):
        target = self.root / "other"
        target.parent.mkdir(parents=True, exist_ok=True)
        self.profile.rename(target)
        self.profile.parent.mkdir(parents=True, exist_ok=True)
        if os.name == "nt":
            subprocess.run(["cmd", "/c", "mklink", "/J", str(self.profile).replace("/", "\\"),
                            str(target).replace("/", "\\")],
                           capture_output=True, check=True)
        else:
            self.profile.symlink_to(target, target_is_directory=True)
        self.engine("remove-local", "example", "profile", error="not_ours")
        self.assertTrue((target / "profile.ini").exists())


class GameTitleTests(TemporaryTreeTests):
    def test_localized_display_name_and_safe_filename(self):
        profile = self.root / "profile.ini"
        sdftp = o2n_engine.script("sdftp", "sdftp.py")
        for localized in ("", "测试 英雄之路"):
            profile.write_text("name = Test: Hero's Path\nfolder = sample\ntitle_id = 1\n"
                               f"name.zh-Hans = {localized}\n", encoding="utf-8")
            with redirect_stdout(StringIO()):
                folder, game_ini = sdftp.ini_text(str(profile))
            lines = game_ini.decode("utf-8").splitlines()
            self.assertIn("name = Test: Hero's Path", lines)
            self.assertEqual([line for line in lines if line.startswith("name.zh-Hans")],
                             [f"name.zh-Hans = {localized}"] if localized else [])
        for colon in (":", "\uA789"):
            nsp = sdftp.o2n_profile.nsp_path(REPO, f"Test{colon} Hero's Path", folder)
            self.assertEqual(Path(nsp).name, "Test Heros Path.nsp")


class TextureSizeTests(TemporaryTreeTests):
    def test_game_ini_includes_256_texture_size(self):
        profile = self.root / "profile.ini"
        profile.write_text("name = Test game\nfolder = test-game\n"
                           "title_id = 1\ntexture_size = 256\n", encoding="utf-8")
        sdftp = o2n_engine.script("sdftp", "sdftp.py")
        with redirect_stdout(StringIO()):
            folder, game_ini = sdftp.ini_text(str(profile))
        self.assertEqual(folder, "test-game")
        self.assertIn(b"texture_size = 256", game_ini.splitlines())


class ShaderSwapTests(TemporaryTreeTests):
    def test_game_ini_swap_boundary(self):
        profile = self.root / "profile.ini"
        profile.write_text("name = Test game\nfolder = test-game\ntitle_id = 1\n",
                           encoding="utf-8")
        patches = self.root / "patches"
        patches.mkdir()
        swap_file = patches / "shadow.ini"
        sdftp = o2n_engine.script("sdftp", "sdftp.py")
        limit = sdftp.SHADER_SWAP_MAX
        self.assertEqual(limit, 2048)
        swaps = [f"shader_swap = {i:016x} {i + limit:016x}" for i in range(1, limit + 2)]

        swap_file.write_text("\n".join(swaps[:limit]) + "\n", encoding="utf-8")
        with redirect_stdout(StringIO()):
            _, game_ini = sdftp.ini_text(str(profile))
        self.assertEqual([line.decode() for line in game_ini.splitlines()
                          if line.startswith(b"shader_swap = ")], swaps[:limit])

        swap_file.write_text("\n".join(swaps) + "\n", encoding="utf-8")
        err = StringIO()
        with redirect_stdout(StringIO()), redirect_stderr(err), self.assertRaises(SystemExit):
            sdftp.ini_text(str(profile))
        self.assertIn("2049 shader_swap lines; the runtime takes at most 2048", err.getvalue())


class SceneAntiAliasingTests(TemporaryTreeTests):
    def test_game_ini_includes_option_gated_scene_aa(self):
        profile = self.root / "profile.ini"
        profile.write_text("name = Test game\nfolder = test-game\ntitle_id = 1\n"
                           "option = aa:smaa_fast off Fast SMAA\n"
                           "scene_smaa_fast = @aa:smaa_fast on\n"
                           "option = aa:fxaa_console off Console FXAA\n"
                           "scene_fxaa_console = @aa:fxaa_console on\n", encoding="utf-8")
        sdftp = o2n_engine.script("sdftp", "sdftp.py")
        with redirect_stdout(StringIO()):
            _, game_ini = sdftp.ini_text(str(profile))
        self.assertIn(b"scene_smaa_fast = @aa:smaa_fast on", game_ini.splitlines())
        self.assertIn(b"scene_fxaa_console = @aa:fxaa_console on", game_ini.splitlines())


class PackNacpTests(TemporaryTreeTests):
    def test_fix_nacp_fills_empty_language_entries_and_preserves_save_sizes(self):
        packer = o2n_engine.script("pack_game", "pack-game.py")
        path = self.root / "control.nacp"
        tid = 1
        default_entry = bytearray(0x300)
        default_entry[:5] = b"Title"
        default_entry[0x200:0x209] = b"Publisher"
        localized_entry = bytearray(default_entry)
        localized_entry[:5] = b"Titre"
        sizes = (0x3E00000, 0x180000)
        limits = (4 << 30, 2 << 30)

        for localized in (False, True):
            with self.subTest(localized=localized):
                nacp = bytearray(0x4000)
                nacp[:0x300] = default_entry
                if localized:
                    nacp[2 * 0x300:3 * 0x300] = localized_entry
                struct.pack_into("<I", nacp, 0x302C, 0x0BFF)
                struct.pack_into("<Q", nacp, 0x3038, tid)
                struct.pack_into("<Qqq", nacp, 0x3078, tid, *sizes)
                path.write_bytes(nacp)

                self.assertEqual(packer.fix_nacp(path, tid, {}), sizes + limits)

                result = path.read_bytes()
                self.assertEqual(len(result), 0x4000)
                self.assertEqual(struct.unpack_from("<I", result, 0x302C)[0], 0x0000FFFF)
                for i in range(16):
                    with self.subTest(slot=i):
                        expected = localized_entry if localized and i == 2 else default_entry
                        self.assertEqual(result[i * 0x300:(i + 1) * 0x300], expected)
                self.assertEqual(result[0x3035], 1)
                self.assertEqual(struct.unpack_from("<qq", result, 0x3080), sizes)
                self.assertEqual(struct.unpack_from("<qq", result, 0x3148), limits)

    def test_localized_titles_use_nacp_order_and_preserve_publisher(self):
        packer = o2n_engine.script("pack_game", "pack-game.py")
        path = self.root / "control.nacp"
        data = bytearray(0x4000)
        data[:7] = b"Default"
        data[0x200:0x206] = b"Studio"
        path.write_bytes(data)
        packer.fix_nacp(path, 0, {"name.en-US": "US", "name.ja": "空", "name.ko": "하늘",
                                   "name.zh-Hant": "雲", "name.zh-Hans": "云"})
        result = path.read_bytes()
        titles = {0: "US", 2: "空", 12: "하늘", 13: "雲", 14: "云"}
        for i in range(16):
            start = i * 0x300
            expected = titles.get(i, "Default").encode().ljust(512, b"\0")
            self.assertEqual(result[start:start + 768], expected + b"Studio".ljust(256, b"\0"))
        with self.assertRaises(SystemExit):
            packer.fix_nacp(path, 0, {"name.ja": "空" * 171})
        self.assertEqual(path.read_bytes(), result)

    def test_localized_icons_fill_missing_languages_and_reject_invalid(self):
        packer = o2n_engine.script("pack_game", "pack-game.py")
        directory = self.root / "icons"
        directory.mkdir()
        default = (REPO / "src/settings/icon.jpg").read_bytes()
        # Add a valid JPEG comment segment to distinguish the localized icon.
        localized = default[:2] + b"\xff\xfe\x00\x03x" + default[2:]
        (directory / "icon_AmericanEnglish.dat").write_bytes(default)
        chinese = directory / "icon_SimplifiedChinese.dat"
        chinese.write_bytes(localized)
        profile = {"icon_dir": str(directory)}
        icons = packer.control_icons(profile)
        self.assertEqual(len(icons), 16)
        self.assertEqual(icons[chinese.name], localized)
        self.assertEqual(icons["icon_Japanese.dat"], default)
        output = self.root / "control"
        output.mkdir()
        packer.write_control_icons(profile, str(output))
        self.assertEqual({p.name: p.read_bytes() for p in output.iterdir()}, icons)
        chinese.write_bytes(b"not a JPEG")
        with redirect_stderr(StringIO()), self.assertRaises(SystemExit):
            packer.control_icons(profile)
        (directory / "icon_AmericanEnglish.dat").unlink()
        chinese.unlink()
        with redirect_stderr(StringIO()), self.assertRaises(SystemExit):
            packer.control_icons(profile)

    def test_fix_nacp_rejects_truncated_file(self):
        packer = o2n_engine.script("pack_game", "pack-game.py")
        path = self.root / "control.nacp"
        original = bytes(0x3FFF)
        path.write_bytes(original)

        with redirect_stderr(StringIO()) as stderr, self.assertRaises(SystemExit):
            packer.fix_nacp(path, 1, {})

        self.assertIn("truncated NACP", stderr.getvalue())
        self.assertEqual(path.read_bytes(), original)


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
            reaches.assert_called_once_with(str(exe), "old", "id", [])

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
                    pool.reset_mock()
                    with self.assertRaises(InterruptedError):
                        o2n_shextract.main()
                    pool.assert_called_once_with(expected, initializer=o2n_shextract.set_zstd_dictionaries,
                                                 initargs=([],))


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


class MovieProcessTests(TemporaryTreeTests):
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
