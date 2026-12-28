#!/usr/bin/env python3
"""Reconcile supervisor snapshots. All quantities are bytes.

Each seq is a self-contained set of resident root intervals followed by
a summary. A lost record degrades only that sample. Never carry residency
across seq wrap, a boot, or a missing summary.
"""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import re
import sys

MAX = (1 << 64) - 1
DEFAULT_THRESHOLD = 128 << 20
MARK = "memory ledger: "


def resident_union(records):
    groups = defaultdict(list)
    for record in records:
        root = tuple(record[k] for k in ("boot", "source", "serial"))
        start, size = record["offset"], record["bytes"]
        if (not all(0 < n <= MAX for n in root) or start < 0 or
                size <= 0 or start + size > MAX):
            raise ValueError("invalid root or interval")
        groups[root].append((start, start + size))
    total = 0
    for spans in groups.values():
        end = 0
        for a, b in sorted(spans):
            total += max(0, b - max(a, end))
            end = max(end, b)
    return total


def reconcile(summary, records, threshold=DEFAULT_THRESHOLD):
    flags = []
    valid = (summary["valid"] == 1 and not summary["rc"] and
             0 <= summary["used"] <= summary["total"] <= MAX and summary["total"] > 0)
    if not valid:
        flags.append("invalid-query")
    expected = summary.get("records")
    resident = summary["resident"]
    if expected is not None or records:
        resident = resident_union(records)
        if expected != len(records) or resident != summary["resident"]:
            flags.append("record-mismatch")
    delta = summary["used"] - resident if valid else None
    if valid and delta != summary.get("delta", delta):
        flags.append("delta-mismatch")
    if summary.get("dropped") or summary.get("incomplete") or flags:
        flags.append("incomplete")
    if valid and delta < 0:
        flags.append("negative-overlap-or-skew")
    elif valid and delta > threshold:
        flags.append("large-unattributed")
    return {**summary, "valid": valid, "resident": resident, "delta": delta,
            "free": summary["total"] - summary["used"] if valid else None,
            "incomplete": "incomplete" in flags, "flags": flags}


def snapshots(lines, threshold=DEFAULT_THRESHOLD):
    seq = None
    changes = []
    parts = {}
    for line in lines:
        if MARK not in line:
            continue
        body = line.split(MARK, 1)[1].strip()
        fields = {k: int(v) for k, v in re.findall(r"(\w+)=(-?\d+)\b", body)}
        current = fields["seq"]
        if seq is not None and (seq != current or body.startswith("parts ")):
            yield {"seq": seq, "incomplete": True, "flags": ["missing-summary", "incomplete"]}
            changes, parts = [], {}
        seq = current
        if body.startswith("parts "):
            parts = fields
        elif body.startswith("change "):
            if len(changes) >= 1024:
                raise ValueError("too many records in one snapshot")
            changes.append(fields)
        else:
            result = reconcile(fields, changes, threshold)
            result["parts"] = parts
            yield result
            seq, changes, parts = None, [], {}
    if seq is not None:
        yield {"seq": seq, "incomplete": True, "flags": ["missing-summary", "incomplete"]}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=Path)
    parser.add_argument("--large-mib", type=int, default=DEFAULT_THRESHOLD >> 20,
                        help="flag positive residuals above this size (default 128 MiB)")
    args = parser.parse_args(argv)
    if args.large_mib < 0:
        parser.error("--large-mib must be nonnegative")
    for path in args.logs:
        found = False
        try:
            with path.open(encoding="utf-8-sig", errors="replace") as lines:
                for row in snapshots(lines, args.large_mib << 20):
                    found = True
                    print(json.dumps({"log": str(path), **row}, sort_keys=True))
        except (OSError, KeyError, ValueError) as error:
            print(f"{path}: {error}", file=sys.stderr)
            return 1
        if not found:
            print(f"{path}: no memory ledger samples", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
