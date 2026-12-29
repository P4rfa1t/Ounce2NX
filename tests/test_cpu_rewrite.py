"""Execute the production CAS and tick emitters with AArch64 Unicorn."""
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import tempfile
import unittest

try:
    import unicorn as uc
    from unicorn import arm64_const as arm
except ImportError:
    uc = None

ROOT = Path(__file__).resolve().parents[1]
SITE, STUB, COUNTER, SLOW = 0x1000, 0x2000, 0x3000, 0x4000
DATA, SP = 0x8000, 0xa000
MASK = (1 << 64) - 1

# One host invocation emits all requested stubs using the real C implementation.
EMITTER = r'''
#include "o2n/rewrite.h"
#include <stdio.h>
int main(void)
{
    unsigned insn, spin;
    while (scanf("%x %u", &insn, &spin) == 2) {
        O2nRewriteOptions opt = {.scale_ticks = true, .spin_entry = 0x4000,
                                 .spin_count = spin ? 0x3008 : 0};
        uint32_t code[64];
        size_t used;
        if (!insn) {
            if (o2n_rewrite_spin_count(0x3000, &opt, code, 64, &used) != 0x3008) {
                return 1;
            }
        } else if (o2n_rewrite_emit(insn, 0x1000, 0x2000, &opt, code, 64, &used) != 0) {
            return 1;
        }
        for (size_t i = 0; i < used; i++) {
            printf("%08x ", code[i]);
        }
        puts("");
    }
    return 0;
}
'''


def cas_insn(size, order, rs, rn, rt):
    return (0x08a07c00 | size << 30 | (order >> 1) << 22 | (order & 1) << 15 |
            rs << 16 | rn << 5 | rt)


def words(code):
    return struct.pack('<' + 'I' * len(code), *code)


@unittest.skipIf(uc is None, 'install unicorn to execute AArch64 instructions')
class CpuRewriteTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = os.environ.get('CC', 'gcc')
        if not shutil.which(cc):
            raise unittest.SkipTest('requires a host C compiler')
        cls.regs = [getattr(arm, 'UC_ARM64_REG_X' + str(i)) for i in range(31)]
        cls.aliases = [(0, 1, 2), (9, 10, 11), (30, 1, 2), (0, 1, 0), (0, 0, 2),
                       (0, 1, 1), (9, 9, 9), (31, 1, 2), (0, 1, 31),
                       (31, 31, 31), (0, 31, 2), (9, 31, 9)]
        requests = [(cas_insn(s, o, rs, rn, rt), spin)
                    for s in range(4) for o in range(4) for rs, rn, rt in cls.aliases
                    for spin in (0, 1)]
        requests += [(base | rd, 0) for base in (0xd53be020, 0xd53be040) for rd in range(31)]
        requests.append((0, 1))
        with tempfile.TemporaryDirectory(prefix='o2n-cpu-rewrite-') as folder:
            source = Path(folder) / 'emit.c'
            exe = Path(folder) / ('emit.exe' if os.name == 'nt' else 'emit')
            source.write_text(EMITTER, encoding='utf-8', newline='\n')
            subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-Iinclude',
                            str(source), 'src/runtime/rewrite.c', 'src/common/util.c',
                            '-o', str(exe)], cwd=ROOT, check=True)
            result = subprocess.run([str(exe)], input=''.join(f'{i:x} {s}\n' for i, s in requests),
                                    text=True, capture_output=True, check=True)
        cls.code = {key: [int(w, 16) for w in line.split()]
                    for key, line in zip(requests, result.stdout.splitlines(), strict=True)}

    def machine(self, code):
        m = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
        m.mem_map(SITE, 0x5000)
        m.mem_map(DATA, 0x4000)
        m.mem_write(STUB, words(code))
        m.mem_write(COUNTER, words(self.code[0, 1]))
        # The actual slow path saves/restores every register, including NZCV.
        # Model its return here and observe the invocation before it returns.
        m.mem_write(SLOW, words([0xa9410fe2, 0xa8c207e0, 0xd65f03c0]))
        m.reg_write(arm.UC_ARM64_REG_SP, SP)
        return m

    def test_cas_matrix(self):
        for size in range(4):
            mask = (1 << (8 << size)) - 1
            for order in range(4):
                for rs, rn, rt in self.aliases:
                    for spin in (0, 1):
                        insn = cas_insn(size, order, rs, rn, rt)
                        code = self.code[insn, spin]
                        cases = [(False, False, False), (True, False, False), (True, True, False)]
                        if size >= 2 and (rt == rs or rt == 31) and rs != 31 and rs != rn and rn != 31:
                            cases += [(match, changed, True) for match, changed, _ in cases]
                        for match, changed, zero in cases:
                            m = self.machine(code)
                            values = [0xfedcba9800000100 + i for i in range(31)]
                            addr = SP if rn == 31 else DATA
                            if rn != 31:
                                values[rn] = addr
                            if zero:
                                values[rs] = 0
                            expected = (0 if rs == 31 else values[rs]) & mask
                            desired = (0 if rt == 31 else values[rt]) & mask
                            cell = expected if match else expected ^ (1 << ((8 << size) - 1))
                            for reg, value in zip(self.regs, values):
                                m.reg_write(reg, value)
                            untouched = 0x87654321fedcba98 & ~mask
                            m.mem_write(addr, (untouched | cell).to_bytes(8, 'little'))
                            flags = ((size * 4 + order) << 28)
                            m.reg_write(arm.UC_ARM64_REG_NZCV, flags)
                            # Force one exclusive-store failure without changing the memory.
                            # The second attempt must still see every original operand.
                            failed = []
                            if match:
                                stores = {STUB + 4 * k: w for k, w in enumerate(code)
                                          if w & 0x3fe0fc00 in (0x08007c00, 0x0800fc00)}
                                def reject_first(machine, pc, _size, _data):
                                    if not failed:
                                        failed.append(pc)
                                        if changed:
                                            # A competing writer invalidated the reservation.
                                            new_cell = cell ^ (1 << ((8 << size) - 1))
                                            machine.mem_write(addr, (untouched | new_cell).to_bytes(8, 'little'))
                                        machine.reg_write(self.regs[(stores[pc] >> 16) & 31], 1)
                                        machine.reg_write(arm.UC_ARM64_REG_PC, pc + 4)
                                for at in stores:
                                    m.hook_add(uc.UC_HOOK_CODE, reject_first, begin=at, end=at)
                            m.emu_start(STUB, SITE + 4, count=128)
                            self.assertEqual(m.reg_read(arm.UC_ARM64_REG_PC), SITE + 4)
                            self.assertEqual(bool(failed), match)
                            if changed:
                                cell ^= 1 << ((8 << size) - 1)
                            self.assertEqual(int.from_bytes(m.mem_read(addr, 8), 'little'),
                                             untouched | (desired if match and not changed else cell))
                            if rs != 31:
                                values[rs] = cell
                            self.assertEqual([m.reg_read(reg) for reg in self.regs], values)
                            self.assertEqual(m.reg_read(arm.UC_ARM64_REG_NZCV), flags)
                            self.assertEqual(m.reg_read(arm.UC_ARM64_REG_SP), SP)

    def test_counter_backoff(self):
        code = self.code[cas_insn(3, 3, 0, 1, 2), 1]
        m = self.machine(code)
        calls = []
        m.hook_add(uc.UC_HOOK_CODE, lambda *_: calls.append(1), begin=SLOW, end=SLOW)
        m.reg_write(self.regs[1], DATA)
        m.reg_write(self.regs[2], 1)
        m.reg_write(arm.UC_ARM64_REG_NZCV, 0x90000000)
        m.mem_write(DATA, (3).to_bytes(8, 'little'))
        def attempt(expected):
            m.reg_write(self.regs[0], expected)
            m.emu_start(STUB, SITE + 4, count=128)
            self.assertEqual(m.reg_read(arm.UC_ARM64_REG_PC), SITE + 4)
            self.assertEqual(m.reg_read(arm.UC_ARM64_REG_NZCV), 0x90000000)
        for _ in range(256):
            attempt(0)
        self.assertEqual(calls, [])
        attempt(0)
        self.assertEqual(len(calls), 1)
        attempt(3)  # Successful CAS clears the previous failure count.
        for _ in range(255):
            attempt(0)
        self.assertEqual(len(calls), 1)
        m.mem_write(DATA, (5).to_bytes(8, 'little'))
        for _ in range(256):
            attempt(0)
        self.assertEqual(len(calls), 1)
        attempt(0)
        self.assertEqual(len(calls), 2)

    def test_real_spin_entry(self):
        clang, linker, objcopy = (shutil.which(name) for name in ('clang', 'ld.lld', 'llvm-objcopy'))
        if not all((clang, linker, objcopy)):
            self.skipTest('requires AArch64 assembler and linker')
        with tempfile.TemporaryDirectory(prefix='o2n-spin-entry-') as folder:
            obj, elf, raw = (Path(folder) / name for name in ('spin.o', 'spin.elf', 'spin.bin'))
            subprocess.run([clang, '--target=aarch64-none-elf', '-march=armv8-a', '-c',
                            'src/runtime/spin_asm.s', '-o', str(obj)], cwd=ROOT, check=True)
            subprocess.run([linker, '--image-base=0', '-Ttext=0x4000', '--defsym=o2n_spin_wait=0x5000',
                            '-e', 'o2n_spin_entry', str(obj), '-o', str(elf)], check=True)
            subprocess.run([objcopy, '-O', 'binary', '--only-section=.text', str(elf), str(raw)], check=True)
            binary = raw.read_bytes()
        code = self.code[cas_insn(3, 3, 0, 1, 2), 1]
        m = self.machine(code)
        m.mem_write(SLOW, binary)
        m.mem_write(0x5000, words([0xd65f03c0]))  # mock only the C callback
        values = [0x9876543210000000 + i for i in range(31)]
        values[0:3] = [0, DATA, 1]
        for reg, value in zip(self.regs, values):
            m.reg_write(reg, value)
        saved_q = [(i + 1) * 0x123456789abcdef for i in range(32)]
        qregs = [getattr(arm, 'UC_ARM64_REG_Q' + str(i)) for i in range(32)]
        for reg, value in zip(qregs, saved_q):
            m.reg_write(reg, value)
        m.reg_write(arm.UC_ARM64_REG_NZCV, 0xb0000000)
        m.mem_write(DATA, (3).to_bytes(8, 'little'))
        # Seed the counter immediately before its 256th repeated failure.
        m.mem_write(SP - 16 - 96, struct.pack('<QQQQ', DATA, 3, 255, 0))
        frames = []
        def callback(machine, _pc, _size, _data):
            frame = machine.reg_read(self.regs[0])
            frames.append(frame)
            self.assertEqual(struct.unpack('<Q', machine.mem_read(frame + 0x138, 8))[0], 0xb0000000)
            # Simulate the C/SVC path clobbering all its caller-saved registers.
            for reg in self.regs[:19]:
                machine.reg_write(reg, 0x1234)
            for idx in list(range(8)) + list(range(16, 32)):
                machine.reg_write(qregs[idx], 0)
            machine.reg_write(arm.UC_ARM64_REG_NZCV, 0)
        m.hook_add(uc.UC_HOOK_CODE, callback, begin=0x5000, end=0x5000)
        m.emu_start(STUB, SITE + 4, count=256)
        self.assertEqual(len(frames), 1)
        self.assertEqual(m.reg_read(arm.UC_ARM64_REG_PC), SITE + 4)
        values[0] = 3
        self.assertEqual([m.reg_read(reg) for reg in self.regs], values)
        self.assertEqual([m.reg_read(reg) for reg in qregs], saved_q)
        self.assertEqual(m.reg_read(arm.UC_ARM64_REG_NZCV), 0xb0000000)
        self.assertEqual(m.reg_read(arm.UC_ARM64_REG_SP), SP)

    def test_tick_exact(self):
        rng = random.Random(625)
        boundary = ((1 << 64) * 384 + 624) // 625
        samples = [t for base in (0, 384, 1 << 54, 1 << 63, boundary - 384, MASK - 767)
                   for t in range(base, base + 768)]
        samples += [rng.getrandbits(64) for _ in range(1024)]
        for base in (0xd53be020, 0xd53be040):
            for rd in range(31):
                code = self.code[base | rd, 0].copy()
                code[0] = 0xd503201f  # Inject the MRS value in its destination.
                m = self.machine(code)
                for t in samples if rd in (0, 9, 10, 30) else samples[::127]:
                    values = [(i + 1) * 0x123456789abcd for i in range(31)]
                    values[rd] = t
                    for reg, value in zip(self.regs, values):
                        m.reg_write(reg, value)
                    m.reg_write(arm.UC_ARM64_REG_NZCV, 0xa0000000)
                    m.emu_start(STUB, SITE + 4, count=32)
                    self.assertEqual(m.reg_read(arm.UC_ARM64_REG_PC), SITE + 4)
                    values[rd] = (t * 625 // 384) & MASK
                    self.assertEqual([m.reg_read(reg) for reg in self.regs], values)
                    self.assertEqual(m.reg_read(arm.UC_ARM64_REG_SP), SP)
                    self.assertEqual(m.reg_read(arm.UC_ARM64_REG_NZCV), 0xa0000000)


if __name__ == '__main__':
    unittest.main()
