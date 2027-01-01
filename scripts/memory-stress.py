#!/usr/bin/env python3
"""Run bounded native memory stress and deterministic game-session workloads."""
import argparse
import csv
from contextlib import redirect_stdout
import hashlib
import platform
import traceback
from datetime import datetime
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools/host'))
from o2n_memtimeline import Model, Policy, TICK, scenarios, validate

LABEL = {
    'recovery': '压力解除后重试', 'avalanche': '堆积后突增', 'lifecycle': '完整加载、切换和退出循环',
    'steady': '稳定对照', 'spike': '瞬间暴涨', 'overlap': '新旧场景重叠', 'pileup': '缓存持续堆积',
    'leak': '故意泄漏对照', 'fence': 'GPU 延迟释放', 'churn': '反复换页', 'slow-sd': '慢卡竞争',
    'sd-blocked': '读队列拥堵', 'sd-full': '小容量交换区', 'no-sd': '关闭交换',
    'burst-train': '连续尖峰', 'ipc-edge': '同步请求临界点', 'unload': '周期加载卸载',
    'lazy': '大堆逐步触碰', 'concurrent': '并发申请', 'mixed': '随机混合', 'custom': '自定义',
}
LEDGER = re.compile(rb'memory ledger: seq=\d+ tick=(\d+) frame=(\d+) final=\d valid=1 rc=0 total=(\d+) used=(\d+)')
MAX_LOG = 128 << 20


def build(directory):
    env = os.environ.copy()
    if os.name == 'nt':
        prefix = Path(env.get('MSYSTEM_PREFIX', env.get('SystemDrive', 'C:') + '/msys64/ucrt64'))
        if (prefix / 'bin/gcc.exe').exists():
            env['PATH'] = str(prefix / 'bin') + os.pathsep + env['PATH']
    compiler = shutil.which(env.get('CC', 'gcc'), path=env['PATH'])
    if not compiler:
        raise ValueError('需要 GCC 和 LZ4 开发库，见 docs/memory-lab.md')
    flags = [compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', '-Iinclude']
    if env.get('LZ4_INCLUDE'):
        flags += ['-I' + str(Path(env['LZ4_INCLUDE']).resolve())]
    windows = os.name == 'nt'
    exe = directory / ('stress.exe' if windows else 'stress')
    lib = directory / ('policy.dll' if windows else 'policy.so')
    common = ['src/common/' + s + '.c' for s in ('zram_pool', 'giveback', 'codec', 'util', 'reclaim_sched', 'commit')]
    linker = ['-static', '-llz4'] if windows else ['-l:liblz4.so.1']
    for command in (['tests/test_memory_stress.c', *common, *linker, '-o', exe],
                    ['-shared', '-static-libgcc' if windows else '-fPIC', 'tools/host/o2n_memlab.c',
                     'src/common/reclaim_sched.c', '-o', lib]):
        proc = subprocess.run(flags + command, cwd=ROOT, env=env, timeout=120, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT)
        if proc.stdout:
            print(proc.stdout.decode('utf8', 'replace'))
        proc.check_returncode()
    return exe, lib


def native(exe, rounds, seed, free, raw, path, trace=None):
    args = [exe, str(rounds), str(seed), str(free), str(raw)]
    args.extend(['trace' if trace else 'normal', 'csv'])
    data = ''
    if trace:
        data = ''.join(f'{kib} {ms}\n' for kib, ms, *_ in trace)
    with path.open('wb') as f:
        p = subprocess.run(args, input=data, text=True, stdout=f, stderr=subprocess.PIPE,
                           cwd=exe.parent, timeout=max(60, rounds // 3 + 30))
    print(path.name, p.stderr.strip())
    p.check_returncode()
    stats = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', p.stderr)}
    stats['file'] = path.name
    if stats['saved'] != stats['restored'] or stats['residual_kib']:
        raise AssertionError('原生压力测试对账失败')
    return stats


def parse_log(stream):
    trace, previous, build_id = [], None, 'unknown'
    gpu_fail = max_back = remainder = 0
    sync_fail = False
    pairs = short = last_frame = None
    final_sample = False
    pressure_count = low_count = 0
    ipc = None
    total_read = 0
    while True:
        line = stream.readline(65536)
        if not line:
            break
        total_read += len(line)
        if total_read > MAX_LOG:
            raise ValueError('单份日志超过 128 MiB')
        if b'runtime (build ' in line:
            found = re.search(rb'runtime \(build ([a-fA-F0-9]{8,64})', line)
            if found:
                if build_id != 'unknown' and build_id != found[1].decode('ascii'):
                    raise ValueError('同一份日志出现多个构建版本，请按启动场次分开')
                build_id = found[1].decode('ascii')
        if b'memory ledger: seq=' in line:
            m = LEDGER.search(line)
            if m:
                tick, frame, total, used = map(int, m.groups())
                if previous is not None and tick < previous:
                    raise ValueError('采样时钟倒退，请按启动场次分开')
                delta, remainder = divmod(0 if previous is None else tick - previous + remainder, 19200)
                if not total or not 0 <= used <= total <= 16384 << 20 or not 0 <= delta <= 86400000:
                    raise ValueError('日志中的内存或时钟采样无效，请按启动场次分开')
                trace.append(((total - used) // 1024, delta, frame, tick, total, used))
                previous = tick
                last_frame = frame
                final_sample = b'final=1 ' in m[0]
                if len(trace) > 100000:
                    raise ValueError('单场最多 100000 个样本')
        if b'memory pressure:' in line:
            value = re.search(rb'\bfree_mib=(\d+)', line)
            if value:
                pressure_count += 1
                low_count += int(value[1]) < 16
            value = re.search(rb'\bfree_pairs=(\d+)', line)
            if value:
                pairs = int(value[1]) if pairs is None else min(pairs, int(value[1]))
        if b'backing_short=' in line:
            value = re.search(rb'\bbacking_short=(\d+)', line)
            if value:
                short = int(value[1])
        if b'sync IPC backing:' in line:
            value = re.search(rb'need_KiB=(\d+) free_KiB=(\d+) retries=(\d+) elapsed_ms=(\d+)', line)
            if value:
                ipc = dict(zip(('need_kib', 'free_kib', 'retries', 'elapsed_ms'), map(int, value.groups())))
        gpu_fail += b'backing retry ' in line and b'rc 0x10801' in line
        sync_fail |= b'before svc 0x21 failed: 0x10801' in line
        if b'GPU blocks took' in line:
            m = re.search(rb'GPU blocks took \d+ ms \((\d+) backing', line)
            if m:
                max_back = max(max_back, int(m[1]))
    return trace, dict(build=build_id, samples=len(trace), min_sample_kib=min((t[0] for t in trace), default=None),
                       last_sample_frame=last_frame, last_sample_final=final_sample,
                       sample_span_ms=sum(t[1] for t in trace), pressure_samples=pressure_count,
                       pressure_below16=low_count, min_free_pairs=pairs, last_backing_short=short,
                       last_sync_ipc_failure=ipc, gpu_fail=gpu_fail, max_logged_backing_ms=max_back, sync_fail=sync_fail)


def inputs(path):
    if path.suffix.lower() != '.zip':
        with path.open('rb') as stream:
            yield 'log', parse_log(stream)
        return
    with zipfile.ZipFile(path) as archive:
        files = [i for i in archive.infolist() if i.filename.split('/')[-1].lower() in ('last.log', 'crash.log', 'prev.log')]
        if not files or len(files) > 12 or sum(i.file_size for i in files) > MAX_LOG * 2:
            raise ValueError('ZIP 需包含 1–12 份运行日志，合计不超过 256 MiB')
        for info in files:
            with archive.open(info) as stream:
                yield info.filename.split('/')[-1], parse_log(stream)


def checkpoint(output, results):
    tmp = output / 'summary.tmp'
    with tmp.open('w', encoding='utf8', newline='\n') as f:
        json.dump(results, f, indent=2, ensure_ascii=False)
        f.write('\n')
    tmp.replace(output / 'summary.json')


def run(args, exe, policy, output, results):
    presets = scenarios()
    if args.custom:
        if args.custom.stat().st_size > 65536:
            raise ValueError('自定义场景不得超过 64 KiB')
        presets['custom'] = validate(json.loads(args.custom.read_text(encoding='utf-8-sig')))
    names = args.scene or (['custom'] if args.custom else list(presets))
    names = list(dict.fromkeys(names))
    if 'custom' in names and 'custom' not in presets:
        raise ValueError('请用 --custom 提供自定义场景')
    results['workloads'] = {name: presets[name] for name in names}
    checkpoint(output, results)
    print('真实 C 模块：每次读回逐字节核对，注入映射失败、写入中断、CRC 错误。', flush=True)
    for free, raw in [(0, 100), (240, 35), (4096, 65), (16384, 20), (262144, 0)]:
        print(f'原生测试 free_kib={free} raw_pct={raw}')
        r = native(exe, args.rounds, args.seed, free, raw, output / f'native-{free}-{raw}.csv')
        results['native'].append(r)
        checkpoint(output, results)
        print(f"  余量 {free:6} KiB  噪声 {raw:3}%  校验 {r['restored']} 块  供给不足 {r['denied']} 次  残留 0", flush=True)
    print('时间线模拟：故意施压允许出现 OOM；等待为模型估计，不是真机帧时间。', flush=True)
    for name in names:
        speed = {'slow-sd': 2, 'sd-blocked': 1}.get(name, args.speed)
        swap = {'sd-full': 16, 'no-sd': 0}.get(name, args.swap)
        model = Model(policy, args.ram, args.base, swap, speed, args.seed)
        print(f'开始 {name}  SD={swap} MiB  IO={speed} MiB/s')
        with (output / (name + '.csv')).open('w', newline='', encoding='utf8') as ticks, \
                (output / (name + '-events.csv')).open('w', newline='', encoding='utf8') as journal:
            s = model.run(name, presets[name], args.seconds, csv.writer(ticks, lineterminator='\n'),
                          csv.writer(journal, lineterminator='\n'))
        s['label'] = LABEL[name]
        results['scenes'].append(s)
        checkpoint(output, results)
        print(f"  {LABEL[name]}：最低 {s['min_free_kib']/1024:.2f} MiB，申请超时 {s['oom']}，"
              f"（容量不足 {s['oom_capacity']}，理论可回收 {s['oom_reclaim_window']}），"
              f"GPU 拒绝 {s['gpu_denied']}，等待后恢复 {s['recovered']}，低于 16 MiB {s['below16_ms']/1000:g} 秒", flush=True)
    if args.custom:
        (output / 'custom.json').write_text(json.dumps(presets['custom'], indent=2) + '\n', encoding='utf8')
    for num, path in enumerate(args.logs, 1):
        for label, (samples, facts) in inputs(path):
            prefix = 'capture-' + str(len(results['captures']) + 1)
            facts['source'] = f'{num}/{label}'
            print(f"日志 {num}/{label}：{facts['build']}，{len(samples)} 个余量采样，"
                  f"GPU 失败 {facts['gpu_fail']} 次，最高记录 {facts['max_logged_backing_ms']} ms", flush=True)
            results['captures'].append(facts)
            checkpoint(output, results)
            if samples:
                facts['samples_file'] = prefix + '-samples.csv'
                with (output / facts['samples_file']).open('w', newline='', encoding='utf8') as f:
                    w = csv.writer(f, lineterminator='\n')
                    w.writerow(('round', 'free_kib', 'delta_ms', 'frame', 'tick', 'total_bytes', 'used_bytes'))
                    w.writerows((i, *item) for i, item in enumerate(samples, 1))
                facts['replay'] = native(exe, len(samples), args.seed, 0, 35, output / (prefix + '.csv'), samples)
                print('  余量序列 + 合成数据回放校验通过（非原游戏指令回放）', flush=True)
            else:
                print('  无有效账本采样，仅汇总，不算回放通过。')
            checkpoint(output, results)
    # Default controls must distinguish normal operation from forced exhaustion.
    if (args.ram, args.base, args.seconds >= 60) == (3285, 2240, True):
        for s in results['scenes']:
            if s['name'] == 'unload' and args.seconds % 15 == 0 and (s['end_live_kib'] or s['end_sd_kib']):
                raise AssertionError('卸载后仍有占用')
            if (s['name'] == 'steady' and (s['oom'] or s['gpu_denied'])) or (
                    s['name'] == 'leak' and not (s['oom'] and s['end_retained_kib'])) or (s['name'] == 'recovery' and not s['recovered']):
                raise AssertionError('对照场景未命中预期：' + s['name'])
    if args.strict and any(s['end_read_queue_kib'] or s['oom'] or s['gpu_denied'] or s['blocked_touch_kib'] or s['end_pending']
                           for s in results['scenes']):
        results['status'] = 'strict_failed'
        raise ValueError('严格模式：检测到超时、拒绝、触碰受阻或未完成的申请')


class Console:
    def __init__(self, log):
        self.out, self.log = sys.stdout, log

    def write(self, text):
        self.log.write(text)
        return self.out.write(text)

    def flush(self):
        self.log.flush()
        self.out.flush()


def execute(args, output):
    results = dict(schema=2, status='running', started=datetime.now().isoformat(), tick_ms=TICK,
                   system=platform.system(), python=platform.python_version(),
                   settings={k: v for k, v in vars(args).items() if k not in ('logs', 'custom')},
                   native=[], scenes=[], captures=[])
    checkpoint(output, results)
    try:
        print('输出目录', output.relative_to(ROOT))
        print('参数', results['settings'])
        with tempfile.TemporaryDirectory(prefix='o2n-lab-') as tmp:
            exe, lib = build(Path(tmp))
            results['sha256'] = {f.name: hashlib.sha256(f.read_bytes()).hexdigest() for f in
                                 (exe, lib, Path(__file__), ROOT / 'tools/host/o2n_memtimeline.py')}
            policy = Policy(lib)
            try:
                run(args, exe, policy, output, results)
            finally:
                if os.name == 'nt':
                    import _ctypes
                    _ctypes.FreeLibrary(policy.lib._handle)
        results['status'] = 'completed'
        print('校验完成。场景中的失败次数是观测结果，不等于测试程序出错。')
    except BaseException as exc:
        if results['status'] == 'running':
            results['status'] = 'interrupted' if isinstance(exc, KeyboardInterrupt) else 'failed'
        results['error'] = f'{type(exc).__name__}: {exc}'
        traceback.print_exc(file=sys.stdout)
        raise
    finally:
        results['finished'] = datetime.now().isoformat()
        checkpoint(output, results)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('logs', nargs='*', type=Path)
    p.add_argument('--scene', choices=[*scenarios(), 'custom'], action='append')
    p.add_argument('--custom', type=Path)
    p.add_argument('--seconds', type=int, default=180)
    p.add_argument('--rounds', type=int, default=20)
    p.add_argument('--seed', type=int, default=12345)
    p.add_argument('--ram', type=int, default=3285)
    p.add_argument('--base', type=int, default=2240)
    p.add_argument('--swap', type=int, default=512)
    p.add_argument('--speed', type=int, default=32)
    p.add_argument('--strict', action='store_true')
    p.add_argument('--menu', action='store_true', help=argparse.SUPPRESS)
    args = p.parse_args()
    if args.menu and len(sys.argv) == 2:
        print('Ounce2NX 内存压力测试')
        print(f'1  快速测试，{len(scenarios())} 个场景各模拟 3 分钟')
        print('2  长时间测试，全部场景各模拟 1 小时')
        print('也可以把日志或 ZIP 拖到启动文件上。按 Enter 默认快速测试。')
        choice = input('请选择 1 / 2  ').strip() or '1'
        if choice == '2':
            args.seconds, args.rounds = 3600, 200
        elif choice != '1':
            p.error('请输入 1 或 2')
    del args.menu
    if not (1 <= args.seconds <= 86400 and 1 <= args.rounds <= 100000 and 0 <= args.seed <= 0xffffffff):
        p.error('seconds 1..86400, rounds 1..100000, seed 0..4294967295')
    root = ROOT / 'build/memory-lab'
    root.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix=datetime.now().strftime('%Y%m%d-%H%M%S-'), dir=root))
    try:
        with (output / 'run.log').open('w', encoding='utf8', newline='\n', buffering=1) as log:
            with redirect_stdout(Console(log)):
                execute(args, output)
    finally:
        bundle = output.with_suffix('.zip')
        with zipfile.ZipFile(bundle, 'w', zipfile.ZIP_DEFLATED, compresslevel=3) as archive:
            for file in sorted(output.iterdir()):
                if file.is_file() and file.suffix in ('.csv', '.json', '.log'):
                    archive.write(file, file.name)
        print('完整日志包', bundle.relative_to(ROOT))


if __name__ == '__main__':
    try:
        main()
    except (ValueError, OSError, zipfile.BadZipFile, subprocess.SubprocessError, AssertionError) as exc:
        sys.exit(f'测试停止：{exc}')
