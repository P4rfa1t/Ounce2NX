"""Deterministic 250 ms host workload model. All accounting is in KiB.

A group can occupy RAM, compressed RAM, or SD. Resident bytes in a GPU,
audio, IPC or otherwise pinned group are never offered for compression.
This is a scenario generator, not a cycle-accurate Switch emulator.
"""
from collections import deque
import ctypes as ct
from dataclasses import dataclass
import heapq
import random

TICK = 250
C = 64
M = 1024
KINDS = ('cpu', 'gpu', 'audio', 'video', 'ipc', 'cache', 'raw', 'pinned', 'lazy', 'read', 'touch')


TICKS = ("time_ms start_free_kib free_before_kib free_after_kib pinned_kib zram_kib sd_kib "
         "pending_before_kib pending_kib read_queue_kib tier own_chunks raw_chunks cold_s predicted "
         "drop_kib read_pct write_pct churn_pct packed_kib spilled_kib restored_kib blocked_touch_kib "
         "gpu_denied oom first_touch_kib read_served_kib live_groups logical_kib").split()
EVENTS = ("time_ms request_id action kind size_kib wait_ms free_kib zram_kib sd_kib detail").split()


class Policy:
    def __init__(self, library):
        self.lib = ct.CDLL(str(library))
        word = ct.c_uint32
        self.lib.o2n_lab_tick.argtypes = [word] * 6 + [ct.POINTER(word)]
        self.lib.o2n_lab_tick.restype = None
        self.lib.o2n_lab_fits.argtypes = [word] * 3
        self.lib.o2n_lab_fits.restype = word
        self.lib.o2n_lab_reset.argtypes = []
        self.lib.o2n_lab_reset.restype = None
        self.out = (word * 6)()

    def sample(self, left, drop=0, waiting=0, churn=0, read=0, write=0):
        self.lib.o2n_lab_tick(left, drop, waiting, churn, read, write, self.out)
        return tuple(self.out)

    def fits(self, left, need, sync=False):
        return bool(self.lib.o2n_lab_fits(left, need, sync))


def event(kind, mib, at=0, hold=0, every=0, count=1, jitter=0):
    return dict(kind=kind, mib=mib, at=at, hold=hold, every=every, count=count, jitter=jitter)


# All times in seconds. hold=0 means intentionally retained through the run.
def scenarios():
    e = event
    return {
        'steady': [e('cpu', 80, 1, 3, 4, 0), e('gpu', 96, 2, 4, 5, 0)],
        'spike': [e('cpu', 520, 3, 4, 12, 0), e('gpu', 384, 3, 5, 12, 0),
                  e('audio', 96, 3, 6, 12, 0), e('ipc', 3.5, 3, 0.5, 12, 0)],
        'overlap': [e('gpu', 460, 0, 12, 9, 0), e('cpu', 140, 0, 11, 9, 0),
                    e('video', 128, 9, 2, 9, 0), e('read', 36, 9, 0, 9, 0)],
        'pileup': [e('cache', 12, 1, 120, 1, 0), e('raw', 3, 1, 120, 1, 0),
                   e('touch', 8, 12, 0, 3, 0)],
        'leak': [e('pinned', 32, 0, 0, 1, 0)],
        'fence': [e('gpu', 160, 0, 18, 2, 0), e('video', 64, 0, 5, 3, 0)],
        'churn': [e('cache', 960), e('cpu', 200, 5, 2, 4, 0), e('touch', 128, 6, 0, 1, 0)],
        'slow-sd': [e('cache', 620), e('raw', 380), e('read', 2, 12, 0, 4, 0),
                    e('touch', 40, 15, 0, 5, 0)],
        'sd-blocked': [e('raw', 860), e('cache', 330), e('read', 8, 2, 0, 1, 0),
                       e('touch', 40, 15, 0, 5, 0)],
        'sd-full': [e('raw', 900), e('cache', 120), e('cpu', 256, 25, 4, 15, 0)],
        'burst-train': [e('cpu', 180, 1, 2, 0.5, 0, 70), e('gpu', 140, 1, 2, 0.5, 0, 30),
                        e('ipc', 3.5, 1, 0.25, 0.25, 0)],
        'ipc-edge': [e('pinned', 1028), e('ipc', 3.5, 1, 0.5, 2, 0),
                     e('ipc', 3.5625, 1, 0.75, 2, 0), e('gpu', 4, 1, 1, 2, 0)],
        'unload': [e('cache', 700, 0, 10, 15, 0), e('raw', 270, 0, 10, 15, 0),
                   e('touch', 40, 8, 0, 15, 0)],
        'no-sd': [e('raw', 970), e('cache', 192), e('cpu', 240, 10, 4, 10, 0)],
        'lazy': [e('lazy', 6000, 0, 24, 25, 0), e('touch', 128, 2, 0, 2, 0),
                 e('gpu', 224, 10, 5, 7, 0)],
        'concurrent': [e('gpu', 700, 0, 6, 10, 0), e('cpu', 320, 0, 7, 10, 0),
                       e('video', 96, 0, 4, 10, 0), e('ipc', 3.5625, 0, 0.5, 0.5, 0),
                       e('read', 12, 0, 0, 4, 0)],
        'recovery': [e('pinned', 1024, 0, 3, 10, 0), e('gpu', 256, 1, 2, 10, 0),
                     e('ipc', 3.5, 1, 0.5, 10, 0), e('cpu', 256, 1, 3, 10, 0)],
        'lifecycle': [e('cpu', 220, 0, 10, 60, 0), e('read', 160, 0, 0, 60, 0),
                      e('video', 140, 1, 7, 60, 0), e('audio', 96, 3, 50, 60, 0),
                      e('cache', 460, 6, 46, 60, 0), e('gpu', 300, 9, 26, 60, 0),
                      e('raw', 24, 12, 20, 2, 10), e('gpu', 360, 32, 20, 60, 0),
                      e('touch', 220, 36, 0, 60, 0), e('ipc', 3.5, 36, 0.5, 60, 0)],
        'avalanche': [e('cache', 16, 0, 40, 1, 0), e('raw', 6, 0, 35, 1, 0),
                      e('cpu', 512, 35, 3, 45, 0), e('gpu', 384, 35, 6, 45, 0),
                      e('read', 160, 34, 0, 45, 0), e('touch', 200, 35, 0, 45, 0)],
        'mixed': [e('cpu', 168, 0, 12, 5, 0, 80), e('gpu', 200, 0, 10, 4, 0, 110),
                  e('cache', 64, 0, 26, 4, 0, 32), e('audio', 96, 3, 9, 15, 0),
                  e('read', 48, 1, 0, 6, 0), e('touch', 96, 3, 0, 4, 0),
                  e('video', 120, 12, 8, 21, 0), e('ipc', 3.5625, 2, 0.25, 1, 0)],
    }


def validate(events):
    if not isinstance(events, list) or not 1 <= len(events) <= 128:
        raise ValueError('expected 1..128 events')
    result = []
    for row in events:
        if not isinstance(row, dict) or not {'kind', 'mib'} <= row.keys() or row.keys() - event('', 0).keys():
            raise ValueError('invalid event fields')
        spec = event(**row)
        if spec['kind'] not in KINDS:
            raise ValueError('unknown kind: ' + str(spec['kind']))
        for k in ('mib', 'at', 'hold', 'every', 'jitter', 'count'):
            v = spec[k]
            if type(v) not in (int, float) or not 0 <= v <= 100000:
                raise ValueError('invalid ' + k)
            if k in ('at', 'hold', 'every') and v * 4 != int(v * 4):
                raise ValueError('times must be multiples of 0.25 s')
        if type(spec['count']) is not int or (spec['count'] != 1 and not spec['every']):
            raise ValueError('repeated events require every > 0 and an integer count')
        if spec['jitter'] * 16 != int(spec['jitter'] * 16) or spec['mib'] <= spec['jitter'] or spec['mib'] > 16384 or spec['mib'] * 16 != int(spec['mib'] * 16):
            raise ValueError('mib must be a multiple of 1/16, above jitter and <= 16384')
        result.append(spec)
    return result


@dataclass
class Group:
    kind: str
    total: int
    born: int
    ram: int = 0
    packed: int = 0  # original size, modeled at 2:1
    sd: int = 0      # original size, raw 1:1 or cache 2:1
    hot_until: int = 0

    def disk(self, amount):
        return amount if self.kind == 'raw' else amount // 2


class Model:
    def __init__(self, policy, total, base, swap, speed, seed):
        if not 0 <= base < total <= 16384 or not 0 <= swap <= 4096 or not 0 <= speed <= 1024:
            raise ValueError('check base, RAM, swap and SD speed limits')
        self.policy = policy
        policy.lib.o2n_lab_reset()
        self.rng = random.Random(seed)
        self.total, self.base = total * M, base * M
        self.swap, self.speed = swap * M, speed * M // 4
        self.used, self.stored, self.packed = self.base, 0, 0
        self.peak = self.used
        self.peak_sd = self.peak_z = self.peak_logical = 0
        self.pending = []
        self.reads = deque()
        self.live, self.expire = {}, []
        self.now = self.serial = self.io_queue = 0
        self.first_block = self.first_oom = None
        self.stats = dict(oom=0, gpu_denied=0, waits=0, recovered=0, max_wait_ms=0,
                          below16_ms=0, below64_ms=0, peak_pending_kib=0, read_peak_kib=0,
                          packed_kib=0, spilled_kib=0, restored_kib=0, blocked_touch_kib=0, first_touch_kib=0,
                          read_busy_ms=0, critical_ticks=0, peak_pinned_kib=0)
        self.write_load = self.churn = 0
        self.events = None
        self.denials = {}
        self.stats.update(oom_capacity=0, oom_reclaim_window=0)

    def log(self, key, action, kind, size, wait=0, detail=''):
        if self.events is not None:
            self.events.writerow((self.now * TICK, key, action, kind, size, wait, self.free,
                                  self.packed, self.stored, detail))

    @property
    def free(self):
        return self.total - self.used

    def release(self, key, action="release"):
        g = self.live.pop(key)
        self.used -= g.ram + g.packed // 2
        self.stored -= g.disk(g.sd)
        self.packed -= g.packed // 2
        self.log(key, action, g.kind, g.total, detail=f'ram={g.ram} packed={g.packed} sd={g.sd}')

    def allocate(self, key, kind, size, hold):
        need = 0 if kind == 'lazy' else size
        if need and not self.policy.fits(self.free, need, kind == 'ipc'):
            # Sample both attempts. Later requests in this tick can change the ceiling.
            ceiling = self.free + self.packed + sum(g.ram for g in self.live.values()
                                                     if g.kind in ('cache', 'raw'))
            best_free, best_ceiling = self.denials.get(key, (0, 0))
            self.denials[key] = max(best_free, self.free), max(best_ceiling, ceiling)
            return False
        self.denials.pop(key, None)
        self.used += need
        self.live[key] = Group(kind, size, self.now, need)
        if hold:
            heapq.heappush(self.expire, (self.now + hold, key))
        return True

    def touch(self, request, size, io):
        # Demand may need temporary room for the complete decoded chunk.
        for key, g in self.live.items():
            if g.kind == 'lazy':
                want = min(size, g.total - g.ram)
                n = min(want, self.free // C * C)
                g.ram += n
                self.used += n
                self.stats['first_touch_kib'] += n
                self.stats['blocked_touch_kib'] += want - n
                if want:
                    self.log(request, 'first_touch', g.kind, n, detail=f'target={key} blocked={want-n}')
                size -= want
            if not (g.sd or g.packed) or not size:
                continue
            for source in ('packed', 'sd'):
                want = min(size, getattr(g, source))
                n = min(want, self.free // C * C)
                if source == 'sd':
                    n = min(n, (io if g.kind == 'raw' else 2 * io) // C * C)
                    io -= g.disk(n)
                    self.stored -= g.disk(n)
                    g.sd -= n
                else:
                    self.packed -= n // 2
                    self.used -= n // 2
                    g.packed -= n
                if n:
                    g.hot_until = self.now + 8
                    g.ram += n
                    self.used += n
                    self.stats['restored_kib'] += n
                self.stats['blocked_touch_kib'] += want - n
                if want:
                    self.log(request, 'restore_' + source, g.kind, n, detail=f'target={key} blocked={want-n}')
                size -= want
        if size:
            self.log(request, 'no_target', 'touch', size)
        return io

    def pack(self, out, io):
        tier, own, raw, age, predicted, cap = out
        if self.free >= 512 * M and not (predicted or self.pending):
            self.write_load = 0
            return
        before = io
        budget = own * C
        for key, g in self.live.items():
            if g.kind != 'cache' or self.now < g.hot_until or self.now - g.born < (4 if tier >= 3 else 20):
                continue
            n = min(g.ram, budget, 2 * (cap - self.packed))
            if n:
                g.ram -= n
                g.packed += n
                self.packed += n // 2
                self.used -= n // 2
                self.stats['packed_kib'] += n
                budget -= n
                self.log(key, "compress", g.kind, n)
            self.peak_z = max(self.peak_z, self.packed)
        for key, g in self.live.items():
            if not io or self.stored == self.swap:
                break
            if self.now < g.hot_until:
                continue
            space = min(io, self.swap - self.stored)
            if g.kind == 'cache':
                n = min(g.packed, 2 * space // C * C)
                g.packed -= n
                self.packed -= n // 2
            elif g.kind == 'raw' and self.now - g.born >= age * 4:
                n = min(g.ram, raw * C, space // C * C)
                g.ram -= n
                raw -= n // C
            else:
                continue
            g.sd += n
            self.used -= g.disk(n)
            self.stored += g.disk(n)
            io -= g.disk(n)
            self.stats['spilled_kib'] += n
            if n:
                self.log(key, 'spill', g.kind, n)
        self.write_load = (before - io) * 100 // max(1, self.speed)

    def check(self):
        groups = self.live.values()
        if not (self.base <= self.used <= self.total and 0 <= self.stored <= self.swap and
                self.used == self.base + sum(g.ram + g.packed // 2 for g in groups) and
                self.stored == sum(g.disk(g.sd) for g in groups) and
                self.packed == sum(g.packed // 2 for g in groups) and
                all(min(g.ram, g.sd, g.packed) >= 0 and
                    (g.ram <= g.total and not g.sd and not g.packed if g.kind == 'lazy'
                     else g.ram + g.sd + g.packed == g.total) for g in groups)):
            raise AssertionError(f'accounting mismatch at tick {self.now}')

    def run(self, name, events, seconds, ticks=None, journal=None):
        self.events = journal
        if journal is not None:
            journal.writerow(EVENTS)
        if ticks is not None:
            ticks.writerow(TICKS)
        specs = validate(events)
        schedule = [(int(e['at'] * 4), i, 0) for i, e in enumerate(specs)]
        heapq.heapify(schedule)
        st = self.stats
        for self.now in range(seconds * 4):
            start = self.free
            counters = ('packed_kib', 'spilled_kib', 'restored_kib', 'blocked_touch_kib', 'first_touch_kib')
            before = [st[k] for k in counters]
            while self.expire and self.expire[0][0] <= self.now:
                self.release(heapq.heappop(self.expire)[1])
            touches = []
            while schedule and schedule[0][0] == self.now:
                _, index, occurrence = heapq.heappop(schedule)
                e = specs[index]
                jitter = int(e['jitter'] * 16)
                amount = (int(e['mib'] * 16) + self.rng.randint(-jitter, jitter)) * C
                kind = e['kind']
                self.serial += 1
                self.log(self.serial, 'request', kind, amount, detail=f'event={index} hold_ms={int(e["hold"]*1000)}')
                if kind == 'read':
                    self.io_queue += amount
                    if len(self.reads) >= 100000:
                        raise ValueError('too many outstanding reads')
                    self.reads.append((self.serial, self.now, amount))
                elif kind == 'touch':
                    touches.append((self.serial, amount))
                else:
                    self.pending.append((self.now, kind, amount, int(e['hold'] * 4), self.serial))
                if not e['count'] or occurrence + 1 < e['count']:
                    heapq.heappush(schedule, (self.now + int(e['every'] * 4), index, occurrence + 1))
            if len(self.live) + len(self.pending) > 4096:
                raise ValueError('too many live groups; shorten retention or group small events')
            st['read_peak_kib'] = max(st['read_peak_kib'], self.io_queue)
            io = self.speed
            old = st['restored_kib']
            for request, size in touches:
                io = self.touch(request, size, io)
            served = min(io, self.io_queue)
            remaining = served
            while remaining:
                key, queued, amount = self.reads.popleft()
                done = min(remaining, amount)
                remaining -= done
                if done < amount:
                    self.reads.appendleft((key, queued, amount - done))
                self.log(key, 'read_done' if done == amount else 'read_part', 'read', done,
                         (self.now - queued) * TICK, f'left={amount - done}')
            self.io_queue -= served
            io -= served
            read = (self.speed - io) * 100 // max(1, self.speed)
            st['read_busy_ms'] += (self.speed - io) * TICK // max(1, self.speed)
            waiting = []
            for at, kind, amount, hold, key in self.pending:
                elapsed = (self.now - at) * TICK
                if self.allocate(key, kind, amount, hold):
                    st['recovered'] += elapsed != 0
                    st['max_wait_ms'] = max(st['max_wait_ms'], elapsed)
                    self.log(key, 'recovered' if elapsed else 'allocated', kind, amount, elapsed)
                else:
                    if self.first_block is None:
                        self.first_block = self.now * TICK
                    st['waits'] += elapsed == 0
                    self.log(key, 'retry' if elapsed else 'blocked', kind, amount, elapsed)
                    waiting.append((at, kind, amount, hold, key))
            self.pending = waiting
            pending = sum(p[2] for p in waiting)
            st['peak_pending_kib'] = max(st['peak_pending_kib'], pending)
            low = self.free
            self.peak = max(self.peak, self.used)
            drop = max(0, start - low)
            output = self.policy.sample(low, drop, len(waiting), self.churn, read, self.write_load)
            st['critical_ticks'] += output[0] >= 3
            churn_in = self.churn
            packed = st['packed_kib']
            self.pack(output, io)
            self.peak_sd = max(self.peak_sd, self.stored)
            ratio = min(100, 100 * (st['restored_kib'] - old) // max(C, st['packed_kib'] - packed))
            self.churn = (self.churn * 3 + ratio) // 4
            self.pending = []
            for at, kind, amount, hold, key in waiting:
                elapsed = (self.now - at) * TICK
                if self.allocate(key, kind, amount, hold):
                    st['recovered'] += 1
                    self.log(key, 'recovered', kind, amount, elapsed, 'after_reclaim')
                elif kind == 'gpu':
                    self.denials.pop(key)
                    st['gpu_denied'] += 1  # one 200 ms attempt inside this time slice
                    elapsed += 200
                    self.log(key, "gpu_denied", kind, amount, elapsed)
                elif elapsed >= 5000:
                    st['oom'] += 1
                    best, ceiling = self.denials.pop(key)
                    possible = self.policy.fits(ceiling, amount, kind == 'ipc')
                    reason = 'reclaim_window' if possible else 'capacity'
                    st['oom_' + reason] += 1
                    self.log(key, 'timeout', kind, amount, elapsed,
                             f'{reason} best_free_kib={best} best_ceiling_kib={ceiling}')
                    if self.first_oom is None:
                        self.first_oom = self.now * TICK
                else:
                    self.pending.append((at, kind, amount, hold, key))
                st['max_wait_ms'] = max(st['max_wait_ms'], elapsed)
            self.peak = max(self.peak, self.used)
            self.check()
            logical = sum(g.total for g in self.live.values())
            pinned = sum(g.ram for g in self.live.values() if g.kind not in ('cache', 'raw'))
            self.peak_logical = max(self.peak_logical, logical)
            st['peak_pinned_kib'] = max(st['peak_pinned_kib'], pinned)
            st['below16_ms'] += TICK * (min(low, self.free) < 16 * M)
            st['below64_ms'] += TICK * (min(low, self.free) < 64 * M)
            if ticks is not None:
                delta = [st[k] - v for k, v in zip(counters, before)]
                ticks.writerow((self.now * TICK, start, low, self.free, pinned, self.packed, self.stored,
                                pending, sum(p[2] for p in self.pending), self.io_queue, *output[:5],
                                drop, read, self.write_load, churn_in, *delta[:4], st['gpu_denied'],
                                st['oom'], delta[4], served, len(self.live), logical))
        self.now = seconds * 4
        for at, kind, amount, hold, key in self.pending:
            self.log(key, 'pending_at_end', kind, amount, (self.now - at) * TICK)
        for key, queued, amount in self.reads:
            self.log(key, 'read_pending', 'read', amount, (self.now - queued) * TICK)
        if self.io_queue != sum(item[2] for item in self.reads):
            raise AssertionError('read queue mismatch')
        expiring = {entry[1] for entry in self.expire}
        st.update(name=name, duration_s=seconds, min_free_kib=self.total - self.peak,
                  swap_mib=self.swap // M, sd_mib_s=self.speed * 4 // M,
                  peak_logical_kib=self.peak_logical, peak_sd_kib=self.peak_sd, peak_zram_kib=self.peak_z,
                  first_block_ms=self.first_block, first_oom_ms=self.first_oom,
                  end_read_queue_kib=self.io_queue, end_sd_kib=self.stored, end_zram_kib=self.packed,
                  end_live_kib=self.used - self.base, end_pending=len(self.pending),
                  end_retained_kib=sum(g.total for k, g in self.live.items()
                                       if k not in expiring))
        for key in list(self.live):
            self.release(key, "cleanup")
        self.check()
        st['residual_kib'] = self.used - self.base + self.stored
        return st
