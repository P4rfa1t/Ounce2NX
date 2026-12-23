"""emulator_compat: a cached pass of the boot GPU self-test opens and closes a deko3d device of
its own (o2n/selftest_device.h), so the checks made once on the first device of the process
(nvn_dk.c, make_device) never run on the game's device."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


def function(text, head):
    a = text.index(head)
    return text[a:text.index('\n}\n', a)]


class SelftestDevice(unittest.TestCase):
    def setUp(self):
        self.src = (ROOT / 'src/runtime/nvn_selftest.c').read_text(encoding='utf-8')

    def test_cached_pass_asks_which_device(self):
        self.assertIn('#include "o2n/selftest_device.h"', self.src)
        body = function(self.src, 'void o2n_nvn_selftest(const char *build_id, bool cache)')
        cached = body[:body.index('remove(STAMP_PATH);')]
        self.assertIn('o2n_selftest_cached_device(o2n_nvn_gs_fold_wanted(),', cached)
        self.assertIn('o2n_nvn_emulator_compat())', cached)
        self.assertIn('!= O2N_SELFTEST_DEVICE_NONE && !run(&pixel, device)', cached)
        # The full test is still the other branch.
        self.assertIn('run(&pixel, O2N_SELFTEST_DEVICE_NONE)', body[len(cached):])

    def test_layer_probes_only_for_the_fold(self):
        body = function(self.src, 'static bool run(uint32_t *pixel, int cached)')
        a = body.index('if (cached != O2N_SELFTEST_DEVICE_NONE) {')
        short = body[a:body.index('goto out;', a)]
        self.assertIn('.op = NC_DEVICE,', short)
        bench = short.index('.op = NC_GPU_BENCH,')
        self.assertIn('cached == O2N_SELFTEST_DEVICE_LAYERS', short[:bench])
        # The device is closed again at out:, as after a full test.
        self.assertIn('.op = NC_DEVICE_RESET', body[body.index('\nout:'):])

    def test_documented_with_the_switch(self):
        doc = (ROOT / 'docs/profile.md').read_text(encoding='utf-8')
        a = doc.index('emulator_compat')
        self.assertIn('cached boot GPU test', doc[a:a + 6000])
        b = doc.index('selftest_cache = on|off')
        self.assertIn('emulator_compat', doc[b:b + 1200])


if __name__ == '__main__':
    unittest.main()
