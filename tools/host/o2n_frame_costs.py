"""Summarize one runtime capture at a time. Timings overlap and are never added."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re


FRAME = re.compile(r'frame pacing: frame (\d+) took (\d+) ms: GPU busy ([\d.]+) ms')
IO = re.compile(r'frame (\d+) ended .*? (\d+) RomFS reads took (\d+) ms; reclaim pauses (\d+) ms')
IPC = re.compile(r'frame (\d+): longest service request .*? ([\d.]+) ms \(([^)]+)\)')
SVC = re.compile(r"frame (\d+): the game made (\d+) SVC calls \(([^)]+)\)")
DRAW = re.compile(r'frame pacing:   (.+?): vs ([a-f0-9]{16}) ps ([a-f0-9]{16}): (\d+\.\d+) ms a frame')
SAMPLES = re.compile(r'GPU time by draw .*?: (\d+) frames timed')


def summarize(lines):
    frames, shaders, samples, counts = {}, Counter(), 0, Counter()
    result = {'build': None, 'diagnostics': []}
    weight = 0
    for line in lines:
        if match := re.search(r'Ounce2NX .*?runtime \(build ([0-9a-f]+)\)', line):
            if result['build'] is not None:
                raise ValueError('Split multiple boots before comparing captures')
            result['build'] = match[1]
        if match := FRAME.search(line):
            frames[int(match[1])] = {'ms': int(match[2]), 'gpu_ms': float(match[3])}
        if (match := IO.search(line)) and int(match[1]) in frames:
            frames[int(match[1])].update(reads=int(match[2]), romfs_ms=int(match[3]),
                                         reclaim_ms=int(match[4]))
        if (match := IPC.search(line)) and int(match[1]) in frames:
            frames[int(match[1])].update(ipc_ms=float(match[2]), service=match[3])
        if (match := SVC.search(line)) and int(match[1]) in frames:
            counts.update({key: int(n) for key, n in re.findall(r'(\w+) (\d+)', match[3])})
        if match := SAMPLES.search(line):
            weight = int(match[1])
            samples += weight
        elif weight and (match := DRAW.search(line)):
            shaders[' '.join(match.group(1, 2, 3))] += weight * float(match[4])
        if 'zram samples:' in line or 'fast_refaults_5s' in line or 'zram card: spilled_chunks' in line:
            result.setdefault('memory', {}).update({k: int(v) for k, v in re.findall(
                r'(\w+)[= ](\d+)', line)})
        if any(label in line for label in ('zram audit:', 'record_trace:', 'UE reserve ',
                                            'UE OOM ', 'MapPhysicalMemory large:', 'crash #')):
            if len(result['diagnostics']) < 64:
                result['diagnostics'].append(line.strip()[:512])
    result['logged_frames'] = len(frames)
    result['over_100ms'] = sum(row['ms'] >= 100 for row in frames.values())
    result['svc_counts_logged_only'] = dict(counts)
    result['longest'] = [dict(frame=i, **row) for i, row in sorted(
        frames.items(), key=lambda pair: -pair[1]['ms'])[:10]]
    for key in ('gpu_ms', 'reclaim_ms', 'romfs_ms', 'ipc_ms'):
        values = [row[key] for row in frames.values() if key in row]
        result[key] = {'observations': len(values), 'max': max(values, default=None)}
    result['draw_samples'] = samples
    result['reported_draw_ms_per_sample_lower_bound'] = {
        k: round(v / samples, 3) for k, v in shaders.most_common(10)} if samples else {}
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('logs', nargs='+', type=Path)
    for path in parser.parse_args().logs:
        with path.open(encoding='utf-8', errors='replace') as stream:
            print(json.dumps({'file': path.name, **summarize(stream)}, ensure_ascii=False))
