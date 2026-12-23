"""emulator_compat: samples-passed reports write counts from o2n/samples_shown.h through the
inline-to-memory engine instead of the GPU's count (nvn_dk.c, OP_COUNTER)."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


def replay_case(text, head):
    """The replay's case: the one that sends the report (an earlier switch has the same case)."""
    a = text.index(head)
    while True:
        body = text[a:text.index('\n    case ', a + len(head))]
        if 'dkCmdBufResetCounter' in body:
            return body
        a = text.index(head, a + len(head))


class SamplesShown(unittest.TestCase):
    def test_emulator_compat_writes_shown_counts(self):
        dk = (ROOT / 'src/runtime/nvn_dk.c').read_text(encoding='utf-8')
        self.assertIn('#include "o2n/samples_shown.h"', dk)
        op = replay_case(dk, '    case OP_COUNTER: {')
        self.assertIn('g_emulator && r->stage == TS_TYPE_SAMPLES', op)
        self.assertIn('o2n_samples_shown_next(', op)
        self.assertIn('dkCmdBufPushData(cb, r->addr,', op)
        # Without the switch, the GPU's count as before.
        self.assertIn('dkCmdBufReportCounter(cb, (DkCounter)map[r->stage], r->addr);', op)

    def test_documented_with_the_switch(self):
        doc = (ROOT / 'docs/profile.md').read_text(encoding='utf-8')
        a = doc.index('emulator_compat')
        self.assertIn('samples-passed', doc[a:a + 6000])


if __name__ == '__main__':
    unittest.main()
