"""Fewer pixel shader inputs: a translated pixel shader that reads the view
position or the world position its vertex shader passes works them out from
gl_FragCoord and the camera's rows instead.

usage: o2n_inputs.py --profile <games folder> [--keys <file>] [--uam <o2n-uam> [-j N]]
                     <extract dir>/programs.tsv <out dir> <glsl dir> [<glsl dir> ...]

Small triangles wait for the GPU's attribute memory: each component a pixel
shader reads takes room for every triangle in flight. The vertex shaders stay
as they are (an output nobody reads costs nothing), so a changed pixel shader
goes with every vertex shader the game pairs it with.

The profile's line names the camera's uniform buffer and its rows:

    shader_camera = c3 view=0 projection=7 inverse=11 tangent=17 size=18

A line 'shader_keep_inputs = <pixel shader key>' leaves that one as it is.

A <glsl dir> holds <key>.glsl or <key>.glsl.gz of the vertex and the pixel
shaders, as o2n_shbuild.py leaves them in <work dir>/glsl. Each changed pixel
shader is written to <out dir>/<key>.glsl, with its <key>.json beside it when
the folder has one, and <out dir>/inputs.tsv lists every pixel shader with
its components before and after, and why one stays as it is. --keys takes the
pixel shaders named in the file only. --uam compiles the changed ones too, to
<out dir>/dksh/<key>.dksh. They keep their bindings, so o2n_shpack.py --pairs
<out dir>/dksh:<out dir> packs them as second builds.

What the vertex shader has to do, proven on its code for each of its pairs:

    view.i  = rows view+i (i = 0..2) of the camera * (world, 1)
    clip.xy = rows projection+0, +1 * (view, 1)
    clip.w  = row projection+3 * (view, 1)

with view and world position written to outputs. Every step is compared as a
polynomial of its rows and values, so the order of the terms does not count.
What the camera's rows hold is the profile's word (docs/profile.md): the code
cannot show it. Three more kinds of outputs go with them:

    screen.xy = clip.xy * (1 / clip.w), read noperspective
    depth     = sums and products of clip.w and the camera's constants
    a copy    = the same value as another output that is read the same way

The pixel shader then has, at the start of main:

    w      = 1 / gl_FragCoord.w                      (the clip w)
    view.x =  (2 u - 1 + projection[0].z) * tangent.x * w,  u = x * size.z
    view.y = (-(2 v - 1) + projection[1].z) * tangent.y * w, v = y * size.w
    view.z = -w
    world  = rows inverse+0..2 * (view, 1)
    screen = (2 u - 1, -(2 v - 1))

The values are the interpolated ones up to rounding: gl_FragCoord.w is the
interpolated 1/w the interpolation itself divides by, and x and y are the
pixel's centre, where the inputs are interpolated too.

A buffer of that number need not be the camera's in the pixel shader too. So
the pixel shader has to work out its own place in the picture from the same
size row, gl_FragCoord.x * size.z and gl_FragCoord.y * size.w (or 1 minus it).
That also shows that its picture starts at pixel 0, 0.

Refused (the shader stays as it is): a pixel shader that does not do that; a
vertex shader of another form, or one that picks a viewport; a value set again
after its use; a pixel shader paired with no known vertex shader or with ones
that pass the positions in other places; an input read as a whole, flat or at a
sample.
"""
import argparse
import collections
import gzip
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PREFIX = "o2n_in_"  # the names the change adds start with this
CAMERA = re.compile(r"c(\d+) view=(\d+) projection=(\d+) inverse=(\d+) tangent=(\d+) size=(\d+)")
Camera = collections.namedtuple("Camera", "bank view projection inverse tangent size")

MAIN = "\nvoid main()\n{\n"
SET = re.compile(r"^\s*([A-Za-z_]\w*)(\.[xyzw])? = (.*);$")
DECL = re.compile(r"^    (?:precise )?\w+ \w+(?: = [^;]*)?;$")
TOKEN = re.compile(r"\s*(0x[0-9A-Fa-f]+u?|\d+\.?\d*(?:[eE][-+]?\d+)?[uf]?|[A-Za-z_]\w*|[-+*/(),.\[\]])")
# "out" or "inout" in a function's parameters
OUT_PARAMETER = re.compile(r"\([^()]*\b(?:in)?out\b[^()]*\)")
XYZ = "xyz"


def main_of(text):
    """(start, end) of what stands between the braces of the only main."""
    at = text.find(MAIN)
    start = at + len(MAIN)
    end = (text + "\n").find("\n}\n", start - 1) + 1
    if at < 0 or not end or text.find(MAIN, start) >= 0:
        raise Refused("no single main")
    return start, end


class Refused(ValueError):
    """The shader keeps its inputs; the message says why."""


def camera_line(value):
    """The Camera of a shader_camera value, None when it has another form."""
    m = CAMERA.fullmatch(" ".join(value.split()))
    return Camera(*map(int, m.groups())) if m else None


def profile_camera(path):
    """(the Camera of the profile's shader_camera line, None without one, the
    pixel shaders its shader_keep_inputs lines leave as they are)."""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import o2n_profile
    cam, kept = None, set()
    for at, line in o2n_profile.lines(path):
        k, v = line.split("=", 1)
        k, v = k.strip(), v.split(" #", 1)[0].strip()
        if k == "shader_keep_inputs":
            if not re.fullmatch(r"[0-9a-fA-F]{16}", v):
                raise ValueError("%s: shader_keep_inputs must be '<pixel shader key>'" % at)
            kept.add(v.lower())
        if k != "shader_camera":
            continue
        cam = camera_line(v)
        if cam is None:
            raise ValueError("%s: shader_camera must be 'c<bank> view=<row> projection=<row> "
                             "inverse=<row> tangent=<row> size=<row>'" % at)
    return cam, kept


# ---- expressions ----------------------------------------------------------

class _Reader:
    """Reads the arithmetic a position is made of: + - * fma() negation,
    temps, numbers and constants of the camera's buffer. Anything else is
    Refused."""

    def __init__(self, text):
        self.toks, at = [], 0
        text = text.rstrip()
        while at < len(text):
            m = TOKEN.match(text, at)
            if not m:
                raise Refused("an operator that is no sum or product")
            self.toks.append(m[1])
            at = m.end()
        self.i = 0

    def peek(self):
        return self.toks[self.i] if self.i < len(self.toks) else None

    def take(self, want=None):
        t = self.peek()
        if t is None or (want is not None and t != want):
            raise Refused("an expression of another form")
        self.i += 1
        return t

    def sum(self):
        a = self.product()
        while self.peek() in ("+", "-"):
            a = (self.take(), a, self.product())
        return a

    def product(self):
        a = self.unary()
        while self.peek() == "*":
            self.take()
            a = ("*", a, self.unary())
        return a

    def unary(self):
        if self.peek() == "-":
            self.take()
            return ("neg", self.unary())
        t = self.take()
        if t == "(":
            a = self.sum()
            self.take(")")
            return a
        if t[0].isdigit():
            try:
                return ("num", float(t.rstrip("uf")))
            except ValueError:
                raise Refused("an expression of another form")
        if t == "fma":
            self.take("(")
            a = self.sum()
            self.take(",")
            b = self.sum()
            self.take(",")
            c = self.sum()
            self.take(")")
            return ("+", ("*", a, b), c)
        if self.peek() == ".":  # <buffer>.data[<row>].<component>
            for want in (".", "data", "["):
                self.take(want)
            row = self.take()
            self.take("]")
            self.take(".")
            comp = self.take()
            if not row.isdigit() or comp not in tuple("xyzw"):
                raise Refused("a constant whose row is not fixed")
            return ("name", "%s.%s.%s" % (t, row, comp))
        if self.peek() in ("(", "["):
            raise Refused("a function in a position's sum")
        return ("name", t)


def _parse(text):
    r = _Reader(text)
    e = r.sum()
    if r.peek() is not None:
        raise Refused("an expression of another form")
    return e


def _degree(e, name):
    """How often an expression has name in one product, at most."""
    if e[0] == "name":
        return int(e[1] == name)
    if e[0] == "num":
        return 0
    got = [_degree(a, name) for a in e[1:]]
    return sum(got) if e[0] == "*" else max(got)


class _Vertex:
    """A vertex shader's main: where each temp and output is set."""

    def __init__(self, text):
        start, end = main_of(text)
        rest = text[:start] + text[end:]
        if OUT_PARAMETER.search(rest):
            raise Refused("a function that sets what it is given")
        if re.search(r"\b(?:gl_Position|out_attr\d+)\b(?! *;)", rest):
            raise Refused("a function that writes outputs")
        if re.search(r"\bgl_Viewport(?:Index|Mask)", text):
            raise Refused("it picks a viewport")
        lines = text[start:end].split("\n")
        while lines and not lines[-1].strip():
            lines.pop()
        if lines and lines[-1].strip() == "return;":
            lines.pop()
        self.sets, self.outs, depth = {}, {}, 0
        for n, ln in enumerate(lines):
            if ("return" in ln or "discard" in ln) and re.search(r"\b(?:return|discard)\b", ln):
                raise Refused("it can end early")
            depth -= ln.count("}")
            m = SET.match(ln)
            if m and (m[1] == "gl_Position" or m[1].startswith("out_attr")):
                if not m[2]:
                    raise Refused("an output written as a whole")
                self.outs[m[1] + m[2]] = (n, depth, m[3])
            elif m:
                self.sets.setdefault(m[1] + (m[2] or ""), []).append((n, depth, m[3]))
            elif ("gl_Position" in ln or "out_attr" in ln) and \
                    re.search(r"\b(?:gl_Position|out_attr\d+)\b.* [-+*/|&^]?= ", ln):
                raise Refused("an output written in another way")
            depth += ln.count("{")

    def output(self, name):
        """(line, expression) the output holds at the end, set outside every
        block, so it is the last to run; None when it is not."""
        n, depth, e = self.outs.get(name, (0, 1, ""))
        return None if depth else (n, e)

    def settled(self, temp, line):
        """Whether temp has its last value before line."""
        d = self.sets.get(temp)
        return bool(d) and all(n < line for n, _, _ in d)

    def poly(self, e, line, stop):
        """{sorted names: factor}: the expression at that line (outside every
        block) as a sum of products of constants and of the temps in stop."""
        k = e[0]
        if k == "num":
            return {(): e[1]} if e[1] else {}
        if k == "neg":
            return {m: -c for m, c in self.poly(e[1], line, stop).items()}
        if k == "name":
            if "." in e[1]:
                return {(e[1],): 1.0}
            if e[1] in stop:
                if not self.settled(e[1], line):
                    raise Refused("%s is set again after its use" % e[1])
                return {(e[1],): 1.0}
            d = self.sets.get(e[1], ())
            if len(d) != 1 or d[0][1] or d[0][0] >= line:
                raise Refused("%s has no single value" % e[1])
            return self.poly(_parse(d[0][2]), d[0][0], stop)
        a, b = self.poly(e[1], line, stop), self.poly(e[2], line, stop)
        out = {}
        if k == "*":
            if len(a) * len(b) > 64:
                raise Refused("a product of long sums")
            for m, c in a.items():
                for n, d in b.items():
                    key = tuple(sorted(m + n))
                    out[key] = out.get(key, 0.0) + c * d
        else:
            out = dict(a)
            for m, c in b.items():
                out[m] = out.get(m, 0.0) + (c if k == "+" else -c)
        return {m: c for m, c in out.items() if c}

    def screen(self, end, clip):
        """"sx" or "sy" where an output's end is clip.x or clip.y * (1 /
        clip.w), None else. clip: {temp: component} of the clip position."""
        m = re.fullmatch(r"(temp_\d+) \* (temp_\d+)", end[1])
        for a, b in ((m[1], m[2]), (m[2], m[1])) if m else ():
            d = self.sets.get(b, ())
            if clip.get(a) in ("x", "y") and self.settled(a, end[0]) and len(d) == 1 and \
                    not d[0][1] and d[0][0] < end[0]:
                w = re.fullmatch(r"1\.0 / (temp_\d+)", d[0][2])
                if w and clip.get(w[1]) == "w" and self.settled(w[1], d[0][0]):
                    return "s" + clip[a]
        return None

    def depth(self, end, clip, buf):
        """("depth", expression) where an output's end is made of the clip w
        (in the expression w), numbers and constants of buf (<row>.<component>)
        alone, None else. No product of w with itself: that one does not run
        evenly over a triangle, so the output's value between the corners is
        another."""
        w = next((t for t, c in clip.items() if c == "w" and re.fullmatch(r"temp_\d+", t)), None)
        if w is None or len(end[1]) > 200 or not re.search(r"\b%s\b" % w, end[1]) or \
                not self.settled(w, end[0]):
            return None
        e = re.sub(r"\b%s\b" % w, "w", re.sub(r"\b%s\.data\[(\d+)\]" % buf, r"\1", end[1]))
        try:
            if _degree(_parse(end[1]), w) > 1:
                return None
        except Refused:
            return None
        return None if re.search(r"_|\[", e) else ("depth", e)

    def row(self, buf, r, e, line, stop):
        """The three names v of an expression that is row r of buf * (v, 1),
        None when it is no such sum. A name found nowhere else: r = the row."""
        p = self.poly(e, line, stop)
        got = {}
        for m, c in p.items():
            for i in range(len(m) if len(m) == 2 and c == 1 else 0):
                for a in range(3):
                    if m[i] == "%s.%d.%s" % (buf, r, XYZ[a]):
                        got[a] = m[1 - i]
        if len(got) != 3 or len(p) != 4 or p.get(("%s.%d.w" % (buf, r),)) != 1:
            return None
        return tuple(got[a] for a in range(3))


def vertex_roles(text, cam):
    """{(output number, component): role}: what the outputs of a vertex shader
    hold that a pixel shader can work out: "vx".."vz" and "wx".."wz" the view
    and the world position, "sx" and "sy" the place on the screen, ("depth",
    expression) one of the clip w and the camera's constants, and a frozenset
    the outputs with the same value (it is one of them). Refused when the clip
    position is not the projection of the view position it passes."""
    v = _Vertex(text)
    buf = "vp_c%d" % cam.bank
    ends = {o: v.output(o) for o in v.outs}
    temps = {e[1] for o, e in ends.items() if e and o.startswith("out_attr") and
             re.fullmatch(r"temp_\d+", e[1])}
    view = None
    for comp, r in (("x", 0), ("y", 1), ("w", 3)):
        end = ends.get("gl_Position." + comp)
        if not end:
            raise Refused("the clip position is set in a block")
        got = v.row(buf, cam.projection + r, _parse(end[1]), end[0], temps)
        if got is None or (view is not None and got != view):
            raise Refused("the clip position is no projection of a view position it passes")
        view = got
    # The view position is a temp's value at the clip position; an output that
    # takes the temp has the same one, as it is not set again (settled).
    world = None
    for a in range(3):
        d = v.sets.get(view[a], ())
        got = None
        if len(d) == 1 and not d[0][1]:
            try:
                got = v.row(buf, cam.view + a, _parse(d[0][2]), d[0][0], temps - set(view))
            except Refused:
                pass
        if got is None or (world is not None and got != world):
            world = None
            break
        world = got
    names = {t: "v" + XYZ[a] for a, t in enumerate(view)}
    if world and len(set(world) | set(view)) == 6:
        names.update({t: "w" + XYZ[a] for a, t in enumerate(world)})
    if len(set(view)) != 3:
        raise Refused("the clip position is no projection of a view position it passes")
    clip = {ends["gl_Position." + c][1]: c for c in "xyw"}
    roles, same = {}, {}
    for o, e in ends.items():
        if not e or not o.startswith("out_attr"):
            continue
        n, c = o[8:].split(".")
        at = int(n), c
        if e[1] in names and v.settled(e[1], e[0]):
            roles[at] = names[e[1]]
            continue
        role = v.screen(e, clip) or v.depth(e, clip, buf)
        if role:
            roles[at] = role
        elif re.fullmatch(r"in_attr\d+\.[xyzw]", e[1]) or \
                re.fullmatch(r"temp_\d+", e[1]) and v.settled(e[1], e[0]):
            same.setdefault(e[1], []).append(at)
    for group in same.values():
        if len(group) > 1:
            roles.update({at: frozenset(group) for at in group})
    return roles


# ---- the pixel shader ------------------------------------------------------

LAYOUT = re.compile(r"^layout \(location = (\d+)\) (.*)in (\w+) in_attr(\d+);\n", re.M)
# The name first: a pattern that starts with plain letters is found much faster.
READ = re.compile(r"in_attr(?<!\win_attr)(\d+)\b(?:\.([xyzw])\b(?!\w))?")


# A camera row in the expression of a depth role (_Vertex.depth).
ROW = re.compile(r"\b(\d+)\.(?=([xyzw])\b)[xyzw]")


def components(text):
    """The input components a pixel shader reads, {(number, component)}."""
    at = max(text.find(MAIN), 0)  # the inputs are declared before main
    out = set()
    for part in (LAYOUT.sub("", text[:at]), text[at:]) if at else (LAYOUT.sub("", text),):
        for n, c in READ.findall(part):
            out |= {(int(n), k) for k in (c or "xyzw")}
    return out


def _own_place(text, cam, buf):
    """Whether the pixel shader works out its place in the picture from the
    camera's size row: x * size.z, and y * size.w or 1 - y * size.w."""
    for a, c in ("x", "z"), ("y", "w"):
        at = [r"gl_FragCoord\.%s\b" % a] + [
            r"\b%s\b" % t for t in re.findall(r"^ *(temp_\d+) = gl_FragCoord\.%s;$" % a, text, re.M)
            if len(re.findall(r"^ *%s = " % t, text, re.M)) == 1]
        at = "(?:%s)" % "|".join(at)
        s = re.escape("%s.data[%d].%s" % (buf, cam.size, c)) + r"\b"
        if not re.search(r"%s \* %s|%s \* %s|fma\((?:%s|\(-\(%s\)\)), %s, " % (
                at, s, s, at, at, at, s), text):
            return False
    return True


def _groups(use, read, how):
    """{component: the component to read instead} of the copies in use."""
    out = {}
    count = collections.Counter(n for n, _ in read)
    for at in sorted(k for k, r in use.items() if isinstance(r, frozenset)):
        like = [k for k in use[at] if k in read and how[k[0]] == how[at[0]]]
        # The vector with the most other components read stays.
        first = min(like, key=lambda k: (-count[k[0]], k))
        if first != at:
            out[at] = first
    return out


def reconstruct(text, roles, cam):
    """The pixel shader with its reads of the inputs in roles worked out from
    gl_FragCoord. Refused when nothing can go."""
    buf = "fp_c%d" % cam.bank
    row = lambda r, c: "%s.data[%d].%s" % (buf, r, c)  # noqa: E731
    read = components(text)
    use = {r: roles[r] for r in read if r in roles}
    if not use:
        raise Refused("it reads no position")
    if PREFIX in text:
        raise Refused("it is changed already")
    if re.search(r"\bin vec4 gl_FragCoord\b|\bgl_Sample|\binterpolateAt", text):
        raise Refused("it reads inputs elsewhere than at the pixel's centre")
    start, end = main_of(text)
    head, body, tail = text[:start], text[start:end], text[end:]
    how = {int(m[4]): m[2].strip() for m in LAYOUT.finditer(head) if m[1] == m[4] and m[3] == "vec4"}
    outside = {(int(n), c) for part in (LAYOUT.sub("", head), tail) for n, c in READ.findall(part)}
    whole = {n for n, c in outside | {(int(n), c) for n, c in READ.findall(body)} if not c}
    why = []
    for at, r in sorted(use.items()):
        n = at[0]
        if n in whole:
            why.append("in_attr%d is read as a whole" % n)
        elif at in outside:
            why.append("in_attr%d is read outside main" % n)
        elif n not in how or how[n] != ("noperspective" if r in ("sx", "sy") else "") and \
                not isinstance(r, frozenset):
            why.append("in_attr%d is not interpolated plainly" % n)
        else:
            continue
        del use[at]
    if not use:
        raise Refused(why[0])
    copies = _groups(use, {k for k in read if k not in outside and k[0] not in whole and
                           k[0] in how}, how)
    use = {k: r for k, r in use.items() if not isinstance(r, frozenset)}
    if use:
        m = re.search(r"uniform _%s\n\{\n    (?:precise )?vec4 data\[(\d+)\];\n\} %s;" % (buf, buf), text)
        rows = [cam.projection + 1, cam.inverse + 2, cam.tangent, cam.size]
        for r in use.values():
            rows += [int(n) for n, _ in re.findall(ROW, r[1] if r[0] == "depth" else "")]
        refuse = None
        if not m or int(m[1]) <= max(rows):
            refuse = "it does not have the camera's buffer"
        elif not _own_place(text, cam, buf):
            refuse = "nothing in it shows that the buffer is the camera's"
        if refuse and not copies:
            raise Refused(refuse)
        if refuse:
            use = {}
    elif not copies:
        raise Refused("it reads no position")

    # The place in the picture, 0 to 1: many shaders make it from the place on
    # the screen first thing.
    halves = {"sx": ("0.5", "u"), "sy": ("-0.5", "v")}
    for (n, c), r in use.items():
        if r in halves:
            body = body.replace("fma(in_attr%d.%s, %s, 0.5)" % (n, c, halves[r][0]),
                                PREFIX + halves[r][1])
    left = components(body)
    use = {k: r for k, r in use.items() if k in left or r in halves}
    want = {r for k, r in use.items() if k in left}
    world = any(w[0] == "w" for w in want)
    new = []

    def need(name):
        return re.search(r"\b%s%s\b" % (PREFIX, name), body + "\n".join(new))
    if world or want - {"sx", "sy"}:
        new.append("%sw = 1.0 / gl_FragCoord.w" % PREFIX)
    x = y = ()
    if world or "vx" in want:
        new.append("%svx = (%ssx + %s) * %s * %sw" % (
            PREFIX, PREFIX, row(cam.projection, "z"), row(cam.tangent, "x"), PREFIX))
    if world or "vy" in want:
        new.append("%svy = (%ssy + %s) * %s * %sw" % (
            PREFIX, PREFIX, row(cam.projection + 1, "z"), row(cam.tangent, "y"), PREFIX))
    for a in range(3):
        if "w" + XYZ[a] in want:
            r = cam.inverse + a
            new.append("%sw%s = fma((-(%sw)), %s, fma(%svx, %s, %svy * %s)) + %s" % (
                PREFIX, XYZ[a], PREFIX, row(r, "z"), PREFIX, row(r, "x"), PREFIX, row(r, "y"),
                row(r, "w")))
    depths = sorted(w for w in want if w[0] == "depth")
    for i, d in enumerate(depths):
        e = re.sub(r"(?<!\.)\bw\b", PREFIX + "w", d[1])
        new.append("%sd%d = %s" % (PREFIX, i, re.sub(ROW, lambda m: row(int(m[1]), m[2]), e)))
    if "sx" in want or need("sx"):
        x = ("%sx = fma(%su, 2.0, -1.0)" % (PREFIX + "s", PREFIX),)
    if "sy" in want or need("sy"):
        y = ("%sy = (-(fma(%sv, 2.0, -1.0)))" % (PREFIX + "s", PREFIX),)
    first = []
    if x or need("u"):
        first.append("%su = gl_FragCoord.x * %s" % (PREFIX, row(cam.size, "z")))
    if y or need("v"):
        first.append("%sv = gl_FragCoord.y * %s" % (PREFIX, row(cam.size, "w")))
    new = first + list(x) + list(y) + new
    # Once, after main's declarations: worked out where they are read, the
    # compiler would do it again in every block.
    lines = body.split("\n")
    at = 0
    while at < len(lines) and DECL.match(lines[at]):
        at += 1
    lines[at:at] = ["    precise float %s;" % n for n in new]

    def put(m):
        k = int(m[1]), m[2]
        if k in copies:
            return "in_attr%d.%s" % copies[k]
        r = use.get(k)
        if r is None:
            return m[0]
        if r[0] == "depth":
            return "%sd%d" % (PREFIX, depths.index(r))
        return "(-(%sw))" % PREFIX if r == "vz" else PREFIX + r
    body = READ.sub(put, "\n".join(lines))
    left = {n for n, _ in components(head + body + tail)}
    return LAYOUT.sub(lambda k: "" if int(k[4]) not in left and
                      any(r[0] == int(k[4]) for r in list(use) + list(copies)) else k[0], head) + body + tail


def shared_roles(all_roles):
    """The roles every one of a pixel shader's vertex shaders gives alike."""
    out = dict(all_roles[0])
    for r in all_roles[1:]:
        for k, v in list(out.items()):
            if isinstance(v, frozenset) and isinstance(r.get(k), frozenset):
                out[k] = v & r[k]
            elif r.get(k) != v:
                del out[k]
    return {k: v for k, v in out.items() if not isinstance(v, frozenset) or len(v) > 1}


class Roles:
    """What the inputs of a pixel shader hold, from the vertex shaders of its
    programs (programs(): pairs, between). glsl_of(<vertex shader>) gives its
    GLSL, None where there is none. kept: see profile_camera."""

    def __init__(self, pairs, between, cam, glsl_of, kept=()):
        self.pairs, self.between, self.cam, self.glsl_of = pairs, between, cam, glsl_of
        self.kept = kept
        self.known = {}

    def vertex(self, vs):
        """(its roles, None), or (None, why it has none)."""
        if vs not in self.known:
            text = self.glsl_of(vs)
            try:
                if text is None:
                    raise Refused("no GLSL of vertex shader %s" % vs)
                self.known[vs] = (vertex_roles(text, self.cam), None)
            except Refused as e:
                self.known[vs] = (None, "vertex shader %s: %s" % (vs, e))
        return self.known[vs]

    def of(self, ps):
        """The roles all of the pixel shader's programs share. Refused where
        one gives none."""
        if ps in self.kept:
            raise Refused("the profile's shader_keep_inputs")
        if ps in self.between:
            raise Refused("a stage lies between it and the vertex shader")
        if ps not in self.pairs:
            raise Refused("no program of it is known")
        got = [self.vertex(vs) for vs in sorted(self.pairs[ps])]
        bad = [w for r, w in got if r is None]
        if bad:
            raise Refused(bad[0])
        return shared_roles([r for r, _ in got])


# ---- the tool --------------------------------------------------------------

def read_glsl(dirs, key):
    """(text, folder) of <key>.glsl or <key>.glsl.gz in the first folder that
    has it, (None, None) without one."""
    for d in dirs:
        p = os.path.join(d, key + ".glsl")
        if os.path.isfile(p):
            with open(p, encoding="utf-8") as f:
                return f.read(), d
        if os.path.isfile(p + ".gz"):
            with gzip.open(p + ".gz", "rt", encoding="utf-8") as f:
                return f.read(), d
    return None, None


def programs(path):
    """{pixel shader: {its vertex shaders}}, {pixel shaders whose programs have
    a stage between}, from programs.tsv."""
    pairs, between = {}, set()
    with open(path, encoding="utf-8") as f:
        head = f.readline().rstrip("\n").split("\t")
        if head != ["vs", "hs", "ds", "gs", "ps"]:
            raise ValueError("%s is no programs.tsv" % path)
        for ln in f:
            vs, hs, ds, gs, ps = ln.rstrip("\n").split("\t")
            if ps == "-":
                continue
            if vs == "-" or (hs, ds, gs) != ("-", "-", "-"):
                between.add(ps)
            else:
                pairs.setdefault(ps, set()).add(vs)
    return pairs, between


def compile_all(uam, out, keys, jobs):
    """<out>/dksh/<key>.dksh of each <out>/<key>.glsl, as o2n_shbuild.py
    compiles them. Returns the keys that did not compile."""
    os.makedirs(os.path.join(out, "dksh"), exist_ok=True)
    env = dict(os.environ)
    env.setdefault("UAM_RA_RETRIES", "16")
    prefix = ["setarch", "-R"] if shutil.which("setarch") else []

    def one(key):
        r = subprocess.run(prefix + [uam, "-s", "frag", "-o",
                                     os.path.join(out, "dksh", key + ".dksh"),
                                     os.path.join(out, key + ".glsl")],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
        return r.returncode
    with ThreadPoolExecutor(jobs) as ex:
        return [k for k, rc in zip(keys, ex.map(one, keys)) if rc]


def main():
    ap = argparse.ArgumentParser(usage="o2n_inputs.py --profile <games folder> [--keys <file>] "
                                       "[--uam <o2n-uam> [-j N]] <programs.tsv> <out dir> "
                                       "<glsl dir> [...]")
    ap.add_argument("--profile", required=True)
    ap.add_argument("--keys")
    ap.add_argument("--uam")
    ap.add_argument("-j", type=int, default=os.cpu_count() or 1)
    ap.add_argument("programs")
    ap.add_argument("out")
    ap.add_argument("glsl", nargs="+")
    o = ap.parse_args()
    try:
        cam, kept = profile_camera(o.profile)
        pairs, between = programs(o.programs)
    except (OSError, ValueError) as e:
        sys.exit("o2n_inputs: %s" % e)
    if cam is None:
        sys.exit("o2n_inputs: the profile has no shader_camera line")
    keys = sorted(set(pairs) | between)
    if o.keys:
        with open(o.keys, encoding="utf-8") as f:
            keys = sorted({k.lower() for k in re.findall(r"\b[0-9a-fA-F]{16}\b", f.read())})
    os.makedirs(o.out, exist_ok=True)
    roles = Roles(pairs, between, cam, lambda vs: read_glsl(o.glsl, vs)[0], kept)
    done, before, after = [], 0, 0
    with open(os.path.join(o.out, "inputs.tsv"), "w", encoding="utf-8") as tsv:
        tsv.write("key\tbefore\tafter\twhy\n")
        for key in keys:
            text, folder = read_glsl(o.glsl, key)
            if text is None:
                continue
            b = a = len(components(text))
            why = ""
            try:
                new = reconstruct(text, roles.of(key), cam)
                a = len(components(new))
                with open(os.path.join(o.out, key + ".glsl"), "w", encoding="utf-8") as f:
                    f.write(new)
                res = os.path.join(folder, key + ".json")
                if os.path.isfile(res):
                    shutil.copyfile(res, os.path.join(o.out, key + ".json"))
                done.append(key)
            except Refused as e:
                why = str(e)
            before += b
            after += a
            tsv.write("%s\t%d\t%d\t%s\n" % (key, b, a, why))
    print("o2n_inputs: %d of %d pixel shaders changed, %d input components instead of %d" % (
        len(done), len(keys), after, before))
    bad = compile_all(o.uam, o.out, done, o.j) if o.uam else []
    if bad:
        sys.exit("o2n_inputs: %d did not compile: %s" % (len(bad), " ".join(bad[:8])))


if __name__ == "__main__":
    main()
