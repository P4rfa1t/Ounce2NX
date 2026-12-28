"""The texture table's free slots, and the two places that must keep them right."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class SlotMap(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
    def test_the_same_slot_as_the_search_it_replaces(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'slotmap'
            subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'include'),
                            str(ROOT / 'tests/slotmap.c'), '-o', str(binary)], check=True)
            r = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_every_free_on_the_service_thread_clears_the_bit(self):
        text = (ROOT / 'src/runtime/nvn_dk.c').read_text(encoding='utf-8')
        a = text.index('static void tex_free(uint32_t slot)\n{')
        self.assertIn('o2n_slotmap_free(g_tex_map, slot - 1)', text[a:text.index('\n}\n', a)])
        self.assertEqual(text.count('o2n_slotmap_take(g_tex_map'), 1)


if __name__ == '__main__':
    unittest.main()
