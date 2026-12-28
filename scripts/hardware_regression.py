#!/usr/bin/env python3
"""Import local hardware logs into comparable, private metric snapshots."""
import argparse
import json
import math
import re
import sys
from pathlib import Path

SCENES = {
    'raiders': 'splatoon-raiders', 'fe': 'fire-emblem-fortune-s-weave',
    'p3r': 'persona-3-reload', 'elliot': 'the-adventures-of-elliot-the-millennium-tales',
}
SETTINGS = ('render', 'upscaling', 'dynamic', 'dynamic_floor', 'texture_size', 'fps_limit',
            'video_capture', 'frame_generation', 'frame_generation_target', 'performance_profile',
            'console_mode', 'fourth_core', 'docked_output')
REQUIRED = (*SETTINGS, 'firmware', 'version', 'swap_mib', 'spill_below_mib')
DEFAULT_RULES = {
    'frame_mean_ms': {'direction': 'increase', 'percent': 10},
    'frame_34_plus_pct': {'direction': 'increase', 'percent': 10},
    'free_min_mib': {'direction': 'decrease', 'percent': 10},
    'card_io_errors': {'direction': 'increase', 'percent': 0},
    'card_flush_errors': {'direction': 'increase', 'percent': 0},
}
HEAD = re.compile(r'frame pacing: frames (\d+)-(\d+): ([\d.]+) ms between presents on average; under 20 ms (\d+), 20-34 (\d+), 34-50 (\d+), 50-67 (\d+), 67-100 (\d+), 100-200 (\d+), 200 or more (\d+)')
BUILD = re.compile(r'Ounce2NX .*? runtime \(build ([0-9a-fA-F]+)\)')
FREE = re.compile(r'memory: least free (\d+) MiB since the last status line')
ZRAM = re.compile(r'memory zram: stored (\d+) chunks \((\d+) MiB -> (\d+) MiB, net saved (-?\d+) MiB\), faults (\d+).*?failures (\d+)')
CARD = re.compile(r'zram card: spilled_chunks=(\d+), staged_back=(\d+), card_bytes=(\d+), card_io_errors=(\d+), flushes=(\d+), flush_errors=(\d+)')
STOP = re.compile(r'Game ran and stopped: ([^\n]+)')
BOUNDS = ((0, 20), (20, 34), (34, 50), (50, 67), (67, 100), (100, 200), (200, None))


def read_optional(path):
    return path.read_text(encoding='utf-8', errors='replace') if path.is_file() else ''


def classify(summary):
    match = STOP.search(summary)
    if not match:
        return 'unknown'
    reason = match.group(1).lower()
    if reason.startswith(('out of memory', 'gpu driver out of memory')):
        return 'oom'
    if re.match(r'^(exit|returned)(?: at |: |$)', reason):
        return 'exit'
    return 'crash'


def percentile_bounds(counts, percentile):
    total = sum(counts)
    if not total:
        return None
    rank = math.ceil(total * percentile / 100)
    seen = 0
    for count, bounds in zip(counts, BOUNDS):
        seen += count
        if seen >= rank:
            return list(bounds)
    return None


def effective_config(log, scene):
    result = {}
    folder = re.search(r'firmware ([^,\n]+), game folder "([^"]+)"', log)
    if folder:
        if folder[2] != SCENES[scene]:
            raise ValueError('game folder does not match --scene')
        result['firmware'] = folder[1]
    version = re.search(r'^I exefs .*?\(version (\d+)\)', log, re.M)
    if version:
        result['version'] = int(version[1])
    card = re.search(r'zram card: (\d+) MiB, spill below (\d+) MiB', log)
    if card:
        result['swap_mib'], result['spill_below_mib'] = map(int, card.groups())
    for line in re.findall(r'^I settings: (.*)', log, re.M):
        for field in line.split(','):
            parts = field.split()
            if len(parts) == 2 and parts[0] in SETTINGS:
                result[parts[0]] = parts[1]
    return result


def frame_metrics(log, metrics):
    counts = [0] * 7
    last = windows = 0
    total_ms = 0.0
    for m in HEAD.finditer(log):
        start, end = int(m[1]), int(m[2])
        bins = list(map(int, m.groups()[3:]))
        if start != last + 1 or end < start or sum(bins) != end - start + 1:
            raise ValueError('overlapping, missing or inconsistent frame window')
        counts = [a + b for a, b in zip(counts, bins)]
        total_ms += float(m[3]) * sum(bins)
        last = end
        windows += 1
    if last:
        metrics['frame_mean_ms'] = total_ms / last
        metrics['frame_34_plus_pct'] = 100 * sum(counts[2:]) / last
    return windows, counts


COUNTERS = (
    (ZRAM, ('zram_stored_chunks', 'zram_input_mib', 'zram_output_mib', 'zram_saved_mib',
            'zram_faults', 'zram_failures')),
    (CARD, ('card_spilled_chunks', 'card_staged_back', 'card_bytes', 'card_io_errors',
            'card_flushes', 'card_flush_errors')),
    (r'card occupancy: log_slots=(\d+)/(\d+) raw_pending=(\d+) heap_written_KiB=(\d+)',
     ('slots_used', 'slots_total', 'raw_pending', 'heap_written_kib')),
    (r'heap card: spilled=(\d+) restored=(\d+) released_KiB=(\d+)',
     ('heap_spilled', 'heap_restored', 'heap_released_kib')),
    (r'heap card emergency request: pressure=(\d+) deferred=(\d+) recovered=(\d+)',
     ('heap_pressure_requests', 'heap_pressure_deferred', 'heap_pressure_recovered')),
    (r'heap card emergency: scans=(\d+) queued=(\d+) published=(\d+) blocked=(\d+) '
     r'full=(\d+) budget=(\d+) empty=(\d+)',
     ('heap_emergency_scans', 'heap_emergency_queued', 'heap_emergency_published',
      'heap_emergency_blocked', 'heap_emergency_full', 'heap_emergency_budget', 'heap_emergency_empty')),
    (r'RAM shared tails: live=(\d+) units=(\d+) mapped=(\d+) opened=(\d+) reused=(\d+) reclaimed=(\d+)',
     ('tail_live', 'tail_units', 'tail_mapped', 'tail_opened', 'tail_reused', 'tail_reclaimed')),
    (r'NVN: pressure pool retries=(\d+) recovered=(\d+)',
     ('pool_pressure_retries', 'pool_pressure_recovered')),
    (r'live scene size: \d+x\d+ now; steps so far: (\d+) down, (\d+) up',
     ('scene_steps_down_at_report', 'scene_steps_up_at_report')),
    (r'gpu_cold eligibility: enabled=(\d+) snapshots=(\d+) candidates=(\d+)',
     ('gpu_cold_enabled', 'gpu_cold_snapshots', 'gpu_cold_candidates')),
    (r'restore pressure: heap_only_passes=(\d+) heap_KiB=(\d+) short_gpu_polls=(\d+)',
     ('heap_only_passes', 'heap_pressure_kib', 'short_gpu_polls')),
    (r'slab fallback: emergency_staged=(\d+) policy_denied=(\d+)',
     ('emergency_staged', 'policy_denied')),
    (r'physical ownership: ranges=(\d+) peak=(\d+) epoch=\d+ tracked_KiB=(\d+) '
     r'missed=(\d+) grouped=(\d+) stale_samples=(\d+) unknown_samples=(\d+)',
     ('ranges', 'peak_ranges', 'tracked_kib', 'missed', 'grouped', 'stale', 'unknown_samples')),
)


def diagnostics(log, freeze, boot, metrics):
    for pattern, names in COUNTERS:
        matches = re.findall(pattern, log)
        if matches:
            metrics.update(zip(names, map(int, matches[-1])))
    passes = re.findall(r'memory reclaim: oom adaptive=(spare|limit) spare=(\d+) KiB '
                        r'net=(-?\d+) KiB baseline=(-?\d+) KiB waits=(\d+)', log)
    if passes:
        metrics['oom_adaptive_passes'] = len(passes)
        metrics['oom_spare_stops'] = sum(p[0] == 'spare' for p in passes)
        metrics['oom_max_spare_kib'] = max(int(p[1]) for p in passes)
        metrics['oom_last_net_kib'] = int(passes[-1][2])
        metrics['oom_last_baseline_kib'] = int(passes[-1][3])
    latency = r'card demand latency: (heap|physical) count=(\d+) p95_ms(<=|>)(\d+)'
    for kind, count, op, bound in re.findall(latency, log):
        metrics[kind + '_reads'] = int(count)
        metrics.pop(kind + '_p95_upper_ms', None)
        metrics.pop(kind + '_p95_over_ms', None)
        metrics[kind + ('_p95_upper_ms' if op == '<=' else '_p95_over_ms')] = int(bound)
    blockers = re.findall(r'gpu_cold blocked snapshots \(overlapping\): (.*)', log)
    if blockers:
        for key, value in re.findall(r'(\w+)=(\d+)', blockers[-1]):
            metrics['gpu_cold_blocked_' + key] = int(value)
    gpu = re.findall(r'scene GPU time: (\d+) shown frames timed .*? GPU ([\d.]+) ms', log)
    if gpu and sum(int(n) for n, _ in gpu):
        metrics['scene_gpu_mean_ms'] = (sum(int(n) * float(ms) for n, ms in gpu) /
                                        sum(int(n) for n, _ in gpu))
        metrics['scene_gpu_last_ms'] = float(gpu[-1][1])
    pools = re.findall(r'memory pool (\d+): mapping .*?it gave back again failed', log)
    metrics['pool_remap_failures'] = len(pools)
    metrics['pool_remap_failed_pools'] = len(set(pools))
    faults = re.findall(r'GPU page fault .*?(?:read|write) at (0x[\da-fA-F]+)', log)
    details = {'gpu_fault_addresses': sorted(set(faults))}
    check = re.search(r'GPU (q\d+) list \d+ #(\d+) (\w+) .*?first incomplete checkpoint', log)
    if check:
        details['checkpoint'] = int(check[2])
        details['operation'] = check[3]
        key = re.search(rf'GPU {check[1]} #{check[2]} programs .*? CS \d+/([a-f0-9]+)', log)
        if key and check[3] == 'DISPATCH':
            details['compute_key'] = key[1]
    gaps = []
    for line in freeze.splitlines():
        fields = dict(re.findall(r'(\w+)=([\w-]+)', line))
        if boot and fields.get('boot') == boot and fields.get('kind') == 'scheduler-gap':
            gaps.append({k: int(fields[k]) for k in ('gap', 'frame', 'prior_round', 'supervisor_round',
                         'sup_cpu_us', 'wd_cpu_us', 'completed_pause_us') if k in fields})
    if gaps:
        details['longest_gap'] = max(gaps, key=lambda event: event['gap'])
        metrics['scheduler_gap_max_ms'] = details['longest_gap']['gap']
    return details


def snapshot(directory, scene, config, build=None):
    log = read_optional(directory / 'last.log')
    summary = read_optional(directory / 'last-summary.txt').strip()
    freeze = read_optional(directory / 'freeze-report.txt')
    builds = BUILD.findall(log)
    boots = re.findall(r'freeze boot=(\w+)', log)
    if len(builds) != 1 or len(boots) > 1:
        raise ValueError('expected a single runtime start in last.log')
    actual_build = builds[0].lower()
    if build and build.lower() != actual_build:
        raise ValueError('runtime build ID does not match --build')
    boot = boots[0] if boots else None
    if freeze and (not boot or set(re.findall(r'\bboot=(\w+)', freeze)) != {boot}):
        raise ValueError('freeze report does not match last.log boot')
    outcome = classify(summary)
    stops = re.findall(r'^I game stopped: (.+?) \(code ([^,]+), ([^,]+), [^)]+\) at (.+?) on thread ', log, re.M)
    if len(stops) > 1:
        raise ValueError('multiple final reports')
    if stops:
        reason, code, arg, site = stops[0]
        expected = f'Game ran and stopped: {reason} at {site} (code {code}, {arg}).'
        if summary and not summary.startswith(expected):
            raise ValueError('summary does not match stop in last.log')
        outcome = classify(expected)
    elif outcome == 'exit':
        outcome = 'unknown'  # An old summary alone cannot certify a completed run.
    metrics = {}
    windows, counts = frame_metrics(log, metrics)
    free = [int(n) for n in FREE.findall(log)]
    if free:
        metrics['free_min_mib'] = min(free)
    details = diagnostics(log, freeze, boot, metrics)
    return {'schema': 1, 'scene': scene, 'config': config, 'build_id': actual_build,
            'effective': effective_config(log, scene), 'boot': boot, 'details': details,
            'outcome': outcome, 'summary_present': bool(summary),
            'freeze_report_present': bool(freeze), 'frame_windows': windows,
            'frame_samples': sum(counts), 'frame_histogram': counts if windows else None,
            'frame_p50_ms_bounds': percentile_bounds(counts, 50),
            'frame_p95_ms_bounds': percentile_bounds(counts, 95),
            'frame_p99_ms_bounds': percentile_bounds(counts, 99), 'metrics': metrics}


def numeric(value):
    return type(value) in (int, float) and math.isfinite(value)


def compare(base, current, thresholds, allow_build_change=False):
    if not isinstance(thresholds, dict) or not thresholds:
        raise ValueError('thresholds must be a nonempty object')
    issues = []
    for label, run in (('baseline', base), ('current', current)):
        if (not isinstance(run, dict) or run.get('schema') != 1 or run.get('scene') not in SCENES
                or not isinstance(run.get('metrics'), dict) or not isinstance(run.get('details'), dict)
                or not isinstance(run.get('effective'), dict) or not run.get('build_id')
                or not isinstance(run.get('config'), str) or not run['config'].strip()):
            raise ValueError('invalid snapshot: ' + label)
        if any(run['effective'].get(field) in (None, '') for field in REQUIRED):
            raise ValueError('incomplete runtime settings: ' + label)
        if run.get('outcome') != 'exit':
            issues.append(f"{label} outcome: {run.get('outcome', 'unknown')}")
        if run['details'].get('gpu_fault_addresses'):
            issues.append(label + ' GPU page fault')
        if not run.get('boot') or type(run.get('frame_samples')) is not int or run['frame_samples'] <= 0:
            issues.append(label + ' missing boot or frame data')
    if base['build_id'] == current['build_id'] and base.get('boot') == current.get('boot'):
        issues.append('same run supplied twice')
    for key in ('scene', 'config', 'effective'):
        if base[key] != current[key]:
            raise ValueError('snapshot mismatch: ' + key)
    if not allow_build_change and base['build_id'] != current['build_id']:
        raise ValueError('snapshot mismatch: build_id (use --allow-build-change for an intentional comparison)')
    for name, rule in thresholds.items():
        if not isinstance(rule, dict):
            raise ValueError('invalid rule for ' + name)
        direction, limit = rule.get('direction'), rule.get('percent')
        if direction not in ('increase', 'decrease') or not numeric(limit) or limit < 0:
            raise ValueError('invalid threshold for ' + name)
        old, new = base['metrics'].get(name), current['metrics'].get(name)
        if not numeric(old) or not numeric(new):
            issues.append(name + ': missing or invalid metric')
            continue
        delta = (new - old) if direction == 'increase' else (old - new)
        if delta > abs(old) * limit / 100:
            issues.append(f'{name}: threshold exceeded ({old:g} -> {new:g})')
    return issues


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    imp = sub.add_parser('import', help='write a local snapshot')
    imp.add_argument('directory', type=Path)
    imp.add_argument('--scene', required=True, choices=SCENES)
    imp.add_argument('--config', required=True, help='stable configuration identifier')
    imp.add_argument('--build', help='expected runtime build ID')
    imp.add_argument('--out', required=True, type=Path)
    cmp = sub.add_parser('compare', help='compare snapshots against JSON thresholds')
    cmp.add_argument('baseline', type=Path)
    cmp.add_argument('current', type=Path)
    cmp.add_argument('--thresholds', type=Path)
    cmp.add_argument('--allow-build-change', action='store_true')
    args = parser.parse_args(argv)
    try:
        if args.command == 'import':
            if not args.config.strip():
                raise ValueError('config must not be empty')
            result = snapshot(args.directory, args.scene, args.config, args.build)
            with args.out.open('x', encoding='utf-8', newline='\n') as stream:
                json.dump(result, stream, indent=2, sort_keys=True, allow_nan=False)
                stream.write('\n')
            print('snapshot written; outcome:', result['outcome'])
            return 0
        base = json.loads(args.baseline.read_text(encoding='utf-8'))
        current = json.loads(args.current.read_text(encoding='utf-8'))
        thresholds = json.loads(args.thresholds.read_text(encoding='utf-8')) if args.thresholds else DEFAULT_RULES
        issues = compare(base, current, thresholds, args.allow_build_change)
        print('\n'.join(issues) if issues else 'PASS')
        return 1 if issues else 0
    except (OSError, ValueError, KeyError, TypeError, OverflowError) as exc:
        print('error:', exc, file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
