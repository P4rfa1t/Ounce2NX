import runpy
from pathlib import Path
import unittest

summarize = runpy.run_path(str(Path(__file__).resolve().parents[1] /
                               'tools/host/o2n_frame_costs.py'))['summarize']


class FrameCosts(unittest.TestCase):
    def test_join_and_sample_weight(self):
        rows = summarize([
            'I frame pacing: frame 22 took 120 ms: GPU busy 55.1 ms',
            'I frame pacing: frame 22 ended at uptime 1 ms: 2 RomFS reads took 9 ms; reclaim pauses 82 ms',
            'I frame pacing: GPU time by draw (draw_timing): 3 frames timed draw by draw',
            'I frame pacing:   64x64 #1: vs 1111111111111111 ps 2222222222222222: 2.00 ms a frame',
            'I frame pacing: GPU time by draw (draw_timing): 1 frames timed draw by draw'])
        self.assertEqual(rows['romfs_ms']['max'], 9)
        self.assertEqual(rows['reclaim_ms']['max'], 82)
        self.assertIsNone(rows['ipc_ms']['max'])
        self.assertEqual(rows['longest'][0]['ms'], 120)
        self.assertEqual(list(rows['reported_draw_ms_per_sample_lower_bound'].values()), [1.5])

    def test_no_mixing(self):
        with self.assertRaises(ValueError):
            summarize(['I Ounce2NX x runtime (build abc)'] * 2)
        self.assertFalse(summarize([])['longest'])
