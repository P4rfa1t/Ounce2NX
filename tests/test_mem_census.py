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

    def test_exports_recover_independently_of_invalid_bindings(self):
        game = (ROOT / 'src/runtime/nvn.c').read_text(encoding='utf-8')
        self.assertIn('o2n_nvn_export_finish(', body(game, 'static void nvnMemoryPoolFinalize('))
        self.assertIn('o2n_nvn_export_mapped(', body(self.dk, 'static void pool_publish_block('
                                                      'uint32_t slot, NvnPoolHost *h, DkMemBlock mb, '
                                                      'uint32_t flags)\n{'))
        check = body(self.dk, 'static bool bad_shader_descriptors(')
        opaque = check[check.index('if (s->opaque_texture'):]
        self.assertNotIn('o2n_nvn_bad_note(', opaque)
        self.assertIn('cold_opaque_ready(rs)', opaque)
        self.assertNotIn('g_nvn_opaque_address_failed', game)
        publish = body(self.dk, 'static void range_publish(')
        self.assertIn('o2n_nvn_export_mapped(&h->exports, e->lo, e->hi, h->size)', publish)
        self.assertIn('failure->stale = true', body(self.dk, 'static uint32_t pool_address_back_once('))

    def test_cold_pool_admission_and_fence(self):
        game = (ROOT / 'src/runtime/nvn.c').read_text(encoding='utf-8')
        get_address = body(game, 'static uint64_t nvnMemoryPoolGetBufferAddress(')
        self.assertLess(get_address.index('o2n_nvn_cold_token('), get_address.index('pool_gpu('))
        present = body(self.dk, 'static uint32_t present(uint32_t qslot,')
        self.assertIn('range_queues_idle_mode(false)', present)
        self.assertIn('o2n_cold_fenced(', body(self.dk, 'static void pool_lifecycle_log('))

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
        possible = body(self.dk, 'static bool winrel_possible(')
        self.assertIn('e->users.has_buf', census)
        self.assertRegex(possible, r'!e->keep_data &&\s+o2n_nvn_range_unused\(e->users\)')
        self.assertIn('can_retire && winrel_possible(h, e) && !e->live_image', census)
        self.assertIn('e->hi - e->lo', census)
        self.assertIn('h->range_gb', census)
        self.assertIn('g_wc.pinned = pinned', census)
        self.assertIn('#define WIN_CENSUS_PRESENTS 600u', self.dk)
        self.assertIn('g_wc_idle[w] & ~g_wc_busy[w]', census)
        self.assertIn('wc_live_images();', census)
        self.assertIn('bool unused = winrel_possible(h, e) && !e->live_image', census)
        live_images = body(self.dk, 'static void wc_live_images(void)\n{')
        self.assertIn('e->live_image = false', live_images)
        self.assertIn('e->live_image = true', live_images)
        self.assertIn('o2n_commit_mapped(', census)
        self.assertIn('o2n_gb_coverage(', census)
        self.assertIn('memory: GPU window blocks at present', self.dk)
        self.assertIn('o2n_reclaim_reserve_bytes()', body(self.dk, 'static void arena_log(void)\n{'))

    def test_scratch_budget_includes_rejected_shaders(self):
        load = body(self.dk, 'static NvnShader *load_shader(uint64_t key)\n{')
        self.assertLess(load.index('&g_cs_scratch_max'), load.index('if (big &&'))
        self.assertLess(load.index('&g_gfx_scratch_max'), load.index('if (big &&'))
        self.assertIn('gpu_queue_scratch_kib=', self.dk)


if __name__ == '__main__':
    unittest.main()
