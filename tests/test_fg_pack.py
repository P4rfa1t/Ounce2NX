"""Exercise the engine's real --info check without a DLL or shader compiler."""

import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'third_party' / 'limitlessnx' / 'tools'
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(ROOT / 'tools' / 'engine'))
from lsfg_convert import abi, known, pack
import o2n_engine as engine


class FrameGenerationPack(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / (engine.FG_PACK_NAME + '.new')
        source, ref = next(iter(known.KNOWN.items()))
        self.source = bytes.fromhex(source)
        self.version = abi.abi()
        # One compute program and an aligned code section, with synthetic code.
        control = struct.pack('<4s6I', b'DKSH', 24, 256, 256, 24, 1, 5).ljust(256, b'\0')
        self.mods = {name: control + name.encode().ljust(256, b'\0') for name in ref['glsl']}

    def current(self, data):
        self.path.write_bytes(data)
        with patch.dict('os.environ', O2N_FG_CONVERT=str(TOOLS / 'lsfg_convert.py')):
            return engine.fg_pack_current(str(self.path))

    def test_compiler_output_can_differ_from_upstream(self):
        self.assertEqual(len(self.mods), 46)
        ref = known.KNOWN[self.source.hex()]['dksh']
        for name, module in self.mods.items():
            self.assertNotEqual(hashlib.sha256(module).hexdigest(), ref[name])
        self.assertTrue(self.current(pack.write(self.mods, self.version, self.source)))

    def test_wrong_identity_or_module_set(self):
        missing = self.mods.copy()
        missing.popitem()
        extra = dict(self.mods, unexpected=next(iter(self.mods.values())))
        for label, mods, version, source in (
                ('ABI', self.mods, bytes(32), self.source),
                ('source', self.mods, self.version, bytes(32)),
                ('missing', missing, self.version, self.source),
                ('extra', extra, self.version, self.source)):
            with self.subTest(label=label):
                self.assertFalse(self.current(pack.write(mods, version, source)))

    def test_invalid_dksh_even_with_correct_crc(self):
        name, module = next(iter(self.mods.items()))
        for label, bad in (('magic', b'xxxx' + module[4:]), ('short', b'DKSH'),
                           ('empty', b''), ('no code', module[:12] + bytes(4) + module[16:256])):
            with self.subTest(label=label):
                mods = {**self.mods, name: bad}
                self.assertFalse(self.current(pack.write(mods, self.version, self.source)))

    def test_duplicate_entry_cannot_hide_extra_module(self):
        name, module = next(iter(self.mods.items()))
        mods = {**self.mods, 'duplicate': module}
        data = pack.write(mods, self.version, self.source)
        data = data.replace(b'duplicate'.ljust(pack.NAME_SIZE, b'\0'),
                            name.encode().ljust(pack.NAME_SIZE, b'\0'), 1)
        self.assertFalse(self.current(data))

    def test_corrupt_pack(self):
        data = bytearray(pack.write(self.mods, self.version, self.source))
        data[-1] ^= 1
        self.assertFalse(self.current(data))
        self.assertFalse(self.current(data[:-1]))
