"""Host regressions for movie packaging, local transfers and index checks."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
for directory in ('scripts', 'tools/engine', 'tools/host'):
    sys.path.insert(0, str(ROOT / directory))
import sdftp
import o2n_engine as engine
import o2n_movies as movies
import o2n_nup as nup


class HostChecks(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def test_encoder_contract(self):
        with patch.object(engine, 'movie_program', side_effect=lambda name: name), \
                patch.object(engine.subprocess, 'run') as run:
            run.return_value = subprocess.CompletedProcess([], 0, 'libvpx-vp9')
            self.assertEqual(engine.ffmpeg_check(), ('ffmpeg', 'ffprobe', None))
            run.side_effect = OSError('missing')
            self.assertTrue(engine.ffmpeg_check()[2])
        with patch.object(engine, 'movie_program', return_value=None):
            self.assertEqual(engine.ffmpeg_check()[:2], (None, None))

    def test_movie_transfer(self):
        src = self.root / 'romfs'
        src.mkdir()
        old = b'a' * 64
        new = b'converted' * 7 + b'!'
        (src / 'clip.bin').write_bytes(old)
        spool = self.root / 'spool'
        spool.write_bytes(new)
        pack = self.root / 'movies.pack'
        movies.write_pack(str(pack), [dict(path='clip.bin', file_size=len(old), offset=0,
                                           size=len(new), check=movies.fnv64(old[:movies.CHECK]),
                                           spool=str(spool))])
        prof = dict(folder='sample', exefs=str(self.root / 'exefs'), version=0, movie_pack=str(pack))
        for mode in ('loose', 'pack', 'indexed'):
            with self.subTest(mode=mode), patch.object(sdftp, 'read_romfs_hide', return_value=[]), \
                    patch.object(sdftp, 'pack_place', return_value=str(self.root / 'index')):
                dest = self.root / mode
                dest.mkdir()
                card = sdftp.o2n_card.LocalCard(str(dest))
                sdftp.push_image_romfs(card, prof, False, profile='sample', mode=mode,
                                       work_dir=str(self.root / 'work'))
                self.assertTrue(any(new in p.read_bytes() for p in dest.rglob('*') if p.is_file()))
                self.assertEqual((src / 'clip.bin').read_bytes(), old)
        pack.write_bytes(pack.read_bytes()[:-1])
        with self.assertRaises(movies.Error):
            movies.read_pack(pack)

    def test_download_components(self):
        for name in ('..', 'NUL.txt', 'a/b', 'c:', 'a\\b', 'x.', 'x '):
            with self.assertRaises(sdftp.o2n_card.CardError):
                sdftp.download_path(self.root, name)
        self.assertEqual(sdftp.download_path(self.root, 'game', 'log.txt'),
                         str(self.root.resolve() / 'game' / 'log.txt'))

    def test_linked_ancestor(self):
        folder = self.root / 'out'
        folder.mkdir()
        link = folder / 'updates'
        try:
            link.symlink_to(self.root, target_is_directory=True)
        except OSError:
            if os.name != 'nt':
                raise
            subprocess.run(['cmd.exe', '/c', 'mklink', '/J', str(link), str(self.root)], check=True)
        with self.assertRaises(nup.Error):
            nup.check_output_path(folder, link / '9' / 'romfs')
        with self.assertRaises(sdftp.o2n_card.CardError):
            sdftp.download_path(folder, 'updates', 'log.txt')

    @unittest.skipUnless(shutil.which('git') and shutil.which('bash'), 'git and bash required')
    def test_index_blob(self):
        scripts = self.root / 'scripts'
        scripts.mkdir()
        for name in ('check-public-tree.sh', 'check-public-content.py'):
            shutil.copy(ROOT / 'scripts' / name, scripts)
        env = {k: v for k, v in os.environ.items() if not k.startswith('GIT_')}
        for args in (['init', '-q'], ['config', 'core.autocrlf', 'false']):
            subprocess.run(['git', *args], cwd=self.root, env=env, check=True)
        target = self.root / 'space name'
        target.write_bytes(b'LNXNPACK')
        subprocess.run(['git', 'add', '--', target.name], cwd=self.root, env=env, check=True)
        target.write_bytes(b'clean')
        # On Windows, a bare 'bash' can select System32's WSL launcher
        # even when Git Bash is first on PATH.
        bash = shutil.which('bash')
        result = subprocess.run([bash, 'scripts/check-public-tree.sh', '--cached'],
                                cwd=self.root, env=env, capture_output=True)
        self.assertNotEqual(result.returncode, 0, result)
        self.assertIn(b'network pack', result.stderr, result)
        subprocess.run([bash, 'scripts/check-public-tree.sh'], cwd=self.root, env=env, check=True)
