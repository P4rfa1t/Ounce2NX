"""Checks the timing of compiled shaders (DKSH modules): no path through the
code reads a register before its result is there, or writes one that an
earlier instruction still has to read.

Maxwell does not check this itself. Each instruction's control bits say how
many cycles the warp stalls after it, which of six barriers it sets, and which
barriers it waits for first. An instruction with a fixed time needs enough
stall cycles before the first use of its result. One without (texture reads,
loads, conversions, special functions) must set a barrier for its result, and
one for the registers it reads late, and whoever comes next must wait for it.
A mistake there is a wrong picture that comes and goes on the console.

The checker reads the machine code alone, with the encodings of the vendored
Ryujinx decoder, and follows every path, with the stack of SSY, PBK, PCNT and
PRET. Where paths meet it keeps the worst of both.

usage: python3 -I tools/shaders/o2n_timing.py [-j jobs] <file.dksh | folder> [...]
Exit status 1 when a module has a hazard or could not be checked."""
import collections
import concurrent.futures
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TABLE = os.path.join(ROOT, "third_party", "ryujinx-shader", "src",
                     "Ryujinx.Graphics.Shader", "Decoders", "InstTable.cs")

# Registers as numbers: r0 to r254, then p0 to p6, then the carry flag.
ZERO_REG, PRED, FLAGS = 255, 255, 262
ALWAYS = 7  # p7: true

# Instructions without a fixed time, by the start of their names.
VARIABLE = (
    "Tex", "Tld", "Txd", "Txq", "Tmml", "Ld", "St", "Ald", "Ast", "Al2p", "Isberd", "Atom",
    "Red", "Su", "Ipa", "Shfl", "Out", "Pixld", "Mufu", "F2f", "F2i", "I2f", "I2i", "Flo",
    "Popc", "S2r", "Imul", "Imad", "Dadd", "Dmul", "Dfma", "Dmnmx", "Dset", "B2r", "Cctl",
    "Rtt", "Getcrsptr")
# Those that read their registers 4 and 2 cycles later than the others, and
# the arithmetic whose results may come that much closer before them (uam's
# readDelay and isPlainResult).
LATE_BY_4 = {"Mufu", "F2f", "F2i", "I2f", "I2i", "Flo", "Popc", "Ldg", "Stg", "Ldl", "Texs",
             "Red"}
LATE_BY_2 = {"Ldc", "Lds", "Sts", "Stl", "Shfl", "Atoms"}
PLAIN = {"Fadd", "Fadd32i", "Fmul", "Fmul32i", "Ffma", "Ffma32i", "Iadd", "Iadd32i", "Iadd3",
         "Iscadd", "Iscadd32i", "Lea", "LeaHi", "Mov", "Mov32i", "Sel", "Lop", "Lop32i", "Lop3",
         "Shl", "Shr", "Shf", "Xmad", "Fmnmx", "Imnmx", "Bfe", "Bfi", "Rro", "Vote", "Prmt",
         "Icmp"}
RESULT, PRED_RESULT = 6, 13  # cycles until a register, a predicate can be read
BARRIER_ACTIVE = 2           # cycles until a barrier just set can be waited for

# What puts an address on the stack, and what takes it off and goes there.
PUSH = {"Ssy": "Sync", "Pbk": "Brk", "Pcnt": "Cont", "Pret": "Ret"}
JUMPS = {"Bra", "Exit"} | set(PUSH.values())
# Calls and computed jumps: uam makes none.
UNKNOWN = {"Cal", "Jcal", "Brx", "Jmx", "Jmp", "Pexit", "Longjmp", "Plongjmp", "Ide", "Bpt"}
LOAD_WORDS = (1, 1, 1, 1, 1, 2, 4, 4)
# Registers of the two source operands of the short texture instructions.
TEXS_WORDS = {0: (1, 0), 1: (1, 1), 2: (1, 1), 3: (2, 1), 4: (2, 1), 5: (2, 2), 6: (2, 1),
              7: (2, 1), 8: (2, 1), 9: (2, 2), 10: (2, 1), 11: (2, 1), 12: (2, 1), 13: (2, 2)}
TLDS_WORDS = {0: (1, 0), 1: (1, 1), 2: (1, 1), 4: (2, 1), 5: (2, 1), 6: (2, 1), 7: (2, 1),
              8: (1, 2), 12: (2, 2)}
MASKS_ONE = (1, 2, 4, 8, 3, 9, 10, 12)  # components, with one result register pair
MASKS_TWO = (7, 11, 13, 14, 15, 0, 0, 0)
IMAGE_WORDS = {0: 1, 2: 1, 4: 2, 6: 2, 8: 3, 10: 3}  # coordinates and layer, by the target
ATOM_WORDS = (1, 1, 2, 1, 4, 2, 1, 1)


class Decoder:
    """Which registers a machine word reads and writes."""

    def __init__(self, path=TABLE):
        self.table, self.by_top = [], {}
        with open(path) as f:
            for m in re.finditer(r'Add\("([01x]{64})",\s*InstName\.(\w+),\s*InstEmit\.\w+'
                                 r'(.*?)\);', f.read()):
                bits = m[1]
                mask = int("".join("0" if c == "x" else "1" for c in bits), 2)
                self.table.append((mask, int(bits.replace("x", "0"), 2), m[2],
                                   frozenset(re.findall(r"InstProps\.(\w+)", m[3]))))
        if not self.table:
            raise ValueError("no encodings in " + path)
        self.table.sort(key=lambda e: -bin(e[0]).count("1"))

    def find(self, w):
        top = w >> 48
        near = self.by_top.get(top)
        if near is None:
            near = self.by_top[top] = [e for e in self.table
                                       if (e[0] >> 48) & top == e[1] >> 48]
        for mask, value, name, props in near:
            if w & mask == value:
                return name, props
        return None, frozenset()

    def registers(self, w):
        """(name, registers read, registers written)."""
        name, props = self.find(w)
        if name is None and w >> 53 in (0xEA60 >> 5, 0xEAC0 >> 5):  # not in the table
            name = "Suatom" if w >> 53 == 0xEA60 >> 5 else "SuatomCas"
        reads, writes = [], []
        if name is None:
            return None, reads, writes

        def reg(out, at, n=1):
            r = w >> at & 255
            if r != ZERO_REG:
                out.extend(range(r, min(r + n, ZERO_REG)))

        def pred(out, at):
            if w >> at & 7 != ALWAYS:
                out.append(PRED + (w >> at & 7))

        if name in PUSH:
            return name, reads, writes  # no predicate there: part of the address
        pred(reads, 16)
        if name in JUMPS or name in UNKNOWN or name in ("Nop", "Kil", "Bar", "Membar", "Depbar"):
            if name in JUMPS | {"Kil"} and w & 31 != 15:
                reads.append(FLAGS)
            return name, reads, writes
        if name in ("Ldg", "Stg", "Ldc", "Ldl", "Stl", "Lds", "Sts"):
            wide = 2 if name in ("Ldg", "Stg") and w >> 45 & 1 else 1
            reg(reads if name[0] == "S" else writes, 0, LOAD_WORDS[w >> 48 & 7])
            reg(reads, 8, wide)
        elif name in ("Ld", "St"):
            reg(reads if name == "St" else writes, 0, LOAD_WORDS[w >> 53 & 7])
            reg(reads, 8, 2 if w >> 52 & 1 else 1)
        elif name in ("Ald", "Ast"):
            reg(reads if name == "Ast" else writes, 0, (w >> 47 & 3) + 1)
            reg(reads, 8)
            reg(reads, 39)
        elif name == "Red":
            reg(reads, 0, ATOM_WORDS[w >> 20 & 7])
            reg(reads, 8, 2 if w >> 48 & 1 else 1)
        elif name in ("Atom", "AtomCas", "Atoms", "AtomsCas"):
            # A compare-and-swap reads the value to compare and the new one.
            n = {"Atom": ATOM_WORDS[w >> 49 & 7], "AtomCas": 1 + (w >> 49 & 1),
                 "Atoms": 1 + (w >> 29 & 1), "AtomsCas": 1 + (w >> 52 & 1)}[name]
            reg(writes, 0, n)
            reg(reads, 8, 2 if name in ("Atom", "AtomCas") and w >> 48 & 1 else 1)
            reg(reads, 20, 2 * n if name.endswith("Cas") else n)
        elif name in ("Cctl", "Cctll"):
            reg(reads, 8, 2 if name == "Cctl" and w >> 52 & 1 else 1)
        elif name == "Mov":
            reg(writes, 0)
            if w >> 56 == 0x5C:
                reg(reads, 20)
        elif name in ("Texs", "Tlds", "Tld4s"):
            self.short_texture(name, w, reg, reads, writes)
        elif name.rstrip("B") in ("Tex", "Tld", "Tld4", "Txd", "Txq", "Tmml"):
            self.texture(name, w, reg, reads, writes)
        elif name.startswith("Su"):
            self.image(name, w, reg, reads, writes)
        elif name == "Shfl":
            reg(writes, 0)
            pred(writes, 48)
            reg(reads, 8)
            if not w >> 28 & 1:
                reg(reads, 20)
            if not w >> 29 & 1:
                reg(reads, 39)
        else:
            self.plain(name, props, w, reg, pred, reads, writes)
        return name, reads, writes

    @staticmethod
    def short_texture(name, w, reg, reads, writes):
        if name == "Tld4s":
            more = (w >> 50 & 1) + (w >> 51 & 1)
            a, b = (2, 2) if more == 2 else (1 + more, 1)
        else:
            a, b = (TEXS_WORDS if name == "Texs" else TLDS_WORDS).get(w >> 53 & 15, (2, 2))
        reg(reads, 8, a)
        reg(reads, 20, b)
        one = w >> 28 & 255 == ZERO_REG
        n = 4 if name == "Tld4s" else \
            bin((MASKS_ONE if one else MASKS_TWO)[w >> 50 & 7]).count("1")
        reg(writes, 0, min(2, n))
        reg(writes, 28, max(0, n - 2))

    @staticmethod
    def texture(name, w, reg, reads, writes):
        handle, name = name.endswith("B"), name.rstrip("B")
        reg(writes, 0, bin(w >> 31 & 15).count("1"))
        if name == "Txq":  # the level
            reg(reads, 8, 1 + handle)
            return
        dims, layer = (1, 2, 3, 3)[w >> 29 & 3], w >> 28 & 1
        if name == "Txd":  # the offsets share a register with the layer
            reg(reads, 8, handle + dims + (layer | w >> 35 & 1))
            reg(reads, 20, 2 * dims)
            return
        # Ra: the layer and the coordinates. Rb: the handle, then the sample or
        # the level (or its bias), the depth to compare with and the offsets.
        reg(reads, 8, dims + layer)
        more = handle
        if name in ("Tex", "Tld4"):
            more += (w >> 50 & 1) + (w >> (36 if handle else 54) & 1)
        if name == "Tex":
            more += (w >> (37 if handle else 55) & 3) >= 2
        elif name == "Tld4":  # four offsets
            more += 2 * (w >> (37 if handle else 55) & 1)
        elif name == "Tld":
            more += (w >> 50 & 1) + (w >> 55 & 1) + (w >> 35 & 1)
        reg(reads, 20, more)

    @staticmethod
    def image(name, w, reg, reads, writes):
        reg(reads, 8, IMAGE_WORDS.get(w >> 32 & 15, 3))
        if not w >> 51 & 1:  # the handle is a register
            reg(reads, 39)
        size = w >> 20 & 15
        if name.startswith("Suatom"):
            reg(writes, 0)
            reg(reads, 20, 2 if "Cas" in name else 1)
        elif name.startswith("Sured"):
            reg(reads, 0)
        else:  # .P has a mask of components, .D a size
            n = LOAD_WORDS[size & 7] if "D" in name else bin(size).count("1")
            reg(reads if name.startswith("Sust") else writes, 0, n)

    @staticmethod
    def plain(name, props, w, reg, pred, reads, writes):
        # Registers of a source and of the result: two for 64 bits.
        source = result = 2 if name[0] == "D" else 1
        if name.startswith("Dset"):
            result = 1
        elif name == "Al2p":
            result = (w >> 47 & 3) + 1
        elif name[:3] in ("F2f", "F2i", "I2f", "I2i"):
            source, result = 1 + (w >> 10 & 3 == 3), 1 + (w >> 8 & 3 == 3)
        for field, at in (("Ra", 8), ("Rb", 20), ("Rb2", 0), ("Rc", 39)):
            if field in props:
                reg(reads, at, source)
        if "Rd" in props:
            reg(writes, 0, result)
        if "Rd2" in props:
            reg(writes, 28)
        for field, at in (("Pd", 3), ("LPd", 48), ("SPd", 30), ("TPd", 51), ("VPd", 45),
                          ("Pdn", 0)):
            if field in props:
                pred(writes, at)
        if "Ps" in props:
            pred(reads, 39)
        if name in ("Psetp", "Pset"):
            pred(reads, 12)
            pred(reads, 29)
        if name in ("Iadd", "Iadd3", "Iadd32i", "Iscadd"):
            wide = name == "Iadd32i"
            if w >> (52 if wide else 47) & 1:
                writes.append(FLAGS)
            if (name == "Iadd" and w >> 43 & 1) or (wide and w >> 53 & 1):
                reads.append(FLAGS)


class Insn:
    """One instruction with its control bits."""

    def __init__(self, decoder, pc, word, control):
        self.pc, self.word = pc, word
        self.stall = control & 15
        self.result = control >> 5 & 7    # the barrier for its result, 7: none
        self.operands = control >> 8 & 7  # the one for the registers it reads
        self.waits = control >> 11 & 63
        self.name, self.reads, self.writes = decoder.registers(word)
        name = self.name or ""
        self.variable = name.startswith(VARIABLE)
        self.late = 2 if name in LATE_BY_4 else 1 if name in LATE_BY_2 else 0
        # The predicate it runs under, and the bit that negates it.
        self.guard = ALWAYS if name in PUSH else word >> 16 & 15
        if name == "Depbar":
            self.waits |= word & 63
            if word >> 26 & 7 < 6:
                self.waits |= 1 << (word >> 26 & 7)

    def target(self):
        off = self.word >> 20 & 0xFFFFFF
        t = self.pc + 8 + off - ((off >> 23) << 24)
        return t + 8 if t % 32 == 0 else t  # every fourth word is control bits

    def conditional(self):
        return self.guard & 7 != ALWAYS or (self.name in JUMPS and self.word & 31 != 15)


def load(decoder, path):
    """(instructions, registers a pixel shader's results leave in) of a DKSH
    file: header, control section, program header, code."""
    with open(path, "rb") as f:
        data = f.read()
    magic, _, control, code_size, programs = struct.unpack_from("<4sIIII", data, 0)
    if magic != b"DKSH":
        raise ValueError("not a DKSH file")
    kind, entry, _, constants, constants_size = struct.unpack_from("<5I", data, programs)
    if constants_size:  # they come after the code
        code_size = min(code_size, constants)
    outputs = 0
    if kind != 5:  # all but compute have a shader program header
        if kind == 1:
            colours, depth = struct.unpack_from("<II", data, control + entry + 0x48)
            outputs = bin(colours).count("1") + (2 if depth & 3 else 0)
        entry += 0x50
    code = data[control + entry:control + code_size]
    insns = []
    for at in range(0, len(code) - 31, 32):
        control_word, *words = struct.unpack_from("<4Q", code, at)
        for n, w in enumerate(words):
            insns.append(Insn(decoder, entry + at + 8 + 8 * n, w,
                              control_word >> 21 * n & 0x1FFFFF))
    return insns, outputs


# The accesses to a register that are still to come, as one number: a bit for
# each barrier (6: one nobody can wait for) and each predicate an instruction
# can run under (p0 to p7, then the same negated).
NO_BARRIER = 6
EVERY = sum(1 << 16 * b for b in range(NO_BARRIER + 1))  # one predicate, any barrier
WAITED = [sum(0xFFFF << 16 * b for b in range(6) if waits >> b & 1) for waits in range(64)]


class State:
    """What is under way at one point of the code. Times count from there."""

    def __init__(self, other=None, now=0):
        self.active = [0] * 6  # when each barrier last set can be waited for
        self.fixed = {}        # register: when it can be read (0, 2, 4 cycles late)
        self.guards = {}       # the predicate that write runs under; ALWAYS: several
        self.pending = {}      # register: the results to come
        self.unread = {}       # register: the reads to come
        if other:
            self.active = [max(0, t - now) for t in other.active]
            self.fixed = {r: tuple(max(0, x - now) for x in t)
                          for r, t in other.fixed.items() if max(t) > now}
            self.guards = {r: other.guards[r] for r in self.fixed}
            self.pending, self.unread = dict(other.pending), dict(other.unread)

    def where(self, guard):
        """This state where the predicate `guard` holds: what ran under its
        opposite did not run."""
        s, never = State(self), EVERY << (guard ^ 8)
        for r in [r for r, g in s.guards.items() if g == guard ^ 8]:
            del s.fixed[r], s.guards[r]
        for accesses in (s.pending, s.unread):
            for r, m in list(accesses.items()):
                accesses[r] = m & ~never
                if not accesses[r]:
                    del accesses[r]
        return s

    def join(self, other):
        """The worst of both; True if this one changed."""
        changed = False
        for r, t in other.fixed.items():
            old = self.fixed.get(r, (0, 0, 0))
            new, guard = tuple(map(max, old, t)), self.guards.setdefault(r, other.guards[r])
            if new != old or guard not in (other.guards[r], ALWAYS):
                self.fixed[r] = new
                if guard != other.guards[r]:
                    self.guards[r] = ALWAYS
                changed = True
        for mine, theirs in ((self.pending, other.pending), (self.unread, other.unread)):
            for r, accesses in theirs.items():
                old = mine.get(r, 0)
                if old | accesses != old:
                    mine[r] = old | accesses
                    changed = True
        for b in range(6):
            if other.active[b] > self.active[b]:
                self.active[b] = other.active[b]
                changed = True
        return changed


MAX_STEPS = 60000


class Check:
    """The hazards of one program: {address: text}."""

    def __init__(self, insns, outputs=0):
        self.insns, self.outputs, self.hazards = insns, outputs, {}
        self.at = {i.pc: n for n, i in enumerate(insns)}
        self.leaders = {0}
        for n, i in enumerate(insns):
            if (i.name == "Bra" or i.name in PUSH) and i.target() in self.at:
                self.leaders.add(self.at[i.target()])
            if i.name in JUMPS:
                self.leaders.add(n + 1)
        self.states = {(0, ()): State()}
        self.todo = [(0, ())]
        steps = 0
        while self.todo:
            steps += 1
            if steps > MAX_STEPS:
                raise ValueError("the check does not come to an end")
            self.block(*self.todo.pop())

    def goto(self, n, stack, state, now):
        new, key = State(state, now), (n, stack)
        old = self.states.get(key)
        if old is None:
            self.states[key] = new
        elif not old.join(new):
            return
        self.todo.append(key)

    def say(self, i, text):
        self.hazards.setdefault(i.pc, "%s at %#x %s" % (i.name, i.pc, text))

    def block(self, n, stack):
        s, now = State(self.states[n, stack]), 0
        while n < len(self.insns):
            i = self.insns[n]
            if i.name is None or i.name in UNKNOWN:
                raise ValueError("%s at %#x is not supported" %
                                 (i.name or "%016x" % i.word, i.pc))
            self.step(i, s, now)
            now += i.stall
            gone = s  # what a jump takes with it
            if i.name in JUMPS and i.guard & 7 != ALWAYS:
                gone, stays = s.where(i.guard), i.word & 31 == 15  # no flags asked for
                s = s.where(i.guard ^ 8) if stays else s
            if i.name in PUSH:
                stack += ((PUSH[i.name], i.target()),)
            elif i.name == "Bra":
                if self.at.get(i.target(), n) != n:  # not the endless loop at the end
                    self.goto(self.at[i.target()], stack, gone, now)
            elif i.name in PUSH.values():
                left = len(stack) - 1
                while left >= 0 and stack[left][0] != i.name:
                    left -= 1
                if left < 0:
                    self.say(i, "has no address on the stack")
                else:
                    self.goto(self.at[stack[left][1]], stack[:left], gone, now)
            if i.name in JUMPS and not i.conditional():
                return
            n += 1
            if n in self.leaders:
                self.goto(n, stack, s, now)
                return

    def step(self, i, s, now):
        # What runs only where this instruction does not needs no wait.
        other = i.guard ^ 8 if i.guard & 7 != ALWAYS else None
        apart = 0 if other is None else EVERY << other
        if i.waits:
            for b in range(6):
                if i.waits >> b & 1 and s.active[b] > now:
                    self.say(i, "waits for barrier %d before that is set" % b)
            for accesses in (s.pending, s.unread):
                for r in [r for r, m in accesses.items() if m & WAITED[i.waits]]:
                    accesses[r] &= ~WAITED[i.waits]
                    if not accesses[r]:
                        del accesses[r]
        for r in i.reads:
            if s.pending.get(r, 0) & ~apart:
                self.say(i, "reads %s before its result" % self.name(r))
            ready = s.fixed.get(r, (0, 0, 0))[i.late if r < ZERO_REG else 0]
            if ready > now and s.guards[r] != other:
                self.say(i, "reads %s %d cycles early" % (self.name(r), ready - now))
        for r in i.writes:
            if s.pending.get(r, 0) & ~apart:
                self.say(i, "writes %s over a result to come" % self.name(r))
            if s.unread.get(r, 0) & ~apart:
                self.say(i, "writes %s before it was read" % self.name(r))
        if i.name == "Exit":
            for r in range(self.outputs):
                if r in s.pending:
                    self.say(i, "comes before the result in r%d" % r)
        self.reads(i, s, now)
        self.results(i, s, now)

    @staticmethod
    def name(r):
        return "the carry flag" if r == FLAGS else "p%d" % (r - PRED) if r >= PRED else "r%d" % r

    @staticmethod
    def reads(i, s, now):
        for b in (i.result, i.operands):
            if b < 6:
                s.active[b] = now + BARRIER_ACTIVE
        if not i.variable and i.result == 7 and i.operands == 7:
            return
        # A result's barrier covers the registers read for it as well.
        b = i.operands if i.operands < 6 else i.result if i.result < 6 else NO_BARRIER
        for r in i.reads:
            if r < ZERO_REG and r not in i.writes:
                s.unread[r] = s.unread.get(r, 0) | 1 << 16 * b + i.guard

    @staticmethod
    def results(i, s, now):
        for r in i.writes:
            old, pending = s.fixed.pop(r, None), s.pending.pop(r, 0)
            guard = s.guards.pop(r, None)
            if old and max(old) <= now:
                old = None
            if i.guard == ALWAYS:
                old, pending = None, 0
                s.unread.pop(r, None)
            # Otherwise an older write may still be the last one.
            if i.variable or i.result < 6:
                b = i.result if i.result < 6 else NO_BARRIER
                s.pending[r] = pending | 1 << 16 * b + i.guard
                if old:
                    s.fixed[r], s.guards[r] = old, guard
                continue
            if r < ZERO_REG and i.name in PLAIN:
                ready = (now + RESULT, now + RESULT - 2, now + RESULT - 4)
            else:
                ready = (now + (PRED_RESULT if PRED <= r < FLAGS else RESULT),) * 3
            s.fixed[r] = tuple(map(max, old, ready)) if old else ready
            s.guards[r] = ALWAYS if old and guard != i.guard else i.guard
            if pending:
                s.pending[r] = pending
        for r in i.writes:
            if PRED <= r < FLAGS:  # what ran under it ran under another value
                p = r - PRED
                for q, g in s.guards.items():
                    if g & 7 == p:
                        s.guards[q] = ALWAYS
                both = EVERY << p | EVERY << p + 8
                for accesses in (s.pending, s.unread):
                    for q, m in accesses.items():
                        if m & both:
                            under = (m >> p | m >> p + 8) & EVERY
                            accesses[q] = m & ~both | under << ALWAYS


def check_file(path, decoder=None):
    """(instructions, hazards {address: text}, None) or (0, {}, why not)."""
    try:
        insns, outputs = load(decoder or shared_decoder(), path)
        return len(insns), Check(insns, outputs).hazards, None
    except (OSError, ValueError, KeyError, struct.error) as e:
        return 0, {}, str(e)


_decoder = None


def shared_decoder():
    global _decoder
    if _decoder is None:
        _decoder = Decoder()
    return _decoder


def main(argv):
    jobs, paths = max(1, (os.cpu_count() or 1) - 2), []
    it = iter(argv)
    for a in it:
        if a == "-j":
            jobs = int(next(it, "0") or 0)
        elif os.path.isdir(a):
            paths += sorted(os.path.join(a, f) for f in os.listdir(a) if f.endswith(".dksh"))
        else:
            paths.append(a)
    if not paths or jobs < 1:
        sys.exit(__doc__)
    count, bad = collections.Counter(), []
    with concurrent.futures.ProcessPoolExecutor(jobs) as pool:
        for path, (n, hazards, failed) in zip(paths, pool.map(check_file, paths, chunksize=8)):
            count["instructions"] += n
            if failed or hazards:
                bad.append("%s: %s" % (path, failed or "; ".join(
                    hazards[pc] for pc in sorted(hazards)[:3])))
    for line in bad[:20]:
        print(line)
    print("o2n_timing: %d modules, %d instructions, %d with a hazard or not checked" %
          (len(paths), count["instructions"], len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
