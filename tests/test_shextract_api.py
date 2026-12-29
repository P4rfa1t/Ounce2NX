import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "host"))

import o2n_placeholders
import o2n_shntex
import o2n_shextract as shx


class ShaderExtractorApiTests(unittest.TestCase):
    def test_lz4_pack_round_trip(self):
        for data in (b"", b"short", bytes(range(256)), b"ABCD" * 1024):
            with self.subTest(size=len(data)):
                packed = shx.lz4_pack(data)
                self.assertEqual(shx.lz4_block(packed, len(data)), data)
                self.assertEqual(shx.lz4_pack(data, tries=48), packed)
        self.assertLess(len(packed), len(data))

    def test_glslc_places_and_sections(self):
        data, h, ctl, code, code_offset = self.glslc_data()
        self.assertEqual(shx.glslc_places(data, h),
                         [(code_offset - len(ctl), len(ctl), code_offset, len(code))])
        self.assertEqual(shx.glslc_sections(data, h), [(ctl, code)])

        # A section of a different type is skipped, even with the same offsets.
        struct.pack_into("<I", data, h + 0xA8 + 8, 1)
        self.assertEqual(shx.glslc_places(data, h), [])
        self.assertEqual(shx.glslc_sections(data, h), [])

        # A GPU code section whose payload does not fit is malformed.
        struct.pack_into("<I", data, h + 0xA8 + 8, 0)
        struct.pack_into("<I", data, h + 0xA8 + 0x38, len(code) + 1)
        self.assertIsNone(shx.glslc_places(data, h))
        self.assertIsNone(shx.glslc_sections(data, h))

    def test_host_callers_use_restored_apis(self):
        data, _, _, code, code_offset = self.glslc_data()
        self.assertIn((code_offset, len(code)), o2n_placeholders.code_areas(data))
        self.assertIs(o2n_placeholders.shx.lz4_pack, shx.lz4_pack)

        header = bytearray(0x38)
        header[:4] = b"SHN!"
        struct.pack_into("<I", header, 4, len(header))
        blocks = (b"metadata", b"pointers", b"gpu code" * 128)
        rewritten = o2n_shntex.put(header, *blocks)
        self.assertEqual(shx.shn_blocks(rewritten), list(blocks))

    @staticmethod
    def glslc_data():
        h, section, payload = 7, 0xA8, 0x140
        ctl = bytearray(shx.KEY_CTL)
        ctl[:8] = shx.NVN2_CTL_MAGIC
        code = b"shader code"
        struct.pack_into("<I", ctl, 0x44, len(code))
        size = payload + len(ctl) + len(code)
        data = bytearray(h + size)
        data[h:h + 4] = shx.GLSLC_MAGIC
        struct.pack_into("<I", data, h + 0x30, shx.NVN2_VERSION)
        struct.pack_into("<I", data, h + 0x5C, size)
        struct.pack_into("<I", data, h + 0x64, 1)
        struct.pack_into("<3I", data, h + section, len(ctl) + len(code), payload, 0)
        struct.pack_into("<4I", data, h + section + 0x30, 0, len(ctl), len(code), len(ctl))
        data[h + payload:] = ctl + code
        return data, h, ctl, code, h + payload + len(ctl)
