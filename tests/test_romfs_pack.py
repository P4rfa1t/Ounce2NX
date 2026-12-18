"""Packed RomFS format, caching, card publishing and copy records."""

from contextlib import redirect_stdout
from io import StringIO
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


REPO = Path(__file__).resolve().parents[1]
for folder in ("scripts", "tools/host", "tools/engine"):
    sys.path.insert(0, str(REPO / folder))

import o2n_engine as engine
import o2n_romfs_pack as pack
import sdftp


HIDE = ("hidden", "nested/only_hidden/file")
MOVIE = "nested/\u96ea/\u6620\u753b.bin"
PAYLOAD = bytes((i * 37 + 11) & 255 for i in range(6300))


class RomfsPackTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.romfs = self.root / "dump" / "romfs"
        self.out = self.root / "work"
        for name in ("nested/\u96ea", "nested/empty_dir", "hidden", "nested/only_hidden"):
            (self.romfs / name).mkdir(parents=True)
        for name, data in ((MOVIE, PAYLOAD), ("nested/empty", b""), ("z.txt", b"root"),
                           ("hidden/data", b"hidden"), ("nested/only_hidden/file", b"hidden")):
            (self.romfs / name).write_bytes(data)

    def build(self, out=None, chunk_size=451, hide=HIDE):
        with pack.packed_image(self.romfs, out or self.out, hide=hide, chunk_size=chunk_size,
                               progress=None) as manifest:
            return manifest

    def test_chunk_layout_hide_and_cache(self):
        first = self.build()
        self.assertGreater(len(first.sizes), 1)
        self.assertEqual(first.sizes[:-1], (451,) * (len(first.sizes) - 1))
        self.assertEqual(first.total_size, sum(first.sizes))
        self.assertEqual(pack.parse_manifest((self.out / pack.MANIFEST).read_bytes()), first)
        image = b"".join((self.out / name).read_bytes() for name, _ in first.chunks())
        header = struct.unpack_from("<10Q", image)
        self.assertEqual(header[0], 0x50)
        self.assertEqual(header[-1], 0x200)
        self.assertEqual(image[0x200:0x200 + len(PAYLOAD)], PAYLOAD)
        self.assertIn(b"empty_dir", image)
        self.assertNotIn(b"only_hidden", image)
        self.assertNotIn(b"hidden", image)
        self.assertEqual(self.build(), first)
        self.assertEqual(self.build(hide=reversed(HIDE)), first)

        source = self.romfs / "z.txt"
        stamp = source.stat()
        source.write_bytes(b"edit")
        os.utime(source, ns=(stamp.st_atime_ns, stamp.st_mtime_ns + 1_000_000_000))
        changed = self.build()
        self.assertNotEqual(changed.id, first.id)
        self.assertEqual(changed.total_size, first.total_size)
        self.assertTrue(all(not (self.out / name).exists() for name, _ in first.chunks()))
        chunk = self.out / next(changed.chunks())[0]
        chunk.write_bytes(b"truncated")
        rebuilt = self.build()
        self.assertNotEqual(rebuilt.id, changed.id)
        self.assertEqual(rebuilt.total_size, changed.total_size)
        self.assertNotEqual(self.build(hide=()).total_size, rebuilt.total_size)

    def test_failed_build_keeps_published_generation(self):
        old = self.build()
        (self.romfs / "z.txt").write_bytes(b"longer source")
        with patch.object(pack._ChunkWriter, "write", side_effect=OSError("write failed")):
            with self.assertRaisesRegex(OSError, "write failed"):
                self.build()
        self.assertEqual(pack.parse_manifest((self.out / pack.MANIFEST).read_bytes()), old)
        self.assertTrue(all((self.out / name).stat().st_size == size for name, size in old.chunks()))
        with self.assertRaisesRegex(ValueError, "maximum is 64"):
            self.build(chunk_size=1)
        self.assertEqual(pack.parse_manifest((self.out / pack.MANIFEST).read_bytes()), old)

    def test_manifest_validation(self):
        manifest = pack.Manifest("0123456789abcdef", 25, 20, (20, 5))
        text = manifest.encode()
        self.assertEqual(pack.parse_manifest(text.replace(b"\n", b"\r\n")), manifest)
        for bad in (text + b"chunk_0 = 20\n", text + b"chunk_2 = 5\n",
                    text.replace(b"25", b"24"), text.replace(b"chunks = 2", b"chunks = 65"),
                    text.replace(b"abcdef", b"ABCDEF"), text.replace(b"chunk_1 = 5", b"chunk_1 = 0"),
                    text.replace(b"chunk_1 = 5", b"chunk_01 = 5"),
                    text.replace(b"chunk_1 = 5", b"chunk_1 = 18446744073709551616")):
            with self.subTest(data=bad):
                with self.assertRaises(ValueError):
                    pack.parse_manifest(bad)

    def test_cli_and_host_c(self):
        compiler = os.environ.get("CC") or shutil.which("gcc") or shutil.which("cc")
        if not compiler:
            self.skipTest("a C compiler is needed for the host RomFS test")
        one, split = self.root / "one", self.root / "split"
        result = subprocess.run(
            [sys.executable, "-I", "-B", str(REPO / "tools/host/o2n_romfs_pack.py"),
             str(self.romfs), str(one), "--hide", HIDE[0], "--hide", HIDE[1]],
            check=True, capture_output=True, text=True, encoding="utf-8")
        self.assertIn("1 chunks", result.stdout)
        # 149 bytes splits both the file partition and some metadata records.
        self.build(split, chunk_size=149)
        dump = self.root / "discovery"
        exefs = dump / "base" / "exefs"
        exefs.mkdir(parents=True)
        for name in ("main", "main.npdm", "rtld"):
            (exefs / name).touch()
        (dump / "updates" / "12.off" / "romfs").mkdir(parents=True)
        (dump / "updates" / "9" / "romfs").mkdir(parents=True)
        (dump / "updates" / "9" / pack.IMAGE_DIR).mkdir()
        (dump / "base" / pack.IMAGE_DIR).mkdir()
        (dump / "base" / pack.IMAGE_DIR / pack.MANIFEST).touch()
        binary = self.root / ("romfs-image.exe" if os.name == "nt" else "romfs-image")
        sources = ["tests/romfs_image.c", "src/common/romfs.c", "src/common/dump.c",
                   "src/common/util.c"]
        subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Iinclude",
                        *sources, "-o", str(binary)], check=True, cwd=REPO)
        subprocess.run([str(binary), str(one), str(split), dump.as_posix()], check=True)

    def setup_card(self):
        card_dir = self.root / "card"
        card_dir.mkdir()
        card = sdftp.o2n_card.LocalCard(str(card_dir))
        profile = self.root / "profiles" / "sample"
        profile.mkdir(parents=True)
        (profile / "profile.ini").write_bytes(
            ("name = Sample\nfolder = sample\ntitle_id = 1\nversion = 9\n" +
             "".join(f"romfs_hide = {name}\n" for name in HIDE)).encode())
        exefs = self.romfs.parent / "exefs"
        exefs.mkdir()
        (profile / "local.ini").write_bytes(f"exefs = {exefs}\n".encode("utf-8"))
        return card, profile, sdftp.romfs_destination("sample", 9)

    def test_packed_transfer_manifest_last_retry_and_force_loose(self):
        card, profile, dest = self.setup_card()
        image = dest + "/" + pack.IMAGE_DIR
        marker = image + "/" + pack.MANIFEST
        put = card.put
        paths = []

        def observe(local, remote, *args, **kwargs):
            paths.append(remote)
            return put(local, remote, *args, **kwargs)

        with redirect_stdout(StringIO()), patch.object(card, "put", side_effect=observe), \
                patch.object(sdftp, "ROMFS_PACK_THRESHOLD", 1):
            result = sdftp.cmd_push_romfs(card, [str(profile)], work_dir=self.out)
            manifest = sdftp.read_image_manifest(card, image)
            self.assertEqual(result, {"version": 9, "image_id": manifest.id})
            self.assertEqual(paths, [f"{image}/{name}" for name, _ in manifest.chunks()] + [marker])
            self.assertTrue(sdftp.image_complete(card, image, manifest.id))
            self.assertTrue((self.out / "romfs-img" / pack.CACHE).exists())
            self.assertFalse(card.exists(image + "/" + pack.CACHE))
            old = (self.romfs / "z.txt").stat()
            (self.romfs / "z.txt").write_bytes(b"edited")
            os.utime(self.romfs / "z.txt", ns=(old.st_atime_ns, old.st_mtime_ns + 1_000_000_000))
            with patch.object(card, "put", side_effect=sdftp.o2n_card.CardError("interrupted")):
                with self.assertRaisesRegex(sdftp.o2n_card.CardError, "interrupted"):
                    sdftp.cmd_push_romfs(card, [str(profile)], work_dir=self.out)
            self.assertEqual(sdftp.read_image_manifest(card, image), manifest)
            new = sdftp.cmd_push_romfs(card, [str(profile)], work_dir=self.out)
            self.assertNotEqual(new["image_id"], manifest.id)
            loose = sdftp.cmd_push_romfs(card, [str(profile), "--loose-romfs"], work_dir=self.out)
            self.assertEqual(loose, {"version": 9, "image_id": None})
            self.assertFalse(card.exists(marker))
            self.assertTrue(card.is_dir(dest + "/romfs"))

    def test_engine_records_and_reconciles_complete_image(self):
        card, profile, dest = self.setup_card()
        image = dest + "/" + pack.IMAGE_DIR
        card.put_bytes(b"a" * 32 + b"\n", sdftp.ROOT + "/card-id")
        # A loose folder must not mask a missing chunk in a packed copy.
        card.mkdirs(dest + "/romfs")
        with redirect_stdout(StringIO()), patch.multiple(
                engine, games_dir=lambda: str(profile.parent), work_root=lambda: str(self.out),
                game_info=lambda folder: {"several_versions": False},
                copy_now=lambda info, folder: {"romfs": str(self.romfs)},
                refuse_wrong_dump=lambda info: None, title_icon=lambda info: None,
                with_card=lambda via, fn: fn(sdftp, card)), \
                patch.object(sdftp, "push_settings_app"):
            engine.cmd_push(["sample", "romfs", "--pack-romfs"], None)
            manifest = sdftp.read_image_manifest(card, image)
            record = engine.read_copied("sample")["romfs"]
            self.assertEqual(record["image_id"], manifest.id)
            self.assertEqual(record["version"], 9)
            self.assertEqual(engine.reconcile_copied(sdftp, card, ["sample"]), ({}, {}))
            chunk = image + "/" + next(manifest.chunks())[0]
            self.assertTrue(card.remove(chunk))
            self.assertEqual(engine.reconcile_copied(sdftp, card, ["sample"]),
                             ({"sample": ["romfs"]}, {}))
            self.assertNotIn("romfs", engine.read_copied("sample"))


if __name__ == "__main__":
    unittest.main()
