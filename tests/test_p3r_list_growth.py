"""Run the generated P3R list guards on synthetic state, without a game dump."""

from pathlib import Path
import struct
import unittest

try:
    import unicorn as uc
    from unicorn import arm64_const as arm
except ModuleNotFoundError:
    uc = None


PATCH = (Path(__file__).resolve().parents[1] / 'games/persona-3-reload/versions/262144'
         / 'patches/19-list-growth.ini')
# Module-relative cave placement observed with the 262144 layout.
CAVE = 0xa887690
LIST = 0x10000000
ITEM = LIST + 0x1000
AGGREGATE = LIST + 0x2000
MAX_INT = 0x7fffffff


def address(token):
    module, offset = token.split('+')
    return {'main': 0, 'cave': CAVE}[module] + int(offset, 0)


def word(pc, token):
    if ':' not in token:
        return int(token, 0)
    opcode, target = token.split(':')
    delta = address(target) - pc
    if delta % 4 or not -(1 << 27) <= delta < 1 << 27:
        raise ValueError(f'branch out of range at {pc:#x}')
    return {'b': 0x14000000, 'bl': 0x94000000}[opcode] | ((delta >> 2) & 0x3ffffff)


def program():
    code = {}
    entries = []
    logger = None
    for line in PATCH.read_text(encoding='utf-8').splitlines():
        if not line.startswith(('patch = ', 'code = ', 'game_log = ')):
            continue
        kind, _, start, *words = line.split()
        pc = address(start)
        if kind == 'game_log':
            logger = pc
            continue
        if kind == 'patch':
            entries.append(pc)
            words = words[1:2]
        for token in words:
            if pc in code:
                raise ValueError(f'duplicate word at {pc:#x}')
            code[pc] = word(pc, token)
            pc += 4
    return code, sorted(entries), logger


class LayoutTest(unittest.TestCase):
    def test_probes(self):
        rows = PATCH.read_text(encoding='utf-8').splitlines()
        probes = [row.split() for row in rows if row.startswith('probe = ')]
        self.assertEqual([(address(row[2]), int(row[3], 0)) for row in probes],
                         [(0x183a3e0, 0x910023e0), (0x1826828, 0x910023e0),
                          (0x2b0c4b0, 0xaa1f03e0), (0x2b0c38c, 0xaa1f03e0)])
        self.assertTrue(all(len(' '.join(row[4:]).encode()) < 64 for row in probes))
        self.assertEqual([row for row in rows if row.startswith('probe_if = ')],
                         ['probe_if = main+0x2b0c4b0 x1 >= 0x20001',
                          'probe_if = main+0x2b0c38c x1 >= 0x20001'])
        self.assertEqual([row.split(' = ')[1] for row in rows if row.startswith('stall_dump = ')],
                         ['main+0x183a3e0 x20+0x20:0x18', 'main+0x1826828 x19+0x28:0x28',
                          'main+0x2b0c4b0 x19+0x800:0x10', 'main+0x2b0c38c x19+0x2800:0x10'])

    def test_relocations(self):
        code, entries, logger = program()
        self.assertEqual(entries, [0x2af5128, 0x2b0c138, 0x2b0c1d8, 0x2b0c2f0,
                                   0x2b0c328, 0x2b0c418, 0x2b0c450, 0x2c42918])
        self.assertEqual(logger, 0x36007a4)
        self.assertTrue(all(CAVE + 0x294 <= pc < CAVE + 0x4000
                            for pc in code if pc not in entries))


@unittest.skipIf(uc is None, 'install unicorn to execute AArch64 cave instructions')
class ListGrowthTest(unittest.TestCase):
    def setUp(self):
        code, entries, logger = program()
        (self.collect, self.pass40, self.append, self.capacity40, self.resize40,
         self.capacity, self.resize8, self.stack40) = entries
        self.cpu = cpu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
        for page in {addr & ~4095 for addr in [*code, logger]}:
            cpu.mem_map(page, 4096)
        for pc, value in code.items():
            cpu.mem_write(pc, struct.pack('<I', value))
        cpu.mem_map(LIST, 0x8000)
        cpu.reg_write(arm.UC_ARM64_REG_SP, LIST + 0x4000)
        cpu.mem_write(logger, struct.pack('<I', 0xd65f03c0))  # ret
        cpu.hook_add(uc.UC_HOOK_CODE, self.log, begin=logger, end=logger)
        self.logs = []

    def log(self, cpu, pc, size, data):
        x0 = arm.UC_ARM64_REG_X0
        message = bytes(cpu.mem_read(cpu.reg_read(x0), 128)).split(b'\0')[0]
        count = 6
        if message.startswith(b'render40 growth'):
            count = 4
        self.logs.append((message, *(cpu.reg_read(x0 + i) for i in range(1, count + 1))))
        for i in range(18):
            cpu.reg_write(x0 + i, 0xdead0000 + i)
        cpu.reg_write(arm.UC_ARM64_REG_NZCV, 0)

    def execute(self, entry, registers):
        self.logs.clear()
        for index, value in registers.items():
            self.cpu.reg_write(arm.UC_ARM64_REG_X0 + index, value)
        self.cpu.emu_start(entry, entry + 4, count=2048)
        self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_PC), entry + 4)
        self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_SP), LIST + 0x4000)
        for i in (19, 21, 24):
            if i in registers and not (entry == self.capacity40 and i == 19):
                self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X0 + i), registers[i])

    def test_append40(self):
        live = {i: 0x12340000 + i for i in (8, 9, 10, 11, 13)}
        for stack in (False, True):
            header = LIST + (0x4000 + 0x2978 if stack else 0x2800)
            for ptr in (0, ITEM, 0xfffffffff, ITEM + 4, 1 << 39, 8):
                for cap in (0, 256, 512, MAX_INT, 0xffffffff):
                    for n in (-2**31, -1, 0, 255, 256, 257, MAX_INT):
                        with self.subTest(stack=stack, ptr=ptr, cap=cap, n=n):
                            self.cpu.mem_write(header, struct.pack('<QiI', ptr, n, cap))
                            self.execute(self.stack40 if stack else self.pass40,
                                         {**live, 21: LIST, 24: 7})
                            reset = (not 0 <= n <= 256 if not ptr else
                                     ptr != ITEM or cap != 512 or not 0 <= n <= cap)
                            index = arm.UC_ARM64_REG_X27 if stack else arm.UC_ARM64_REG_X1
                            self.assertEqual(self.cpu.reg_read(index),
                                             0 if reset else n % (2**64 if stack else 2**32))
                            expected = 256 if reset or not ptr else cap
                            self.assertEqual(struct.unpack('<QiI', self.cpu.mem_read(header, 16)),
                                             (0 if reset else ptr, 0 if reset else n, expected))
                            self.assertEqual(len(self.logs), int(reset))
                            if stack:
                                for reg, value in live.items():
                                    self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X0 + reg), value)

    def test_capacity40(self):
        crash = 0x920dd3000 // 40
        for ptr in (0, ITEM, 0xfffffffff):
            for old, num in ((512, 513), (256, 257), (257, 258), (-1, 257), (256, 999), (crash - 1, crash)):
                for slots in (256, 257, 384, 3276, 3277, crash, MAX_INT, 0xffffffff):
                    with self.subTest(ptr=ptr, old=old, num=num, slots=slots):
                        self.cpu.mem_write(LIST + 0x2800, struct.pack('<QII', ptr, num, 512 if ptr else 256))
                        # Only GT matters for the displaced signed CSEL.
                        gt = num > (slots if slots <= MAX_INT else slots - 2**32)
                        self.cpu.reg_write(arm.UC_ARM64_REG_NZCV, 0 if gt else 1 << 30)
                        self.execute(self.capacity40, {8: slots, 9: MAX_INT, 19: old % 2**32,
                                                       20: LIST, 21: num})
                        selected = MAX_INT if gt else slots
                        bad = not ptr and (not 0 <= old <= 256 or num != old + 1
                                           or not 257 <= selected <= 3276)
                        if ptr:
                            valid = ptr == ITEM and old == 512 and num == 513
                            self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X2),
                                             min(selected, 2**20) if valid else 256)
                            self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X19), old if valid else 0)
                            self.assertEqual(len(self.logs), int(not valid))
                            if not valid:
                                self.assertEqual(struct.unpack('<QII', self.cpu.mem_read(LIST + 0x2800, 16)),
                                                 (0, 1, 256))
                            continue
                        copy = 0 if not ptr and not 0 <= old <= 256 else old
                        self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X19), copy % 2**32)
                        self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X2), 512 if bad else selected)
                        self.assertEqual(struct.unpack('<QII', self.cpu.mem_read(LIST + 0x2800, 16)),
                                         (ptr, copy + 1 if bad else num, 256))
                        self.assertEqual(len(self.logs), int(bad))
                        if bad:
                            self.assertEqual(self.logs[0][1:], (old % 2**32, selected, num, selected * 40))

    def test_append(self):
        for count, capacity, external in [(0, 256, 0), (255, 256, 0), (256, 256, 0),
                                          (256, 4096, 0), (256, 0, 0), (257, 256, 0),
                                          (-1, 256, 0), (-2**31, 0, 0), (MAX_INT, 42, 0),
                                          (256, 512, ITEM), (20000, 32768, ITEM)]:
            with self.subTest(count=count, capacity=capacity, external=external):
                self.cpu.mem_write(LIST + 0x800, struct.pack('<QiI', external, count, capacity))
                self.cpu.mem_write(ITEM + 12, struct.pack('<H', 1001))
                self.cpu.mem_write(AGGREGATE, struct.pack('<III', 5, 9000, 7))
                self.execute(self.append, {3: ITEM, 9: AGGREGATE, 10: 4, 19: LIST, 21: ITEM, 24: 3})
                damaged = not external and not 0 <= count <= 256
                self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X20), 0 if damaged else count)
                expected = capacity if external else 256
                self.assertEqual(struct.unpack('<QiI', self.cpu.mem_read(LIST + 0x800, 16)),
                                 (external, 0 if damaged else count, expected))
                self.assertEqual(struct.unpack('<III', self.cpu.mem_read(AGGREGATE, 12)),
                                 (5, 1001 if damaged else 9000, 7))
                self.assertEqual(len(self.logs), int(damaged))
                if damaged:
                    self.assertTrue(self.logs[0][0].startswith(b'render list reset'))
                    self.assertEqual(self.logs[0][1:], (3, count & 0xffffffff, capacity, LIST, external, 8))

    def test_append_boundary_matrix(self):
        from itertools import product
        counts = (-2**31, -256, -1, 0, 1, 2, 254, 255, 256, 257, 258, MAX_INT)
        capacities = (0, 1, 255, 256, 257, 512, 16384, MAX_INT, 0xffffffff)
        for count, cap, ptr in product(counts, capacities, (0, ITEM, 0xfffffffff, ITEM + 4, 1 << 39)):
            with self.subTest(count=count, capacity=cap, external=ptr):
                self.cpu.mem_write(LIST + 0x800, struct.pack('<QiI', ptr, count, cap))
                self.cpu.mem_write(ITEM + 12, struct.pack('<H', 65535))
                self.cpu.mem_write(AGGREGATE, struct.pack('<III', 11, 555555, 17))
                self.execute(self.append, {3: ITEM, 9: AGGREGATE, 10: 4, 19: LIST, 21: ITEM, 24: 3})
                reset = (not 0 <= count <= 256 if not ptr else
                         ptr != ITEM or not 256 < cap <= 2**20 or not 0 <= count <= cap)
                self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X20),
                                 0 if reset else count % 2**64)
                expected = 256 if reset or not ptr else cap
                self.assertEqual(struct.unpack('<QiI', self.cpu.mem_read(LIST + 0x800, 16)),
                                 (0 if reset else ptr, 0 if reset else count, expected))
                self.assertEqual(struct.unpack('<III', self.cpu.mem_read(AGGREGATE, 12)),
                                 (11, 65535 if reset else 555555, 17))
                self.assertEqual(len(self.logs), int(reset))

    def test_resize_to_inline(self):
        for entry, stride in ((self.resize40, 40), (self.resize8, 8)):
            header = LIST + stride * 256
            for ptr in (0, ITEM, 0xfffffffff, 8, ITEM + 4, (1 << 39) - 8, 1 << 39):
                with self.subTest(stride=stride, external=ptr):
                    self.cpu.mem_write(header, struct.pack('<QII', ptr, 3, 256))
                    self.execute(entry, {0: LIST, 1: 2, 2: 256, 3: stride})
                    bad = ptr not in (0, ITEM)
                    self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X8), 0 if bad else ptr)
                    self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X1), 0 if bad else 2)
                    self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X0), LIST)
                    self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X3), stride)
                    if bad:
                        self.assertEqual(self.logs[0][2:], (3, 256, LIST, ptr, stride))
                        self.assertEqual(struct.unpack('<QII', self.cpu.mem_read(header, 16)),
                                         (0, 0, 256))

    def test_worker_totals(self):
        frame = LIST + 0x3000
        self.cpu.reg_write(arm.UC_ARM64_REG_FP, frame)
        self.cpu.mem_map(LIST + 0x10000, 0xc0000)
        workers = [LIST + 0x10000 + i * 0x40000 for i in range(3)]
        self.cpu.mem_write(frame - 0x40, struct.pack('<QI', ITEM, len(workers)))
        self.cpu.mem_write(ITEM, struct.pack('<3Q', *workers))
        for index in (0, 10, 19):
            damaged = []
            for worker, (ptr, n, cap) in zip(workers, [(0, 7, 256), (0, 0x42caa05b, 0x42f4cd16),
                                                       (ITEM, 46835302, 46835302)]):
                for offset in (index * 0x2810 + 0x2800, index * 0x810 + 0x32940):
                    header = worker + 0x18a8 + offset
                    self.cpu.mem_write(header, struct.pack('<QII', ptr, n, cap))
                    if n != 7:
                        damaged.append(header)
            self.execute(self.collect, {20: 0x18a8, 21: LIST, 24: 0x32948, 25: index,
                                        27: 0x2810, 28: 0x810})
            self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X1), 7)
            self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X22), 7)
            self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X0), LIST + index * 16)
            self.assertEqual(len(self.logs), 4)
            for header in damaged:
                self.assertEqual(struct.unpack('<QII', self.cpu.mem_read(header, 16)), (0, 0, 256))

        # Each worker is individually valid. Only the last one would push
        # the sum past the pass limit, so only its source may be cleared.
        for worker, n in zip(workers, (2**19, 2**19, 1)):
            for offset in (0x2800, 0x32940):
                header = worker + 0x18a8 + offset
                self.cpu.mem_write(header, struct.pack('<QII', ITEM, n, 2**19))
        self.execute(self.collect, {20: 0x18a8, 21: LIST, 24: 0x32948, 25: 0,
                                    27: 0x2810, 28: 0x810})
        self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X1), 2**20)
        self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X22), 2**20)
        self.assertEqual(len(self.logs), 2)

    def test_growth(self):
        for slots in (0, 256, 257, 384, 512, 16384, 16385, MAX_INT, 0xffffffff):
            for external in (0, ITEM):
                with self.subTest(slots=slots, external=external):
                    count = 513 if external else 257
                    self.cpu.mem_write(LIST + 0x800, struct.pack('<QII', external, count, 512 if external else 256))
                    # NZCV from the game's signed comparison of count and rounded slots.
                    delta = (count - slots) & 0xffffffff
                    overflow = ((count ^ slots) & (count ^ delta)) >> 31
                    flags = ((delta >> 31) << 3) | ((delta == 0) << 2) | ((count >= slots) << 1) | overflow
                    self.cpu.reg_write(arm.UC_ARM64_REG_NZCV, flags << 28)
                    self.execute(self.capacity, {8: slots, 9: MAX_INT, 19: count - 1, 20: LIST, 21: count})
                    selected = slots if count <= slots <= MAX_INT else MAX_INT
                    if external:
                        selected = min(selected, 2**20)
                    invalid = not external and not 257 <= selected <= 16384
                    self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X2), 512 if invalid else selected)
                    self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X20), LIST)
                    self.assertEqual(len(self.logs), int(invalid))
                    if invalid:
                        self.assertTrue(self.logs[0][0].startswith(b'render list growth'))
                        self.assertIn(b'would_bytes=%lu Num=%d Max=%u using=512', self.logs[0][0])
                        self.assertEqual(self.logs[0][1:], (count, selected, slots, selected * 8, count, 256))


if __name__ == '__main__':
    unittest.main()
