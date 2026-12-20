"""Memory census lines: window blocks no live texture uses, texture_size levels kept mapped under
windows, and the GPU arena's budget (nvn_dk.c win_census, cut_log, arena_log)."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


def body(text, head):
    a = text.index(head)
    return text[a:text.index('\n}\n', a)]


class MemCensus(unittest.TestCase):
    def setUp(self):
        self.dk = (ROOT / 'src/runtime/nvn_dk.c').read_text(encoding='utf-8')

    def test_window_walk_on_the_service_thread_only(self):
        # Ranges are freed on the service thread (fine_free): only it walks them.
        self.assertIn('win_census_tick();', body(self.dk, 'static void present_reached('))
        log = body(self.dk, 'static void win_census_log(void)\n{')
        self.assertNotIn('ranges', log)
        self.assertIn('win_census_log();', body(self.dk, 'void o2n_nvn_mem_status(bool final)\n{'))
        self.assertIn('arena_log();', body(self.dk, 'void o2n_nvn_mem_status(bool final)\n{'))
        census = body(self.dk, 'static void win_census_tick(')
        for word in ('free(', 'Destroy', 'drop', 'unmap'):
            self.assertNotIn(word, census)

    def test_window_counts(self):
        census = body(self.dk, 'static void win_census_tick(')
        self.assertIn('e->users.has_buf', census)
        self.assertIn('!e->keep_data && o2n_nvn_range_unused(e->users)', census)
        self.assertIn('e->hi - e->lo', census)
        self.assertIn('h->range_gb', census)
        self.assertIn('g_pinned_bytes', census)


if __name__ == '__main__':
    unittest.main()
