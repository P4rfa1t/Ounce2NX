"""Dictionary selection and archive validation without game files."""
from pathlib import Path
import struct
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
import sys
sys.path.insert(0, str(ROOT / 'tools/shaders'))
import o2n_shextract as extract


@unittest.skipIf(extract._zstd is None, 'Python zstd module required')
class DictionaryTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.romfs = Path(self.tmp.name)
        self.archive = self.romfs / 'Pack/ZsDic.pack.zs'
        self.archive.parent.mkdir()
        samples = [('shader data record %d: %s' % (i, 'terrain texture material ' * 12)).encode()
                   for i in range(128)]
        self.dictionary = extract._zstd.train_dict(samples, 512)

    def tearDown(self):
        extract.set_zstd_dictionaries([])
        self.tmp.cleanup()

    def archive_bytes(self, endian='<'):
        raw = self.dictionary.dict_content
        data = bytearray(0x100 + len(raw))
        data[:4] = b'SARC'
        struct.pack_into(endian + 'HHIIHH', data, 4, 0x14, 0xfeff, len(data), 0x100, 0x100, 0)
        data[0x14:0x18] = b'SFAT'
        struct.pack_into(endian + 'HHI', data, 0x18, 12, 1, 0x65)
        struct.pack_into(endian + 'IIII', data, 0x20, 0, 0, 0, len(raw))
        data[0x30:0x34] = b'SFNT'
        struct.pack_into(endian + 'HH', data, 0x34, 8, 0)
        data[0x100:] = raw
        return data

    def write_archive(self, data):
        self.archive.write_bytes(extract._zstd.compress(data))

    def test_select_dictionary_and_decode_both_byte_orders(self):
        message = b'terrain texture material ' * 50
        frame = extract._zstd.compress(message, zstd_dict=self.dictionary)
        for endian in ('<', '>'):
            with self.subTest(endian=endian):
                self.write_archive(self.archive_bytes(endian))
                contents = extract.load_zstd_dictionaries(self.romfs)
                self.assertEqual(contents, [self.dictionary.dict_content])
                self.assertEqual(extract.zstd_decompress(frame), message)

    def test_dlc_archive_adds_its_dictionaries(self):
        message = b'terrain texture material ' * 50
        frame = extract._zstd.compress(message, zstd_dict=self.dictionary)
        dlc = self.romfs / 'dlc'
        (dlc / 'Pack').mkdir(parents=True)
        (dlc / 'Pack/ZsDic.pack.zs').write_bytes(extract._zstd.compress(self.archive_bytes()))
        self.assertEqual(extract.load_zstd_dictionaries(self.romfs), [])
        contents = extract.load_zstd_dictionaries(self.romfs, dlc)
        self.assertEqual(contents, [self.dictionary.dict_content])
        self.assertEqual(extract.zstd_decompress(frame), message)
        self.write_archive(self.archive_bytes())  # the same one in both: loaded once
        self.assertEqual(extract.load_zstd_dictionaries(self.romfs, dlc),
                         [self.dictionary.dict_content])

    def test_dictionary_free_frames_still_work(self):
        data = b'ordinary shader data' * 100
        self.assertEqual(extract.zstd_decompress(extract._zstd.compress(data)), data)

    def test_missing_dictionary_has_actionable_error(self):
        frame = extract._zstd.compress(b'terrain texture ' * 50, zstd_dict=self.dictionary)
        with self.assertRaisesRegex(RuntimeError, 'Pack/ZsDic.pack.zs'):
            extract.zstd_decompress(frame)

    def test_out_of_bounds_member_is_rejected(self):
        data = self.archive_bytes()
        struct.pack_into('<I', data, 0x2c, len(data))
        self.write_archive(data)
        with self.assertRaisesRegex(ValueError, 'outside its archive'):
            extract.load_zstd_dictionaries(self.romfs)

    def test_absent_archive_resets_previous_game(self):
        extract.set_zstd_dictionaries([self.dictionary.dict_content])
        self.assertEqual(extract.load_zstd_dictionaries(self.romfs), [])
        self.assertEqual(extract._ZSTD_DICTS, {})


if __name__ == '__main__':
    unittest.main()
