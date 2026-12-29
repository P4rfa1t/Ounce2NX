"""The GPU driver's memory for the process: refused before it runs out, and texture blocks that
go with their textures (o2n/nvroom.h, gfx_service.c, nvn_dk.c)."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

from _c_sanitizers import can_link_sanitizer

ROOT = Path(__file__).resolve().parents[1]


def body(text, head):
    a = text.index(head)
    return text[a:text.index('\n}\n', a)]


class NvRoom(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
    def test_levels_and_the_queue(self):
        flag = '-fsanitize=address,undefined'
        sanitizer_flags = [flag] if can_link_sanitizer('cc', flag) else []
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'nvroom'
            subprocess.run(['cc', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                            *sanitizer_flags, '-fno-omit-frame-pointer',
                            '-I', str(ROOT / 'include'), str(ROOT / 'tests/nvroom.c'),
                            '-o', str(binary)], check=True)
            r = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('nvroom passed', r.stdout)

    def test_every_nvmap_handle_and_mapping_call_is_wrapped(self):
        make = (ROOT / 'app/Makefile').read_text(encoding='utf-8')
        svc = (ROOT / 'src/runtime/gfx_service.c').read_text(encoding='utf-8')
        for name in ('nvMapCreate', 'nvMapClose', 'nvAddressSpaceMap', 'nvAddressSpaceMapFixed',
                     'nvAddressSpaceUnmap'):
            self.assertTrue(re.search(r'--wrap=' + name + r'(\s|$)', make), name)
            self.assertIn('__wrap_' + name + '(', svc)
        # New handles force GetStatus. Both forms of mapping share the probe budget.
        self.assertIn('nv_level(what, read, !read,', body(svc, 'static bool nv_room('))
        level = body(svc, 'static int nv_level(')
        self.assertIn('o2n_nv_probe_due(', level)
        self.assertIn('nv_status_read(', level)
        self.assertIn('nv_level(', body(svc, 'bool o2n_nv_room_low('))
        self.assertIn('nv_room(true,', body(svc, 'Result __wrap_nvMapCreate('))
        self.assertIn('nv_room(false,', body(svc, 'Result __wrap_nvAddressSpaceMap('))
        self.assertIn('nv_room(false,', body(svc, 'Result __wrap_nvAddressSpaceMapFixed('))

    def test_deferred_textures_raw_addresses_and_rings(self):
        dk = (ROOT / 'src/runtime/nvn_dk.c').read_text(encoding='utf-8')
        cold = (ROOT / 'src/runtime/nvn_cold.inc').read_text(encoding='utf-8')
        guarded = body(cold, 'static uint32_t cold_fill_guarded(')
        self.assertLess(guarded.index('o2n_nv_for(O2N_NV_FOR_TEXTURE)'), guarded.index('cold_fill('))
        self.assertLess(guarded.index('cold_fill('), guarded.index('o2n_nv_for(previous)'))
        window = body(dk, 'static NvnRange *range_get(')
        self.assertIn('raw ? O2N_NV_FOR_ANY : O2N_NV_FOR_TEXTURE', window)
        self.assertIn('share_range(slot, h, purpose)', window)
        self.assertIn('fallback ? BACK_WINDOW : BACK_NORMAL, true)', dk)
        self.assertIn('o2n_nv_for(O2N_NV_FOR_SERVICE);\n    r->ring = memblock_create(', dk)
        svc = (ROOT / 'src/runtime/gfx_service.c').read_text(encoding='utf-8')
        self.assertIn('g_nv_refused_tex', body(svc, 'void o2n_nv_status_text('))

    def test_texture_floor_covers_lazy_mappings_on_existing_handles(self):
        dk = (ROOT / 'src/runtime/nvn_dk.c').read_text(encoding='utf-8')
        for head, guard in [('static bool disp_range_image(', 'if (!e->ximg)'),
                            ('if (mb && xi) {', 'if (!*xi)')]:
            path = body(dk, head)
            self.assertLess(path.index('o2n_nv_for(O2N_NV_FOR_TEXTURE)'), path.index(guard))
            self.assertLess(path.index('o2n_nvn_ximg_tex('), path.index('o2n_nv_for(previous)'))

    def test_texture_blocks_are_counted_and_freed_on_the_service_thread(self):
        dk = (ROOT / 'src/runtime/nvn_dk.c').read_text(encoding='utf-8')
        self.assertIn('tex_free_timed(slot, NULL);', body(dk, 'static void tex_free('))
        self.assertIn('range_texture_ref(h, false);', body(dk, 'static void tex_free_timed('))
        ref = body(dk, 'static void range_texture_ref(')
        self.assertIn('h->serial != t->pool_serial', ref)
        self.assertIn('o2n_nvn_range_release_cached(', ref)
        self.assertIn('o2n_fineq_push(', ref)
        self.assertIn('fine_reap();', body(dk, 'static void present_reached('))
        self.assertIn('serial == item.gen', body(dk, 'static void fine_reap('))
        sweep = body(dk, 'static uint64_t range_sweep(')
        for step in ('o2n_nvn_range_unused(', 'range_wait_idle(', 'o2n_spanset_remove(',
                     'o2n_spin_lock(&g_nvn.lock)', '*link = e->next', '&h->win[w], NULL'):
            self.assertIn(step, sweep)
        self.assertIn('o2n_nvn_block_keep_attr(', body(dk, 'static bool range_prepare_release('))
        self.assertLess(sweep.index('range_prepare_release('), sweep.index('range_destroy('))
        self.assertLess(sweep.index('range_destroy('), sweep.index('o2n_span_gaps('))
        release = body(dk, 'static bool range_destroy(')
        self.assertLess(release.index('o2n_nvn_ximg_destroy('), release.index('dkMemBlockDestroy('))
        self.assertLess(release.index('range_revision++'), release.index('free(e)'))
        self.assertIn('O2N_NV_FOR_TEXTURE', body(dk, 'static NvnRange *range_get('))
        spill = body(dk, 'static bool spill_take(')
        self.assertLess(spill.index('o2n_nv_for(O2N_NV_FOR_SERVICE)'), spill.index('memblock_create('))
        for name in re.findall(r'int (\w+) = o2n_nv_for\(', dk):
            self.assertEqual(dk.count(f'int {name} = o2n_nv_for('), dk.count(f'o2n_nv_for({name});'))


if __name__ == '__main__':
    unittest.main()
