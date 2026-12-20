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
        self.assertEqual(entries, [0x2b0c138, 0x2b0c1d8, 0x2b0c2f0, 0x2b0c418, 0x2c42918])
        self.assertEqual(logger, 0x36007a4)
        self.assertTrue(all(CAVE + 0x294 <= pc < CAVE + 0x4000
                            for pc in code if pc not in entries))


@unittest.skipIf(uc is None, 'install unicorn to execute AArch64 cave instructions')
class ListGrowthTest(unittest.TestCase):
    def setUp(self):
        code, entries, logger = program()
        self.pass40, self.append, self.capacity40, self.capacity, self.stack40 = entries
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
        count = 6 if message.startswith(b'render list growth') else 3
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
        self.cpu.emu_start(entry, entry + 4, count=64)
        self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_PC), entry + 4)
        self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_SP), LIST + 0x4000)
        for i in (19, 21, 24):
            if i in registers and not (entry == self.capacity40 and i == 19):
                self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X0 + i), registers[i])

    def test_append40(self):
        live = {i: 0x12340000 + i for i in (8, 9, 10, 11, 13)}
        for stack in (False, True):
            header = LIST + (0x4000 + 0x2978 if stack else 0x2800)
            for ptr in (0, ITEM):
                for cap in (0, 256, MAX_INT, 0xffffffff):
                    for n in (-2**31, -1, 0, 255, 256, 257, MAX_INT):
                        with self.subTest(stack=stack, ptr=ptr, cap=cap, n=n):
                            self.cpu.mem_write(header, struct.pack('<QiI', ptr, n, cap))
                            self.execute(self.stack40 if stack else self.pass40,
                                         {**live, 21: LIST, 24: 7})
                            reset = not ptr and not 0 <= n <= 256
                            index = arm.UC_ARM64_REG_X27 if stack else arm.UC_ARM64_REG_X1
                            self.assertEqual(self.cpu.reg_read(index),
                                             0 if reset else n % (2**64 if stack else 2**32))
                            expected = 256 if reset or (not ptr and n == 256) else cap
                            self.assertEqual(struct.unpack('<QiI', self.cpu.mem_read(header, 16)),
                                             (ptr, n, expected))
                            self.assertEqual(len(self.logs), int(reset))
                            if stack:
                                for reg, value in live.items():
                                    self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X0 + reg), value)

    def test_capacity40(self):
        crash = 0x920dd3000 // 40
        for ptr in (0, ITEM):
            for old, num in ((256, 257), (257, 258), (-1, 257), (256, 999), (crash - 1, crash)):
                for slots in (256, 257, 384, 3276, 3277, crash, MAX_INT, 0xffffffff):
                    with self.subTest(ptr=ptr, old=old, num=num, slots=slots):
                        self.cpu.mem_write(LIST + 0x2800, struct.pack('<QII', ptr, num, 256))
                        # Only GT matters for the displaced signed CSEL.
                        gt = num > (slots if slots <= MAX_INT else slots - 2**32)
                        self.cpu.reg_write(arm.UC_ARM64_REG_NZCV, 0 if gt else 1 << 30)
                        self.execute(self.capacity40, {8: slots, 9: MAX_INT, 19: old % 2**32,
                                                       20: LIST, 21: num})
                        selected = MAX_INT if gt else slots
                        bad = not ptr and (not 0 <= old <= 256 or num != old + 1
                                           or not 257 <= selected <= 3276)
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
                expected = 256 if damaged or (not external and count == 256) else capacity
                self.assertEqual(struct.unpack('<QiI', self.cpu.mem_read(LIST + 0x800, 16)),
                                 (external, count, expected))
                self.assertEqual(struct.unpack('<III', self.cpu.mem_read(AGGREGATE, 12)),
                                 (5, 1001 if damaged else 9000, 7))
                self.assertEqual(len(self.logs), int(damaged))
                if damaged:
                    self.assertTrue(self.logs[0][0].startswith(b'render list reset'))
                    self.assertEqual(self.logs[0][1:], (3, count & 0xffffffff, capacity))

    def test_append_boundary_matrix(self):
        from itertools import product
        counts = (-2**31, -256, -1, 0, 1, 2, 254, 255, 256, 257, 258, MAX_INT)
        capacities = (0, 1, 255, 256, 257, 512, 16384, MAX_INT, 0xffffffff)
        for count, cap, ptr in product(counts, capacities, (0, ITEM)):
            with self.subTest(count=count, capacity=cap, external=ptr):
                self.cpu.mem_write(LIST + 0x800, struct.pack('<QiI', ptr, count, cap))
                self.cpu.mem_write(ITEM + 12, struct.pack('<H', 65535))
                self.cpu.mem_write(AGGREGATE, struct.pack('<III', 11, 555555, 17))
                self.execute(self.append, {3: ITEM, 9: AGGREGATE, 10: 4, 19: LIST, 21: ITEM, 24: 3})
                reset = not ptr and not 0 <= count <= 256
                self.assertEqual(self.cpu.reg_read(arm.UC_ARM64_REG_X20),
                                 0 if reset else count % 2**64)
                expected = 256 if reset or (not ptr and count == 256) else cap
                self.assertEqual(struct.unpack('<QiI', self.cpu.mem_read(LIST + 0x800, 16)),
                                 (ptr, count, expected))
                self.assertEqual(struct.unpack('<III', self.cpu.mem_read(AGGREGATE, 12)),
                                 (11, 65535 if reset else 555555, 17))
                self.assertEqual(len(self.logs), int(reset))

    def test_growth(self):
        for slots in (0, 256, 257, 384, 512, 16384, 16385, MAX_INT, 0xffffffff):
            for external in (0, ITEM):
                with self.subTest(slots=slots, external=external):
                    count = 513 if external else 257
                    self.cpu.mem_write(LIST + 0x800, struct.pack('<QII', external, count, 256))
                    # NZCV from the game's signed comparison of count and rounded slots.
                    delta = (count - slots) & 0xffffffff
                    overflow = ((count ^ slots) & (count ^ delta)) >> 31
                    flags = ((delta >> 31) << 3) | ((delta == 0) << 2) | ((count >= slots) << 1) | overflow
                    self.cpu.reg_write(arm.UC_ARM64_REG_NZCV, flags << 28)
                    self.execute(self.capacity, {8: slots, 9: MAX_INT, 19: count - 1, 20: LIST, 21: count})
                    selected = slots if count <= slots <= MAX_INT else MAX_INT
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
