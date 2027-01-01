import importlib.util
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / 'scripts' / 'hardware_regression.py'
spec = importlib.util.spec_from_file_location('hardware_regression', SCRIPT)
hw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hw)


class HardwareRegressionTests(unittest.TestCase):
    def test_histogram_and_outcomes(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'last.log').write_text(
                'I Ounce2NX x runtime (build abc123)\n'
                'I firmware 1, game folder "the-adventures-of-elliot-the-millennium-tales"\n'
                'I frame pacing: frames 1-10: 25.0 ms between presents on average; under 20 ms 1, 20-34 8, 34-50 1, 50-67 0, 67-100 0, 100-200 0, 200 or more 0\n'
                'I memory: least free 50 MiB since the last status line\n'
                'I memory zram: stored 5 chunks (10 MiB -> 3 MiB, net saved 7 MiB), faults 2, incompressible skips 0, write-race aborts 0, slabs 1 MiB, failures 0\n'
                'I zram card: spilled_chunks=3, staged_back=2, card_bytes=40, card_io_errors=0, flushes=1, flush_errors=0\n', encoding='utf-8')
            s = hw.snapshot(path, 'elliot', 'same')
            self.assertEqual(s['outcome'], 'unknown')
            self.assertEqual(s['frame_p95_ms_bounds'], [34, 50])
            self.assertEqual(s['metrics']['frame_mean_ms'], 25)
            self.assertEqual(s['metrics']['zram_saved_mib'], 7)
            self.assertEqual(s['metrics']['card_bytes'], 40)
            (path / 'last-summary.txt').write_text('Game ran and stopped: out of memory at x', encoding='utf-8')
            self.assertEqual(hw.snapshot(path, 'elliot', 'same')['outcome'], 'oom')
            (path / 'last-summary.txt').write_text('Game ran and stopped: break at x', encoding='utf-8')
            self.assertEqual(hw.snapshot(path, 'elliot', 'same')['outcome'], 'crash')
            (path / 'last-summary.txt').write_text('Game ran and stopped: exit at x', encoding='utf-8')
            self.assertEqual(hw.snapshot(path, 'elliot', 'same')['outcome'], 'unknown')
            with self.assertRaises(ValueError):
                hw.snapshot(path, 'elliot', 'same', 'different')

    def test_comparison_and_missing(self):
        base = {'schema': 1, 'scene': 'fe', 'config': 'x', 'build_id': 'a', 'outcome': 'exit', 'metrics': {'frame_mean_ms': 10}}
        base.update(effective=dict.fromkeys(hw.REQUIRED, 'test'), boot='aa', frame_samples=10, details={})
        current = dict(base, metrics={'frame_mean_ms': 12}, boot='ab')
        rules = {'frame_mean_ms': {'direction': 'increase', 'percent': 10}}
        self.assertTrue(hw.compare(base, current, rules))
        self.assertFalse(hw.compare(base, dict(base, boot='ab'), rules))
        self.assertTrue(hw.compare(base, base, rules))
        self.assertTrue(hw.compare(base, dict(base, metrics={}), rules))
        self.assertTrue(hw.compare(base, dict(base, outcome='unknown'), rules))
        with self.assertRaises(ValueError):
            hw.compare(base, dict(base, config='y'), rules)
        with self.assertRaises(ValueError):
            hw.compare(base, dict(base, build_id='b'), rules)
        self.assertFalse(hw.compare(base, dict(base, build_id='b'), rules, True))

        for bad in (None, True, float('nan'), float('inf')):
            self.assertTrue(hw.compare(base, dict(current, metrics={'frame_mean_ms': bad}), rules))
            with self.assertRaises(ValueError):
                hw.compare(base, current, {'frame_mean_ms': {'direction': 'increase', 'percent': bad}})
        for change in ({'outcome': None}, {'outcome': 'invalid'}, {'frame_samples': 0},
                       {'details': {'gpu_fault_addresses': ['0x0']}}):
            self.assertTrue(hw.compare(base, dict(current, metrics=base['metrics'], **change), rules))
        for invalid in ([], {}, {'frame_mean_ms': None}):
            with self.assertRaises(ValueError):
                hw.compare(base, current, invalid)
        with self.assertRaises(ValueError):
            hw.compare(base, dict(current, effective=dict(base['effective'], swap_mib=512)), rules, True)

    def test_hardware_run_identity(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            log = ('I Ounce2NX x runtime (build abc123)\nI freeze boot=ab\n'
                   'I firmware 1, game folder "persona-3-reload"\nI exefs test (version 42)\n'
                   'I settings: render 960x540, texture_size 0,\nI settings:   fps_limit 30\n'
                   'I zram card: 512 MiB, spill below 256 MiB or on OOM\n'
                   'I card occupancy: log_slots=6144/8192 raw_pending=0 heap_written_KiB=10\n'
                   'I card demand latency: heap count=5 p95_ms<=64\n'
                   'I card demand latency: physical count=3 p95_ms<=128\n'
                   'I card demand latency: physical count=9 p95_ms>8192\n'
                   'I gpu_cold blocked snapshots (overlapping): textures=12 unfenced=5\n'
                   'I NVN: pressure pool retries=12 recovered=3\n'
                   'I RAM shared tails: live=11 units=14 mapped=3 opened=7 reused=8 reclaimed=4\n'
                   'I memory reclaim: oom adaptive=spare spare=16384 KiB net=16384 KiB baseline=0 KiB waits=1\n'
                   'I memory reclaim: oom adaptive=limit spare=32768 KiB net=-8 KiB baseline=-4 KiB waits=2\n'
                   'I heap card emergency request: pressure=8 deferred=4 recovered=1\n'
                   'I heap card emergency: scans=4 queued=6 published=5 blocked=1 full=1 budget=0 empty=2\n'
                   'E GPU q1 list 12 #23 DISPATCH token 0x1: entered (first incomplete checkpoint)\n'
                   'E GPU q1 #23 programs VS 1/abc CS 12/def (slot/key)\n'
                   'E GPU page fault (info 0x1), read at 0x60000:\n'
                   'I game stopped: exit (code 0x0, 0x1, 0x2) at test on thread 7\n')
            (path / 'last.log').write_text(log, encoding='utf-8')
            summary = path / 'last-summary.txt'
            summary.write_text('Game ran and stopped: exit at test (code 0x0, 0x1).', encoding='utf-8')
            freeze = path / 'freeze-report.txt'
            freeze.write_text('boot=ab kind=scheduler-gap gap=15 sup_cpu_us=25\n', encoding='utf-8')
            run = hw.snapshot(path, 'p3r', 'scene1')
            self.assertEqual(run['effective']['swap_mib'], 512)
            self.assertEqual(run['effective']['version'], 42)
            self.assertEqual(run['effective']['texture_size'], '0')
            self.assertEqual(run['metrics']['slots_used'], 6144)
            self.assertEqual(run['metrics']['heap_p95_upper_ms'], 64)
            self.assertEqual(run['metrics']['physical_p95_over_ms'], 8192)
            self.assertNotIn('physical_p95_upper_ms', run['metrics'])
            self.assertEqual(run['metrics']['gpu_cold_blocked_textures'], 12)
            self.assertEqual(run['metrics']['pool_pressure_retries'], 12)
            self.assertEqual(run['metrics']['pool_pressure_recovered'], 3)
            self.assertEqual(run['metrics']['heap_pressure_deferred'], 4)
            self.assertEqual(run['metrics']['heap_emergency_queued'], 6)
            self.assertEqual(run['metrics']['heap_emergency_published'], 5)
            self.assertEqual(run['metrics']['heap_emergency_full'], 1)
            self.assertEqual(run['metrics']['tail_live'], 11)
            self.assertEqual(run['metrics']['tail_mapped'], 3)
            self.assertEqual(run['metrics']['tail_reclaimed'], 4)
            self.assertEqual(run['metrics']['oom_adaptive_passes'], 2)
            self.assertEqual(run['metrics']['oom_spare_stops'], 1)
            self.assertEqual(run['metrics']['oom_max_spare_kib'], 32768)
            self.assertEqual(run['metrics']['oom_last_net_kib'], -8)
            self.assertEqual(run['metrics']['oom_last_baseline_kib'], -4)
            self.assertEqual(run['details']['longest_gap']['sup_cpu_us'], 25)
            self.assertEqual(run['details']['gpu_fault_addresses'], ['0x60000'])
            self.assertEqual(run['details']['compute_key'], 'def')
            self.assertEqual(run['outcome'], 'exit')
            with self.assertRaises(ValueError):
                hw.snapshot(path, 'fe', 'scene1')
            freeze.write_text('boot=ac kind=stall gap=10', encoding='utf-8')
            with self.assertRaises(ValueError):
                hw.snapshot(path, 'p3r', 'scene1')
            freeze.unlink()
            summary.write_text('Game ran and stopped: exit at other (code 0x0, 0x1).', encoding='utf-8')
            with self.assertRaises(ValueError):
                hw.snapshot(path, 'p3r', 'scene1')
            (path / 'last.log').write_text(log * 2, encoding='utf-8')
            with self.assertRaises(ValueError):
                hw.snapshot(path, 'p3r', 'scene1')

    def test_frame_integrity(self):
        row = ('frame pacing: frames 1-1: 33.3 ms between presents on average; under 20 ms 0, '
               '20-34 1, 34-50 0, 50-67 0, 67-100 0, 100-200 0, 200 or more 0\n')
        for invalid in (row * 2, row.replace('1-1', '1-2'), row.replace('1-1', '2-2')):
            with self.assertRaises(ValueError):
                hw.frame_metrics(invalid, {})

    def test_empty_histogram(self):
        self.assertIsNone(hw.percentile_bounds([0] * 7, 95))
        self.assertEqual(hw.percentile_bounds([0, 0, 0, 0, 0, 0, 1], 99), [200, None])


if __name__ == '__main__':
    unittest.main()
