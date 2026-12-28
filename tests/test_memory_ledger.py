import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "memory_ledger.py"
SPEC = importlib.util.spec_from_file_location("ledger", SCRIPT)
ledger = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ledger)
M = 1 << 20


def span(start, size, serial=1, source=1):
    return dict(boot=1, source=source, serial=serial, offset=start, bytes=size)


def sample(seq, spans, used, **extra):
    resident = ledger.resident_union(spans)
    fields = dict(seq=seq, valid=1, rc=0, total=1024 * M, used=used, resident=resident,
                  delta=used - resident, records=len(spans), dropped=0, incomplete=0)
    fields.update(extra)
    rows = [f"I memory ledger: parts seq={seq} audio=4096 video=8192"]
    for s in spans:
        rows.append(f"I memory ledger: change seq={seq} " +
                    " ".join(f"{k}={v}" for k, v in s.items()))
    rows.append("I memory ledger: " + " ".join(f"{k}={v}" for k, v in fields.items()))
    return rows


class Ledger(unittest.TestCase):
    def test_aliases_overlap_shared_dma_and_window_retirement(self):
        aliases = [span(0, 64 * M)] * 3
        windows = [span(24 * M, 40 * M), span(0, 40 * M)]
        dma = span(2 * M, M)
        for records in (aliases, windows, aliases + windows + [dma], aliases[:1]):
            self.assertEqual(ledger.resident_union(records), 64 * M)

    def test_split_runs_epoch_and_fragment(self):
        runs = [span(0, 4096), span(0, 4096, serial=2), span(8192, 4096)]
        self.assertEqual(ledger.resident_union(runs), 12288)
        lines = sample(0xffffffff, runs, 12288) + sample(0, [runs[1]], 4096)
        self.assertEqual([s["resident"] for s in ledger.snapshots(lines)], [12288, 4096])

    def test_failed_write_and_read_without_restore(self):
        pages = span(0, 48 * M)
        slab, cache = span(0, 8 * M, source=2), span(0, M, source=3)
        lines = sample(1, [pages, slab], 56 * M) + sample(2, [pages, cache], 49 * M)
        self.assertEqual([s["delta"] for s in ledger.snapshots(lines)], [0, 0])

    def test_invalid_and_incomplete(self):
        lines = sample(5, [], 0, valid=0, rc=32)
        lines += sample(6, [span(0, M)], 300 * M, dropped=1, records=2)
        lines += sample(7, [span(0, M)], 0)
        failed, partial, negative = ledger.snapshots(lines)
        self.assertIsNone(failed["free"])
        self.assertIsNone(failed["delta"])
        self.assertTrue(partial["incomplete"])
        self.assertNotIn("reclaimable", partial)
        self.assertIn("record-mismatch", partial["flags"])
        self.assertIn("large-unattributed", partial["flags"])
        self.assertIn("negative-overlap-or-skew", negative["flags"])
        self.assertEqual(negative["delta"], -M)
        with self.assertRaises(ValueError):
            ledger.resident_union([span(ledger.MAX, 1)])

    def test_cli(self):
        with tempfile.NamedTemporaryFile("w", encoding="utf-8", delete=False) as f:
            path = Path(f.name)
            lines = sample(1, [], 0)[:-1] + sample(2, [span(0, M)], 4 * M)
            f.write("\n".join(lines))
        try:
            output = subprocess.check_output([sys.executable, "-I", "-B", str(SCRIPT),
                                              "--large-mib", "2", str(path)], text=True)
        finally:
            path.unlink()
        missing, result = map(json.loads, output.splitlines())
        self.assertTrue(missing["incomplete"])
        self.assertEqual(result["delta"], 3 * M)
        self.assertEqual(result["flags"], ["large-unattributed"])


if __name__ == "__main__":
    unittest.main()
