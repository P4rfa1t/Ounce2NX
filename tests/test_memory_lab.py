"""Host lab contracts. No compiler, console or external log is required."""
import csv
import importlib.util
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('memory_stress', ROOT / 'scripts/memory-stress.py')
lab = importlib.util.module_from_spec(spec)
old_path = sys.path[:]
try:
    spec.loader.exec_module(lab)
finally:
    sys.path[:] = old_path


class FixedPolicy:
    """Deterministic inputs for the accounting tests, independent of C tuning."""
    lib = None

    def __init__(self):
        self.lib = self

    def o2n_lab_reset(self):
        pass

    def fits(self, left, need, sync):
        return left >= need + (4 if sync else 16) * 1024

    def sample(self, left, drop, waiting, churn, read, write):
        return (4 if waiting else 3, 256, 8, 2, int(drop > 0), 192 * 1024)


def simulate(name, seconds, events=None, seed=12345):
    ticks, events_log = io.StringIO(), io.StringIO()
    model = lab.Model(FixedPolicy(), 3285, 2240, 512, 32, seed)
    stats = model.run(name, events or lab.scenarios()[name], seconds, csv.writer(ticks), csv.writer(events_log))
    ticks.seek(0)
    events_log.seek(0)
    return stats, list(csv.DictReader(ticks)), list(csv.DictReader(events_log))


def ledger(tick, used=2048):
    return (f'memory ledger: seq=4 tick={tick} frame=7 final=0 valid=1 rc=0 total=8192 used={used}\n').encode()


class LabTests(unittest.TestCase):
    def test_all_scenarios(self):
        self.assertEqual(set(lab.scenarios()), set(lab.LABEL) - {'custom'})
        for name in lab.scenarios():
            with self.subTest(name=name):
                result, ticks, events = simulate(name, 60)
                self.assertEqual(result['residual_kib'], 0)
                self.assertEqual([int(t['time_ms']) for t in ticks], list(range(0, 60000, 250)))
                self.assertTrue(all(None not in t and None not in t.values() for t in ticks + events))
                for field in ('packed_kib', 'restored_kib', 'blocked_touch_kib', 'spilled_kib', 'first_touch_kib'):
                    self.assertEqual(sum(int(t[field]) for t in ticks), result[field])
                for action, field in [('gpu_denied', 'gpu_denied'), ('timeout', 'oom'), ('recovered', 'recovered')]:
                    self.assertEqual(sum(e['action'] == action for e in events), result[field])

    def test_control_results_before_cleanup(self):
        self.assertEqual(simulate('steady', 60)[0]['oom'], 0)
        leak, _, events = simulate('leak', 60)
        self.assertGreater(leak['oom'], 0)
        self.assertEqual(leak['end_retained_kib'], 1024 * 1024)
        self.assertEqual(leak['first_oom_ms'], 37000)
        self.assertTrue(any(row['action'] == 'cleanup' for row in events))
        unload = simulate('unload', 60)[0]
        self.assertEqual(unload['end_live_kib'] + unload['end_sd_kib'], 0)

    def test_wait_links_and_endpoints(self):
        stats, _, events = simulate('recovery', 10)
        cpu = [e for e in events if e['kind'] == 'cpu']
        self.assertEqual(len({e['request_id'] for e in cpu}), 1)
        self.assertEqual([e['action'] for e in cpu if e['action'] != 'retry'],
                         ['request', 'blocked', 'recovered', 'release'])
        self.assertEqual(stats['max_wait_ms'], 2000)
        self.assertEqual(cpu[-2]['wait_ms'], '2000')

    def test_burst_and_first_touch(self):
        stats, ticks, _ = simulate('spike', 5)
        self.assertEqual(int(ticks[12]['drop_kib']), int(1003.5 * 1024))
        self.assertEqual(stats['min_free_kib'], int(41.5 * 1024))
        stats, ticks, _ = simulate('lazy', 24)
        self.assertEqual(ticks[0]['logical_kib'], str(6000 * 1024))
        self.assertEqual(ticks[0]['start_free_kib'], ticks[0]['free_after_kib'])
        self.assertGreater(stats['blocked_touch_kib'], 0)

    def test_read_backlog_is_accounted(self):
        stats, _, events = simulate('custom', 2, [{'kind': 'read', 'mib': 96}])
        self.assertEqual(stats['end_read_queue_kib'], 32 * 1024)
        self.assertEqual(events[-1]['action'], 'read_pending')
        self.assertEqual(sum(int(e['size_kib']) for e in events[1:]), 96 * 1024)

    def test_repeatability(self):
        self.assertEqual(simulate('mixed', 25), simulate('mixed', 25))
        self.assertNotEqual(simulate('mixed', 25)[2], simulate('mixed', 25, seed=1)[2])

    def test_custom(self):
        sample = json.loads((ROOT / 'config/memory-lab.json').read_text(encoding='utf8'))
        self.assertGreater(simulate('custom', 120, sample)[0]['waits'], 0)
        for bad in [dict(count=0), dict(count=True), dict(mib=-1), dict(jitter=0.03), dict(hold=0.01),
                    dict(kind='unknown'), dict(extra=1), dict(mib=float('nan'))]:
            with self.assertRaises(ValueError):
                lab.validate([dict({'kind': 'cpu', 'mib': 1}, **bad)])

    def test_zip_and_clock(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / 'input.zip'
            with zipfile.ZipFile(path, 'w') as z:
                z.writestr('folder/crash.log', b'runtime (build 5b1820db)\n' + ledger(0) + ledger(9600) + ledger(19200))
                z.writestr('ignored.txt', ledger(1))
                z.writestr('last.log', b'before svc 0x21 failed: 0x10801\n')
            (_, (samples, facts)), (_, (empty, other)) = lab.inputs(path)
            self.assertEqual([row[1] for row in samples], [0, 0, 1])
            self.assertEqual(facts['build'], '5b1820db')
            self.assertEqual(facts['min_sample_kib'], 6)
            self.assertTrue(other['sync_fail'])
            self.assertFalse(empty)
            self.assertEqual(list(path.parent.iterdir()), [path])

    def test_invalid_ledger(self):
        for sample in [ledger(10) + ledger(9), ledger(10, 9000)]:
            with self.assertRaises(ValueError):
                lab.parse_log(io.BytesIO(sample))
