"""Shader code blocks: made ahead at a present, and smaller ones from the GPU arena's room when a
load finds none (o2n/codeblk.h, nvn_dk.c code_ahead, code_alloc, code_quick)."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from _c_sanitizers import can_link_sanitizer

ROOT = Path(__file__).resolve().parents[1]


def body(text, head):
    a = text.index(head)
    return text[a:text.index('\n}\n', a)]


class CodeBlocks(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
    def test_policy(self):
        flag = '-fsanitize=address,undefined'
        sanitizer_flags = [flag] if can_link_sanitizer('cc', flag) else []
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'codeblk'
            subprocess.run(['cc', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                            *sanitizer_flags, '-fno-omit-frame-pointer',
                            '-I', str(ROOT / 'include'), str(ROOT / 'tests/codeblk.c'),
                            '-o', str(binary)], check=True)
            r = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('codeblk passed', r.stdout)

    def test_runtime_uses_it(self):
        text = (ROOT / 'src/runtime/nvn_dk.c').read_text(encoding='utf-8')
        alloc = body(text, 'static bool code_alloc(uint32_t size, DkMemBlock *mb, uint32_t *off)\n{')
        # The block made ahead first, then the arena's room without waiting, then the old way.
        spare = alloc.index('g_code_spare')
        quick = alloc.index('code_quick(need)')
        wait = alloc.index('memblock_create(&mm)')
        self.assertLess(spare, quick)
        self.assertLess(quick, wait)
        quick_body = body(text, 'static bool code_quick(uint32_t need)\n{')
        self.assertIn('o2n_codeblk_smaller(bs, need)', quick_body)
        storage = body(text, 'static void *code_storage(')
        self.assertIn('o2n_slab_alloc(', storage)
        self.assertNotIn('arena_alloc(', storage)
        # Only the quiet arena path: no reclaim, no wait for memory.
        self.assertIn('code_storage(bs)', quick_body)
        self.assertNotIn('arena_alloc_reclaim', quick_body)
        ahead = body(text, 'static void code_ahead(void)\n{')
        self.assertIn('o2n_codeblk_ahead_due(', ahead)
        self.assertIn('code_storage(CODE_BLOCK)', ahead)
        self.assertNotIn('arena_alloc_reclaim', ahead)


if __name__ == '__main__':
    unittest.main()
