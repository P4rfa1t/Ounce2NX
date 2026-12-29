"""Less work for a blend of three texture directions: a translated pixel shader
that reads its textures from three sides of a surface and adds them up by
weights leaves out the sides that count for nothing.

usage: o2n_weights.py [--least <n>] [--uam <o2n-uam> [-j N]] <out dir> <key.glsl[.gz]> [...]

Ground and rock textures are laid on a surface along the three axes, and each
axis weighs as much as the surface faces it:

    p1, p2, p3 = |normal's x, y, z| ^ sharpness
    inv = 1.0 / (p1 + (p2 + p3)),   w1 = p1 * inv, ...
    colour = fma(w3, read3.x, fma(w2, read2.x, w1 * read1.x))

With a sharp blend one of them is nearly all of the sum on most pixels, but
the shader reads all three sides, of each texture and each material. The
changed shader works the three weights out first. A side whose share is not
above 1/n (--least, the profile's shader_skip_weight) on any pixel the GPU
shades together counts as 0, and everything that only goes into the sum by
its weight is skipped: the reads and the arithmetic on them. The others are
added up in the shader's own order, so with all three in use the result is
the same to the last bit. The question goes to all the pixels shaded
together, so the four pixels of a quad agree and the reads keep their detail
level.

One more thing it drops: a second read of a texture at a written level
(textureLod) that differs from an earlier one in the layer alone takes that
one's result where the layers are the same. That changes nothing.

How it knows what a side's weight covers: the shader's main is read as a list
of settings under conditions. For each side the list is walked backwards from
what the shader hands over, in the world where that weight is 0: what nothing
asks for there goes with the side. Conditions that are set once and asked
several times are walked for both answers, because the translator's code
carries leftovers from one block to the next that only another answer could
use. The changed order keeps every setting before its use and after the use
of the value before it.

o2n_shbuild.py does both for the pixel shaders of a profile with a
shader_skip_weight line.

Refused (the shader stays as it is): no such blend at the top of main, the
parts of a weight or their inverse used for something else, a return in the
middle, and code of another form than the translator writes. A weight that is
used for something else too is 0 there as well where its side is skipped.
"""
import argparse
import collections
import gzip
import itertools
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LEAST = 4096
PREFIX = "o2n_w_"  # the names the change adds start with this
MAX_PATHS = 6      # conditions walked for both answers, at most

MAIN = "\nvoid main()\n{\n"
DECL = re.compile(r"^    (?:precise )?(\w+) (temp_\d+);$")
SET = re.compile(r"(temp_\d+)(\.[xyzw]+)? = (.*);$")
OUT = re.compile(r"(?:out_attr\d+(?:\.[xyzw]+)?|gl_FragDepth|gl_SampleMask\[0\]) = (.*);$")
INVERSE = re.compile(r"1\.0 / \((temp_\d+) \+ \((temp_\d+) \+ (temp_\d+)\)\)$")
QUICK = re.compile(r"^    temp_\d+ = 1\.0 / \(temp_\d+ \+ \(temp_\d+ \+ temp_\d+\)\);$", re.M)
TOKEN = re.compile(r"\s*(0[xX][0-9A-Fa-f]+u?|\d+\.?\d*(?:[eE][-+]?\d+)?[uf]?|[A-Za-z_]\w*|"
                   r"<<|>>|<=|>=|==|!=|&&|\|\||\^\^|[-+*/%<>=!~&|^?:(),.\[\]])")
# What a statement does besides its result: it can neither be skipped nor moved.
ACTS = re.compile(r"\b(?:atomic\w+|image(?:Atomic\w+|Store)) *\(|\([^()]*\b(?:in)?out\b[^()]*\)")
TEMP = re.compile(r"\b(?:temp_\d+|o2n_w_\w+)\b")


class Refused(ValueError):
    """The shader stays as it is; the message says why."""


# ---- expressions ------------------------------------------------------------
#
# A node: (kind, children, start, end, word) with its place in the text.

LEVELS = [("||",), ("^^",), ("&&",), ("|",), ("^",), ("&",), ("==", "!="), ("<", ">", "<=", ">="),
          ("<<", ">>"), ("+", "-"), ("*", "/", "%")]


class Reader:
    def __init__(self, text):
        self.toks, at = [], 0
        end = len(text.rstrip())
        while at < end:
            m = TOKEN.match(text, at)
            if not m:
                raise Refused("a sign the translator does not write")
            self.toks.append((m[1], m.start(1), m.end(1)))
            at = m.end()
        self.i = 0

    def peek(self):
        return self.toks[self.i][0] if self.i < len(self.toks) else None

    def take(self, want=None):
        if self.i >= len(self.toks) or (want and self.toks[self.i][0] != want):
            raise Refused("an expression of another form")
        self.i += 1
        return self.toks[self.i - 1]

    def expression(self):
        a = self.level(0)
        if self.peek() != "?":
            return a
        self.take()
        b = self.expression()
        self.take(":")
        c = self.expression()
        return ("?", (a, b, c), a[2], c[3], None)

    def level(self, n):
        if n == len(LEVELS):
            return self.unary()
        a = self.level(n + 1)
        while self.peek() in LEVELS[n]:
            op = self.take()[0]
            b = self.level(n + 1)
            a = (op, (a, b), a[2], b[3], None)
        return a

    def unary(self):
        if self.peek() in ("-", "+", "!", "~"):
            op, s, _ = self.take()
            a = self.unary()
            return ("u" + op, (a,), s, a[3], None)
        return self.postfix()

    def postfix(self):
        t, s, e = self.take()
        if t == "(":
            a = self.expression()
            e = self.take(")")[2]
            a = ("()", (a,), s, e, None)
        elif t[0].isdigit():
            a = ("num", (), s, e, t)
        elif t[0].isalpha() or t[0] == "_":
            a = ("name", (), s, e, t)
            if self.peek() == "(":
                self.take()
                args = []
                while self.peek() != ")":
                    args.append(self.expression())
                    if self.peek() != ")":
                        self.take(",")
                a = ("call", tuple(args), s, self.take(")")[2], t)
        else:
            raise Refused("an expression of another form")
        while self.peek() in (".", "["):
            if self.take()[0] == ".":
                f, _, e = self.take()
                a = (".", (a,), a[2], e, f)
            else:
                b = self.expression()
                a = ("[]", (a, b), a[2], self.take("]")[2], None)
        return a


def parse(text):
    r = Reader(text)
    e = r.expression()
    if r.peek() is not None:
        raise Refused("an expression of another form")
    return e


def reads(text):
    return frozenset(TEMP.findall(text))


# ---- statements ---------------------------------------------------------------

class Set:
    """temp = expression. update: the number of the side it adds to a sum."""

    def __init__(self, var, part, text, update=None):
        self.var, self.part, self.text, self.update = var, part, text, update
        self.reads = reads(text)
        if part or update is not None:
            self.reads |= {var}
        self.phase = None

    def lines(self, pad):
        return ["%s%s%s = %s;" % (pad, self.var, self.part or "", self.text)]


class Do:
    """Anything the shader does for others to see: an output, a discard, the
    return at the end; or a loop, kept as it is."""

    def __init__(self, raw, writes=(), quiet=False):
        self.raw = raw
        self.reads = reads("\n".join(raw))
        self.writes = frozenset(writes)
        self.quiet = quiet  # a loop: only needed when something it sets is
        self.phase = None

    def lines(self, pad):
        return list(self.raw)


class If:
    def __init__(self, cond, then, other):
        self.cond, self.then, self.other = cond, then, other
        self.reads = reads(cond)
        m = re.fullmatch(r"(!\(!|!)?(temp_\d+)\)?", cond)
        self.test = (m[2], m[1] != "!") if m else None


def block(lines, at, pad):
    """(statements, line after) of the lines from at on that stand at pad."""
    out = []
    while at < len(lines):
        ln = lines[at]
        if not ln.startswith(pad) or ln[len(pad):len(pad) + 1] in ("}", " "):
            break
        s = ln[len(pad):]
        m = SET.match(s)
        if m:
            out.append(Set(m[1], m[2], m[3]))
            at += 1
            continue
        if s.startswith("if (") and s.endswith(")") and lines[at + 1] == pad + "{":
            then, at = block(lines, at + 2, pad + "    ")
            other = []
            if lines[at] != pad + "}":
                raise Refused("a block of another form")
            at += 1
            if at < len(lines) and lines[at].strip() == "else":
                if lines[at + 1] != pad + "{":
                    raise Refused("a block of another form")
                other, at = block(lines, at + 2, pad + "    ")
                if lines[at] != pad + "}":
                    raise Refused("a block of another form")
                at += 1
            elif at < len(lines) and lines[at].strip().startswith("else"):
                raise Refused("a block of another form")
            out.append(If(s[4:-1], then, other))
            continue
        if s == "do":
            end = at + 1
            while end < len(lines) and not (lines[end].startswith(pad + "while (")):
                end += 1
            raw = lines[at:end + 1]
            body = "\n".join(raw)
            if re.search(r"\b(?:return|discard|out_attr\d+|gl_FragDepth|image\w+|\w*atomic\w*)\b",
                         body):
                raise Refused("a loop that does more than count")
            out.append(Do(raw, re.findall(r"(?m)^ *(temp_\d+)(?:\.[xyzw]+)? = ", body), True))
            at = end + 1
            continue
        if OUT.match(s) or s in ("discard;", "return;"):
            out.append(Do([ln]))
            at += 1
            continue
        raise Refused("a line of another form: %s" % s[:40])
    return out, at


def walk(stmts, conds=()):
    """(statement, the conditions around it) of all but the ifs."""
    for s in stmts:
        if isinstance(s, If):
            yield from walk(s.then, conds + (s,))
            yield from walk(s.other, conds + (s,))
        else:
            yield s, conds


def ifs(stmts):
    for s in stmts:
        if isinstance(s, If):
            yield s
            yield from ifs(s.then)
            yield from ifs(s.other)


def writes(s):
    return (s.var,) if isinstance(s, Set) else s.writes


# ---- the change -----------------------------------------------------------------

class Weights:
    """The one blend at the top of main: parts p, inverse, weights w, each by
    side in the order of the sum they go into."""

    def __init__(self, stmts):
        sets = collections.Counter(v for s, _ in walk(stmts) for v in writes(s))
        used = collections.Counter(v for s, _ in walk(stmts) for v in s.reads)
        for i in ifs(stmts):
            used.update(i.reads)
        found = []
        for n, s in enumerate(stmts):
            m = INVERSE.match(s.text) if isinstance(s, Set) and not s.part else None
            if not m or sets[s.var] != 1 or len(set(m.groups())) != 3:
                continue
            w = {}
            for t in stmts[n + 1:]:
                if isinstance(t, Set) and s.var in t.reads:
                    for p in m.groups():
                        if t.text in ("%s * %s" % (p, s.var), "%s * %s" % (s.var, p)):
                            w[p] = t.var
            if len(w) == 3 and used[s.var] == 3 and all(sets[v] == 1 for v in w.values()) and \
                    all(sets[p] == 1 and used[p] == 2 for p in w):
                found.append((n, s, m.groups(), w))
        if len(found) != 1:
            raise Refused("no blend of three" if not found else "several blends of three")
        self.at, self.inverse, self.parts, self.weight = found[0]
        self.side = {}  # {weight: side}, filled by split in the order of the sums


def split(stmts, w, new):
    """Takes the weighted terms out of the settings: a sum
    fma(w3, c, fma(w2, b, w1 * a)) becomes a sum of its own (new: {name:
    whether it starts from 0}) that the sides are added to one by one. A sum
    that is spread over two settings goes on in the first one's."""
    names = set(w.weight.values())
    sets = collections.Counter(v for s, _ in walk(stmts) for v in writes(s))
    holds = {}  # {temp: the sum it is another name of}

    def term(e):
        """(weight, start, end of the factor, rest) of fma(w, x, rest) or w * x."""
        if e[0] == "()":
            return term(e[1][0])
        if e[0] == "call" and e[4] == "fma" and len(e[1]) == 3:
            a, b, rest = e[1]
        elif e[0] == "*":
            (a, b), rest = e[1], None
        else:
            return None
        for x, y in ((a, b), (b, a)):
            if x[0] == "name" and x[4] in names:
                return x[4], y, rest
        return None

    def chain(e, text):
        """[(weight, factor)] inner first and the text they are added to."""
        out = []
        while True:
            t = term(e) if e is not None else None
            if t is None:
                break
            out.append((t[0], text[t[1][2]:t[1][3]], t[1]))
            e = t[2]
            if e is None:
                return out[::-1], None
        return out[::-1], e

    def outermost(e, text, got):
        if term(e):
            got.append(e)
            return
        for c in e[1]:
            outermost(c, text, got)

    def do(block):
        out = []
        for s in block:
            if isinstance(s, If):
                s.then, s.other = do(s.then), do(s.other)
                out.append(s)
                continue
            if not isinstance(s, Set) or not s.reads & names or s.text.endswith(w.inverse.var) or \
                    w.inverse.var in s.reads:
                out.append(s)
                continue
            got, text = [], s.text
            outermost(parse(text), text, got)
            for e in sorted(got, key=lambda e: -e[2]):
                parts, rest = chain(e, text)
                if any(reads(f) & names for _, f, _ in parts) or \
                        (rest is not None and reads(text[rest[2]:rest[3]]) & names):
                    continue
                base = None if rest is None else text[rest[2]:rest[3]]
                acc = holds.pop(base, None)
                if acc is None:
                    acc = PREFIX + str(len(new))
                    new[acc] = rest is None
                    if rest is not None:
                        out.append(Set(acc, None, base))
                for i, (name, factor, node) in enumerate(parts):
                    side = w.side.setdefault(name, len(w.side))
                    if rest is None and i == 0:
                        # Nothing before it: 0 + w * x is w * x.
                        factor = factor if node[0] in ("name", ".", "call", "()", "num", "[]") \
                            else "(%s)" % factor
                        t = Set(acc, None, "%s * %s" % (name, factor), side)
                    else:
                        t = Set(acc, None, "fma(%s, %s, %s)" % (name, factor, acc), side)
                    out.append(t)
                text = text[:e[2]] + acc + text[e[3]:]
            if text != s.text:
                s = Set(s.var, s.part, text)
                if text in new and not s.part and sets[s.var] == 1:
                    holds[s.var] = text
            out.append(s)
        return out

    return do(stmts)


def leftovers(stmts, w):
    """The conditions to walk for both answers: set once, asked twice or more,
    about something the reads of the blend go into."""
    sets = collections.Counter(v for s, _ in walk(stmts) for v in writes(s))
    asked = collections.defaultdict(list)
    for i in ifs(stmts):
        if i.test and sets[i.test[0]] == 1:
            asked[i.test[0]].append(i)
    tainted, more = set(), True
    while more:
        more = False
        for s, _ in walk(stmts):
            if isinstance(s, Set) and s.var not in tainted and \
                    (re.search(r"\btexture\w*\(", s.text) or s.reads & tainted):
                tainted.add(s.var)
                more = True
    picks = [(len(v), t) for t, v in asked.items() if len(v) > 1 and
             any(set(writes(s)) & tainted for i in v for s, _ in walk([i]))]
    return [t for _, t in sorted(picks, reverse=True)[:MAX_PATHS]]


def needed(stmts, world, answers, marks):
    """Marks the statements whose result something asks for while the side
    `world` weighs 0 (None: all count) and the conditions have the answers."""

    def back(block, need):
        for s in reversed(block):
            if isinstance(s, If):
                known = answers.get(s.test[0]) if s.test else None
                if known is not None:
                    known = known == s.test[1]
                before = len(marks)
                then = back(s.then, set(need)) if known is not False else None
                other = back(s.other, set(need)) if known is not True else None
                changed = len(marks) != before or any(
                    id(t) in marks for t, _ in walk([s]))
                need = (then or set()) | (other or set())
                if changed:
                    need |= s.reads
            elif isinstance(s, Set):
                if s.var not in need or (s.update is not None and s.update == world):
                    continue
                marks.add(id(s))
                if not s.part and s.update is None:
                    need.discard(s.var)
                need |= s.reads
            elif not s.quiet or s.writes & need:
                marks.add(id(s))
                need |= s.reads
        return need

    back(stmts, set())


def phases(stmts, w):
    """Gives each statement its place: 0 before the sides, 1 to 3 with a side,
    4 after them, None: nothing ever asks for it. The weights and what they
    are made of go first."""
    first = {w.inverse.var, *w.parts, *w.weight.values()}
    paths = leftovers(stmts, w)
    all_marks = [set() for _ in range(4)]
    for answers in itertools.product((False, True), repeat=len(paths)):
        a = dict(zip(paths, answers))
        for world in range(4):
            needed(stmts, None if world == 3 else world, a, all_marks[world])
    for s, _ in walk(stmts):
        if id(s) not in all_marks[3]:
            s.phase = None
            continue
        s.phase = 4
        if set(writes(s)) & first:
            s.phase = 0
        elif isinstance(s, Set):
            sides = [k for k in range(3) if s.update == k or
                     s.update is None and id(s) not in all_marks[k]]
            if sides:
                s.phase = sides[0] + 1
    # What the sides and the weights are made of comes before them, the rest
    # stays behind: a value worked out early takes a register all the while.
    wanted = set()
    for s, conds in reversed(list(walk(stmts))):
        if s.phase == 4 and wanted & set(writes(s)):
            s.phase = 0
        if s.phase is not None and s.phase < 4:
            wanted |= set(s.reads).union(*(c.reads for c in conds))
    written, asked = collections.defaultdict(int), collections.defaultdict(int)
    for s, conds in walk(stmts):
        if s.phase is None:
            continue
        got = set(s.reads).union(*(c.reads for c in conds))
        least = max([0] + [written[v] for v in got] +
                    [max(written[v], asked[v]) for v in writes(s)])
        if least > s.phase:
            s.phase = 4
        for v in got:
            asked[v] = max(asked[v], s.phase)
        for v in writes(s):
            written[v] = max(written[v], s.phase)


def project(stmts, phase, pad):
    out = []
    for s in stmts:
        if isinstance(s, If):
            then, other = (project(b, phase, pad + "    ") for b in (s.then, s.other))
            if then:
                out += ["%sif (%s)" % (pad, s.cond), pad + "{"] + then + [pad + "}"]
                if other:
                    out += [pad + "else", pad + "{"] + other + [pad + "}"]
            elif other:
                out += ["%sif (!(%s))" % (pad, s.cond), pad + "{"] + other + [pad + "}"]
        elif s.phase == phase:
            out += [ln if isinstance(s, Do) else ln for ln in
                    (s.lines(pad) if isinstance(s, Set) else s.raw)]
    return out


ZERO = {"float": "0.0", "int": "0", "uint": "0u", "bool": "false", "vec2": "vec2(0.0)",
        "vec3": "vec3(0.0)", "vec4": "vec4(0.0)"}


def split_main(text):
    """(before the statements, {temp: type}, statement lines, after main)."""
    at = text.find(MAIN)
    end = (text + "\n").find("\n}\n", at + len(MAIN) - 1) + 1
    if at < 0 or not end or text.find(MAIN, end) >= 0:
        raise Refused("no single main")
    lines = text[at + len(MAIN):end].split("\n")
    while lines and not lines[-1].strip():
        lines.pop()
    types, n = {}, 0
    while n < len(lines):
        m = DECL.match(lines[n])
        if not m:
            break
        types[m[2]] = m[1]
        n += 1
    head = text[:at + len(MAIN)] + "".join(ln + "\n" for ln in lines[:n])
    return head, types, lines[n:], text[end:]


def statements(lines):
    stmts, at = block(lines, 0, "    ")
    if at != len(lines):
        raise Refused("a block of another form")
    for s, conds in walk(stmts):
        if isinstance(s, Do) and s.raw[-1].strip() == "return;" and s is not stmts[-1]:
            raise Refused("it can end early")
        for c in conds:
            if c.reads & set(writes(s)):
                raise Refused("a condition that is set again in its block")
    return stmts


# What gives a finite number for any finite ones.
FINITE = {"fma", "min", "max", "clamp", "abs", "sign", "floor", "ceil", "trunc", "round", "roundEven", "fract",
          "sin", "cos", "mix", "dot", "step", "float", "int", "uint", "bool", "isnan", "isinf",
          "floatBitsToInt", "floatBitsToUint", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4"}


def at_least_0(node, known):
    kind, children = node[0], node[1]
    if kind == "()":
        return at_least_0(children[0], known)
    if kind == "call" and node[4] in ("max", "clamp"):
        return children[1][0] == "num" or node[4] == "max" and children[0][0] == "num"
    return kind == "num" or kind == "name" and node[4] in known or kind == "call" and node[4] in ("abs", "sqrt")


def finite(node, known):
    """known: values that are never below 0"""
    kind, children = node[0], node[1]
    if kind == "call" and node[4] == "sqrt":
        if not at_least_0(children[0], known):
            return False
    elif kind in ("/", "%") or kind == "call" and node[4] not in FINITE and not node[4].startswith("texture"):
        return False
    return all(finite(c, known) for c in children)


def keep_finite(stmts, zero):
    """A term behind its side is 0 without it, whatever it is multiplied by:
    what is made of a skipped side's zeros can be no number (a vector of
    length 0 brought to length 1)."""
    behind = [s for s, _ in walk(stmts) if s.phase == 4]
    sets = collections.defaultdict(list)
    for s, _ in walk(stmts):
        for v in writes(s):
            sets[v].append(s)
    known = {v for v, by in sets.items() if all(
        isinstance(s, Set) and not s.part and s.update is None and at_least_0(parse(s.text), ()) for s in by)}
    made, wild, more = set(zero), set(), True
    while more:
        more = False
        for s in behind:
            if isinstance(s, Set):
                own = {s.var} if s.update is not None else set()
                got = s.reads - own
                bad = got & wild or got & made and not finite(parse(s.text), known)
                if s.update is not None:
                    bad = set()
            else:
                got, bad = s.reads, s.reads & made
            for v in writes(s):
                if got & made and v not in made or bad and v not in wild:
                    made.add(v)
                    wild |= {v} if bad else set()
                    more = True
    for s in behind:
        if isinstance(s, Set) and s.update is not None and (
                (s.reads - {s.var}) & wild or s.reads & made and not finite(parse(s.text), known)):
            s.text = "%sside%d ? %s : %s" % (PREFIX, s.update, s.text, s.var if s.var in reads(s.text) else "0.0")


def skip_sides(text, least=LEAST):
    """The GLSL with the sides of its blend skipped where they weigh less than
    1/least, and what became of it: {"reads": texture reads that can be
    skipped, "statements": ...}. Refused when it stays as it is."""
    if not QUICK.search(text):
        raise Refused("no blend of three")
    if "GL_ARB_shader_group_vote" not in text:
        raise Refused("no votes")
    head, types, lines, tail = split_main(text)
    stmts = statements(lines)
    w, new = Weights(stmts), {}
    stmts = split(stmts, w, new)
    if set(w.side) != set(w.weight.values()):
        raise Refused("a weight that goes into no sum")
    phases(stmts, w)
    if any(s.phase != 0 for s, _ in walk(stmts)
           if set(writes(s)) & {w.inverse.var, *w.parts, *w.weight.values()}):
        raise Refused("a weight that comes after its sum")
    part = {w.weight[p]: p for p in w.parts}
    sides = [part[v] for v, _ in sorted(w.side.items(), key=lambda x: x[1])]
    # Where the parts are known, just before their inverse: which sides count.
    guard = [Set(PREFIX + "least", None, "%s * %s" % (
        w.inverse.text.split("/ ", 1)[1], repr(1.0 / least)))]
    guard += [Set("%sside%d" % (PREFIX, i), None, "anyInvocationARB(!(%s <= %sleast))" % (
        p, PREFIX)) for i, p in enumerate(sides)]
    guard += [Set(p, None, "%sside%d ? %s : 0.0" % (PREFIX, i, p)) for i, p in enumerate(sides)]
    for s in guard:
        s.phase = 0
    at = next(i for i, s in enumerate(stmts) if s is w.inverse)
    stmts[at:at] = guard
    # What a side sets and others read holds 0 without it.
    by_phase = collections.defaultdict(set)
    for s, conds in walk(stmts):
        if s.phase is not None:
            for v in set(s.reads).union(*(c.reads for c in conds)):
                by_phase[v].add(s.phase)
    zero = set()
    set_in = collections.defaultdict(set)
    for s, _ in walk(stmts):
        if s.phase is not None:
            for v in writes(s):
                set_in[v].add(s.phase)
    for v, ph in set_in.items():
        if new.get(v) or (v not in new and ph & {1, 2, 3} and 0 not in ph and
                          by_phase[v] - (ph if len(ph) == 1 else set())):
            zero.add(v)
    keep_finite(stmts, zero)
    stats = {"reads": 0, "statements": 0}
    for s, _ in walk(stmts):
        if s.phase in (1, 2, 3):
            stats["statements"] += 1
            stats["reads"] += len(re.findall(r"\btexture\w*\(", s.text))
    if not stats["reads"]:
        raise Refused("no read goes with a side alone")
    out = ["    precise float %s;" % v for v in new]
    out += ["    precise float %sleast;" % PREFIX]
    out += ["    bool %sside%d;" % (PREFIX, i) for i in range(3)]
    out += project(stmts, 0, "    ")
    out += ["    %s = %s;" % (v, ZERO.get(types.get(v, "float"), "0.0")) for v in sorted(zero)]
    for i in range(3):
        inside = project(stmts, i + 1, "        ")
        if inside:
            out += ["    if (%sside%d)" % (PREFIX, i), "    {"] + inside + ["    }"]
    out += project(stmts, 4, "    ")
    return head + "\n".join(out) + "\n" + tail, stats


# ---- the same read twice ----------------------------------------------------------

LAYERS = re.compile(r" = (textureLod\(\w+, .*)float\(int\((temp_\d+)\)\)(\), .*);\n")
LAYER = re.compile(r"(textureLod\(\w+, .*)float\(int\((temp_\d+)\)\)(\), .*\)(?:\.[xyzw]+)?)$")


def same_reads(text):
    """The GLSL without second reads at a written level that differ from an
    earlier one in the layer alone, for the pixels where the layers are the
    same, and how many it has."""
    seen = collections.defaultdict(set)
    for m in LAYERS.finditer(text):
        seen[m[1], m[3]].add(m[2])
    if all(len(layers) < 2 for layers in seen.values()):
        return text, 0
    try:
        head, _types, lines, tail = split_main(text)
        stmts = statements(lines)
    except Refused:
        return text, 0
    sets = collections.Counter(v for s, _ in walk(stmts) for v in writes(s))
    count = 0

    def do(block):
        nonlocal count
        first, pairs = {}, []
        for n, s in enumerate(block):
            if isinstance(s, If):
                s.then, s.other = do(s.then), do(s.other)
                continue
            m = LAYER.match(s.text) if isinstance(s, Set) and not s.part else None
            if not m or sets[s.var] != 1 or any(sets[v] != 1 for v in s.reads):
                continue
            old = first.setdefault((m[1], m[3]), (s, m[2]))
            if old[0] is not s and old[1] != m[2]:
                pairs.append((n, s, old[0].var, tuple(sorted((old[1], m[2])))))
        drop, put = set(), collections.defaultdict(list)
        while pairs:
            layers, group = pairs[0][3], []
            for p in list(pairs):
                between = block[group[0][0] + 1:p[0]] if group else []
                used = set()
                for t in between:
                    used |= t.reads
                    for u, c in walk([t]):
                        used |= u.reads.union(*(x.reads for x in c))
                if p[3] == layers and not used & {g[1].var for g in group}:
                    group.append(p)
                    pairs.remove(p)
            put[group[-1][0]].append((layers, group))
            drop |= {g[0] for g in group}
            count += len(group)
        out = []
        for n, s in enumerate(block):
            if n not in drop:
                out.append(s)
            for layers, group in put[n]:
                out += [Set(g[1].var, None, g[2]) for g in group]
                out.append(If("%s != %s" % layers, [g[1] for g in group], []))
        return out

    stmts = do(stmts)
    if not count:
        return text, 0
    for s, _ in walk(stmts):
        s.phase = 0
    return head + "\n".join(project(stmts, 0, "    ")) + "\n" + tail, count


def profile_least(path):
    """The number of the profile's shader_skip_weight line, None without one."""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import o2n_profile
    least = None
    for at, line in o2n_profile.lines(path):
        k, v = line.split("=", 1)
        if k.strip() != "shader_skip_weight":
            continue
        v = v.split(" #", 1)[0].strip()
        if not re.fullmatch(r"[0-9]{2,7}", v) or int(v) < 64:
            raise ValueError("%s: shader_skip_weight must be a whole number from 64 on: a side "
                             "that weighs less than 1 / <number> is skipped" % at)
        least = int(v)
    return least


def lighter(text, least=LEAST):
    """(the changed GLSL, stats) of both steps; (text, None) unchanged."""
    if ACTS.search(text):
        return text, None
    text, twice = same_reads(text)
    try:
        text, stats = skip_sides(text, least)
    except Refused:
        stats = {"reads": 0, "statements": 0}
    stats["twice"] = twice
    return text, stats if twice or stats["reads"] else None


def main():
    ap = argparse.ArgumentParser(usage="o2n_weights.py [--least <n>] [--uam <o2n-uam> [-j N]] "
                                       "<out dir> <key.glsl[.gz]> [...]")
    ap.add_argument("--least", type=int, default=LEAST)
    ap.add_argument("--uam")
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("out")
    ap.add_argument("files", nargs="+")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)

    def one(path):
        key = os.path.basename(path).split(".")[0]
        with (gzip.open if path.endswith(".gz") else open)(path, "rt") as f:
            text = f.read()
        why, stats = "", None
        try:
            skip_sides(text, a.least)
        except Refused as e:
            why = str(e)
        text, stats = lighter(text, a.least)
        if not stats:
            return key, stats, why, 0
        glsl = os.path.join(a.out, key + ".glsl")
        with open(glsl, "w") as f:
            f.write(text)
        bad = 0
        if a.uam:
            r = subprocess.run([a.uam, "-s", "frag", "-o", os.path.join(a.out, key + ".dksh"),
                                glsl], capture_output=True, text=True)
            bad = r.returncode
            if bad:
                why = (r.stdout + r.stderr).strip().splitlines()[-1:]
        return key, stats, why, bad

    with ThreadPoolExecutor(a.j) as ex:
        rows = list(ex.map(one, a.files))
    for key, stats, why, bad in rows:
        print(key, stats or "", why, "DID NOT COMPILE" if bad else "")
    if any(r[3] for r in rows):
        sys.exit(1)


if __name__ == "__main__":
    main()
