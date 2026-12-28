#!/usr/bin/env python3
"""Shrinks a game's menu pictures to the console's picture size ahead of time
and packs the changed files (pictures.pack, see include/o2n/romfs.h). The
runtime serves the pack's files in place of the RomFS's own, so the menus take
less memory: a title made for 1920x1080 and more holds pictures the 1280x720
picture cannot show in full.

What changes: ASTC, BC7, BC3 and RGBA8 textures of one level and one layer with
a side of at least --min texels, in the files --files names (a BNTX, or a SARC
archive with one, packed with zstd). Each is drawn smaller and encoded again:
ASTC in its own block size, BC7 and BC3 as ASTC 4x4; or it is only laid out
again where its layout wastes room. A picture gets the
texels the menus can show: the layouts in the archive (BFLYT) give the size it
is shown at in layout units, --units of them across the screen; one no layout
names counts as shown at its own size. A picture shown enlarged keeps as many
texels as it covers pixels, or all it has.

A pattern with a # names files inside a CRA archive (tools/shaders/o2n_cra.py):
"42#texture/nxt/*.ntex" in the archive 42. Their members are BNTX files and
SARC archives; all the layouts of those files count together. A new file takes
the start of the old one's place, zeros the rest, and a block between them
keeps the archive's checksum. The pack then says where in the archive
(o2n_romfs_pack.py puts it there; the runtime serves no such pack from the
card). The archive's file table is in the game's module: the modules folder
next to ROMFS (sdftp.py pull-modules).

In Koei Tecmo's archives (.fdata) the whole pictures change
(tools/host/o2n_g1t.py); the pack says where in the archives.

Mewgenics' Flash files (.pswf) hold pictures made for 1920x1080 and more:
o2n-astc draws them again and packs the files (tools/host/astc/pswf.h).

Shin'en's .tex files (tools/host/o2n_shntex.py) lose the levels wider than the
screen; their records get the new width and height.

In a BNTX the texture's width and height stay what they were, because menus measure
their panes by them. The size of the new data is in two unused words of the
texture's header (BRTI +0x40 and +0x44), which the game's profile patches into
the place that makes the texture.

--table names the game's resource size table (RESTBL): its entries for the
changed files get as much smaller as the files. The game takes a file's memory
by its entry, wherever it reads the file from, and its packs (SARC archives,
*.pack.zs) can hold the same file again: that copy changes too.

  o2n_pictures.py --files GLOB [--files GLOB]... [--table PATH] [--screen 1280x720]
                  [--units 1920] [--min 256] [--list] ROMFS WORK

writes WORK/pictures.pack (or --pack). Needs o2n-astc in external/bin
(scripts/build-astc.sh) or --astc, and Python 3.14, the backports.zstd package
or the zstd program.

A change of what comes out raises PICTURES_MADE or PICTURES_MADE_TABLE in
scripts/o2n_profile.py: the desktop app then makes older packs again.
"""
import argparse
import binascii
import fnmatch
import glob
import os
import shutil
import struct
import subprocess
import sys
import zlib
from concurrent.futures import ProcessPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, "tools", "shaders"), os.path.join(ROOT, "tools", "host")]
import o2n_cra  # noqa: E402
import o2n_shntex  # noqa: E402
from o2n_shextract import SHN_MAGIC, saved_modules, shn_blocks  # noqa: E402

MAGIC = b"O2NRFIL1"         # whole files
MAGIC_PLACES = b"O2NRFIL2"  # places in files
HEADER = 0x10
ENTRY = 0x118
ENTRY_PLACE = 0x130
PATH_MAX = 0x100
MAX_FILES = 1024
MAX_PLACES = 0x10000
CHECK = 0x1000          # bytes of the old data a place is known by

# BNTX format numbers of the ASTC block sizes.
ASTC = {0x2d: (4, 4), 0x2e: (5, 4), 0x2f: (5, 5), 0x30: (6, 5), 0x31: (6, 6), 0x32: (8, 5),
        0x33: (8, 6), 0x34: (8, 8), 0x35: (10, 5), 0x36: (10, 6), 0x37: (10, 8), 0x38: (10, 10),
        0x39: (12, 10), 0x3a: (12, 12)}
BC3, BC7, RGBA8 = 0x1c, 0x20, 0x0b
# The blocks of what can change, and o2n-astc's flag for it.
KINDS = {BC3: ((4, 4), 8), BC7: ((4, 4), 4), RGBA8: ((4, 1), 16)}
KINDS.update((k, (v, 0)) for k, v in ASTC.items())
FOR_BC = 0x2d  # the format BC3 and BC7 pictures get: as many bits a texel
UNORM, SRGB = 1, 6
RGBA = 0x05040302  # the channels in their own places
SIZE_AT = 0x40     # the new data's width and height in a BRTI
PAGE = 0x1000
WINDOW = 21        # log2 of the most a packed file's window may be


class Error(Exception):
    pass


def zstd_module():
    try:
        from compression import zstd  # Python 3.14
    except ImportError:
        try:
            from backports import zstd
        except ImportError:
            return None
    return zstd


def unpack(d, dictionary=None):
    zstd = zstd_module()
    if zstd:
        return zstd.decompress(d, zstd_dict=dictionary)
    else:
        return subprocess.run(["zstd", "-dcq"], input=d, capture_output=True, check=True).stdout


def pack(d, dictionary=None):
    """One zstd frame that names its content's size: the game takes its buffer by it.
    Its window, what unpacking looks back at, stays within the games' own files'.
    dictionary: the one the game unpacks it with (o2n_shextract.py zstd_dictionary)."""
    zstd, big = zstd_module(), len(d) > 1 << WINDOW
    if zstd:
        p = zstd.CompressionParameter
        return zstd.compress(d, options={p.compression_level: 19, **(
            {p.window_log: WINDOW} if big else {})},
            zstd_dict=dictionary.as_undigested_dict if dictionary else None)
    return subprocess.run(["zstd", "-19cq", "--no-check", "--stream-size=%d" % len(d)] + (
        ["--zstd=wlog=%d" % WINDOW] if big else []), input=d, capture_output=True, check=True).stdout


def text(d, at):
    return d[at:d.index(b"\0", at)].decode("utf-8")


# --- SARC -------------------------------------------------------------------------------


def sarc_files(d):
    """[(name, start, end)] of a SARC archive, start and end in d."""
    size, data = struct.unpack_from("<II", d, 8)
    if size != len(d) or d[0x14:0x18] != b"SFAT":
        raise Error("an unknown SARC layout")
    n, = struct.unpack_from("<H", d, 0x1a)
    names = 0x20 + n * 16
    if d[names:names + 4] != b"SFNT":
        raise Error("an unknown SARC layout")
    out = []
    for i in range(n):
        _, name, a, b = struct.unpack_from("<IIII", d, 0x20 + i * 16)
        out.append((text(d, names + 8 + (name & 0xffffff) * 4), data + a, data + b))
    return out


def sarc_put(d, new):
    """d with the files of new ({index: bytes}) in place of its own. Every file
    lies at the alignment it had."""
    files = sarc_files(d)
    data, = struct.unpack_from("<I", d, 0xc)
    out = bytearray(d[:data])
    for i in sorted(range(len(files)), key=lambda i: files[i][1]):
        _, a, b = files[i]
        align = min(a & -a, PAGE)
        out += bytes(-len(out) % align)
        at = len(out)
        body = new.get(i, d[a:b])
        out += body
        struct.pack_into("<II", out, 0x20 + i * 16 + 8, at - data, at - data + len(body))
    struct.pack_into("<I", out, 8, len(out))
    return bytes(out)


# --- BFLYT ------------------------------------------------------------------------------


PANES = (b"pan1", b"pic1", b"wnd1", b"prt1", b"txt1", b"bnd1", b"scr1", b"ali1")


def shown(d, best):
    """Adds what a layout shows to best: {texture name: (width, height)}, the
    layout units a whole texture covers, the most of any pane."""
    n, = struct.unpack_from("<H", d, 0x10)
    at, = struct.unpack_from("<H", d, 6)
    names, mats, scale, last = [], [], [(1.0, 1.0)], (1.0, 1.0)
    for _ in range(n):
        kind, size = d[at:at + 4], struct.unpack_from("<I", d, at + 4)[0]
        if kind in (b"txl1", b"mat1"):
            c, = struct.unpack_from("<H", d, at + 8)
            offs = struct.unpack_from("<%dI" % c, d, at + 12)
        if kind == b"txl1":
            names = [text(d, at + 12 + o) for o in offs]
        elif kind == b"mat1":
            for o in offs:
                m = at + o + 0x1c
                flags, floats, colours = struct.unpack_from("<IBB", d, m)
                p = m + 4 + ((2 + colours + 3) & ~3)
                p += sum(16 if floats >> j & 1 else 4 for j in range(colours))
                mats.append([struct.unpack_from("<H", d, p + 4 * j)[0] for j in range(flags & 3)])
        elif kind == b"pas1":
            scale.append(last)
        elif kind == b"pae1":
            scale.pop()
        elif kind in PANES:
            sx, sy, w, h = struct.unpack_from("<4f", d, at + 0x44)
            last = (scale[-1][0] * sx, scale[-1][1] * sy)
            if kind == b"pic1":
                m, coords = struct.unpack_from("<HB", d, at + 0x64)
                uv = struct.unpack_from("<8f", d, at + 0x68) if coords else (0, 0, 1, 1)
                du, dv = max(uv[0::2]) - min(uv[0::2]), max(uv[1::2]) - min(uv[1::2])
                w, h = abs(w * last[0]) / (du or 1), abs(h * last[1]) / (dv or 1)
                for t in mats[m]:
                    if t < len(names):
                        a = best.get(names[t], (0, 0))
                        best[names[t]] = (max(a[0], w), max(a[1], h))
        at += size


# --- BNTX -------------------------------------------------------------------------------


def block_height(rows):
    """log2 of the block height NVN gives a level of this many rows of texel blocks."""
    r = rows + rows // 2
    return 4 if r >= 128 else 3 if r >= 64 else 2 if r >= 32 else 1 if r >= 16 else 0


class Bntx:
    def __init__(self, d):
        self.d = d
        self.rlt, size = struct.unpack_from("<II", d, 0x18)
        n, table, self.brtd = struct.unpack_from("<IQQ", d, 0x24)
        self.data = self.brtd + 0x10
        self.size, = struct.unpack_from("<Q", d, self.brtd + 8)
        ok = (d[:8] == b"BNTX\0\0\0\0" and size == len(d) and self.data % PAGE == 0 and
              d[self.brtd:self.brtd + 4] == b"BRTD" and d[self.rlt:self.rlt + 4] == b"_RLT" and
              self.brtd + self.size == self.rlt)
        if ok:
            here, sections = struct.unpack_from("<II", d, self.rlt + 4)
            _, start, length, _, _ = struct.unpack_from("<QIIII", d, self.rlt + 0x10 + 24)
            ok = here == self.rlt and sections == 2 and (start, length) == (self.brtd, self.size)
        if not ok:
            raise Error("an unknown BNTX layout")
        self.at = struct.unpack_from("<%dQ" % n, d, table)
        self.tex = [self.header(t) for t in self.at]
        starts = sorted(t["off"] for t in self.tex)
        if any(a["off"] < self.data for a in self.tex) or len(set(starts)) != n:
            raise Error("an unknown BNTX layout")

    def header(self, t):
        d = self.d
        flags, dim = struct.unpack_from("<BB", d, t + 0x10)
        mips, = struct.unpack_from("<H", d, t + 0x16)
        fmt, _, w, h, depth, layers, bh = struct.unpack_from("<IIiiiiI", d, t + 0x1c)
        size, align, swizzle = struct.unpack_from("<III", d, t + 0x50)
        name, = struct.unpack_from("<Q", d, t + 0x60)
        length, = struct.unpack_from("<H", d, name)
        table, = struct.unpack_from("<Q", d, t + 0x70)
        off, = struct.unpack_from("<Q", d, table)
        kind = fmt >> 8 in KINDS and fmt & 0xff in (UNORM, SRGB)
        r = {"name": d[name + 2:name + 2 + length].decode("utf-8"), "w": w, "h": h, "fmt": fmt,
             "bh": bh, "size": size, "align": align, "swizzle": swizzle, "table": table,
             "off": off, "flat": False}
        if kind and flags & 1 and dim == 2 and mips == depth == layers == 1:
            bx, by = KINDS[fmt >> 8][0]
            rows = (h + by - 1) // by
            r["flat"] = (bh == block_height(rows) and size == level_size(w, h, bx, by, bh) and
                         not any(d[t + SIZE_AT:t + SIZE_AT + 8]))
        return r

    def put(self, new):
        """The file with the data of new ({index: (width, height, block height, bytes,
        format)})."""
        d = self.d
        out = bytearray(d[:self.data])
        for i in sorted(range(len(self.tex)), key=lambda i: self.tex[i]["off"]):
            t = self.tex[i]
            body = new[i][3] if i in new else d[t["off"]:t["off"] + t["size"]]
            out += bytes(-len(out) % max(t["align"], 0x200))
            struct.pack_into("<Q", out, t["table"], len(out))
            if i in new:
                w, h, bh, _, fmt = new[i]
                struct.pack_into("<I", out, self.at[i] + 0x1c, fmt)
                struct.pack_into("<I", out, self.at[i] + 0x34, bh)
                struct.pack_into("<II", out, self.at[i] + SIZE_AT, w, h)
                struct.pack_into("<I", out, self.at[i] + 0x50, len(body))
            out += body
        out += bytes(-len(out) % PAGE)
        size, rlt = len(out) - self.brtd, len(out)
        tail = bytearray(d[self.rlt:])
        struct.pack_into("<I", tail, 4, rlt)
        struct.pack_into("<I", tail, 0x10 + 24 + 12, size)
        struct.pack_into("<Q", out, self.brtd + 8, size)
        out += tail
        struct.pack_into("<II", out, 0x18, rlt, len(out))
        return bytes(out)


def best_height(w, h, bx, by):
    """The block height for new data: NVN's own rounds the height up by half and more at some
    sizes (the runtime takes any, from the texture's layout word). The largest one within a
    twelfth of the smallest data."""
    top = block_height((h + by - 1) // by)
    least = min(level_size(w, h, bx, by, g) for g in range(top + 1))
    return max(g for g in range(top + 1) if level_size(w, h, bx, by, g) <= least * 13 // 12)


def level_size(w, h, bx, by, bh):
    pitch, rows, tall = ((w + bx - 1) // bx * 16 + 63) // 64 * 64, (h + by - 1) // by, 8 << bh
    return pitch * ((rows + tall - 1) // tall * tall)


# --- a file -----------------------------------------------------------------------------


def new_size(t, units, o):
    """The texels a picture needs to look the same on the screen."""
    w, h = t["w"], t["h"]
    if units:
        # Menus also move and swell their panes: never under the picture's own scale of two
        # thirds of a unit a texel.
        k = max(units[0] / w, units[1] / h, 2 / 3)
    else:
        k = min(1.0, max(o.units / w, 2 / 3))
    k *= o.width / o.units
    if k > 0.9:
        return w, h
    return max(1, round(w * k)), max(1, round(h * k))


def picture_sizes(raw):
    """What the layouts of a SARC archive show: {texture name: (width, height)}."""
    units = {}
    if raw[:4] == b"SARC":
        for _, a, b in sarc_files(raw):
            if raw[a:a + 4] == b"FLYT":
                shown(raw[a:b], units)
    return units


def smaller(raw, o, units):
    """A BNTX file or a SARC archive with one, its pictures shrunk: (the new
    bytes, [(name, from, to, bytes less, dB)]), or (None, []) without any to
    shrink. units: picture_sizes."""
    inside = None
    if raw[:4] == b"SARC":
        files = sarc_files(raw)
        for i, (_, a, _) in enumerate(files):
            if raw[a:a + 4] == b"BNTX":
                if inside is not None:
                    raise Error("more than one BNTX in the archive")
                inside = i
        if inside is None:
            return None, []
        tex = Bntx(raw[files[inside][1]:files[inside][2]])
    else:
        tex = Bntx(raw)
    jobs, blob = [], b""
    for i, t in enumerate(tex.tex):
        if not t["flat"] or max(t["w"], t["h"]) < o.min:
            continue
        size = new_size(t, units.get(t["name"]), o)
        (bx, by), kind = KINDS[t["fmt"] >> 8]
        fmt = FOR_BC << 8 | t["fmt"] & 0xff if t["fmt"] >> 8 in (BC3, BC7) else t["fmt"]
        nx, ny = KINDS[fmt >> 8][0]
        bh = best_height(*size, nx, ny)
        if level_size(*size, nx, ny, bh) > t["size"] * 15 // 16:
            continue
        flags = (t["fmt"] & 0xff == SRGB) | (t["swizzle"] == RGBA) << 1 | kind | nx << 8 | ny << 16
        jobs.append((i, size, bh, fmt))
        blob += struct.pack("<10I", bx, by, t["w"], t["h"], t["bh"], *size, bh, flags, t["size"])
        blob += tex.d[t["off"]:t["off"] + t["size"]]
    if not jobs:
        return None, []
    r = subprocess.run([o.astc], input=struct.pack("<I", len(jobs)) + blob,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode:
        raise Error(r.stderr.decode("utf-8", "replace").strip() or "o2n-astc stopped")
    new, rows, at = {}, [], 0
    for i, size, bh, fmt in jobs:
        t = tex.tex[i]
        n, db = struct.unpack_from("<If", r.stdout, at)
        body = r.stdout[at + 8:at + 8 + n]
        at += 8 + n
        if n != level_size(*size, *KINDS[fmt >> 8][0], bh) or len(body) != n:
            raise Error("o2n-astc gave %s the wrong size" % t["name"])
        new[i] = (*size, bh, body, fmt)
        rows.append((t["name"], (t["w"], t["h"]), size, t["size"] - n, db))
    out = tex.put(new)
    if inside is not None:
        out = sarc_put(raw, {inside: out})
    check(raw, out, new)
    return out, rows


def flash(path, o):
    """shrink for one of Mewgenics' Flash files, which o2n-astc takes whole
    (tools/host/astc/pswf.h): o.units texels across the screen become o.width.
    The new bytes stay in a file of the work folder: its path."""
    out = os.path.join(o.work, path.replace("/", "_") + ".new")
    r = subprocess.run([o.astc, "--pswf", str(o.width), str(int(o.units)), str(o.min),
                        os.path.join(o.romfs, *path.split("/")), out], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE)
    if r.returncode:
        raise Error("%s: %s" % (path, r.stderr.decode("utf-8", "replace").strip() or
                                "o2n-astc stopped"))
    lines = [x.split() for x in r.stdout.decode().splitlines()]
    before, after = map(int, lines[0])
    rows = [("%s#%s" % (os.path.basename(path), n), (int(w), int(h)), (int(nw), int(nh)),
             int(less), float(db)) for n, w, h, nw, nh, less, db in lines[1:]]
    if rows and os.path.getsize(out) >= os.path.getsize(os.path.join(o.romfs, path)):
        os.remove(out)
        rows = []
    return path, out if rows else None, before, after if rows else before, rows


def shrink(args):
    """(path, the file's new bytes, its unpacked size before and after, [(name, from, to,
    bytes less, dB)]); no bytes for a file without such a picture."""
    path, o = args
    if path.endswith(".pswf"):
        return flash(path, o)
    with open(os.path.join(o.romfs, path), "rb") as f:
        raw = f.read()
    try:
        if raw[:4] == SHN_MAGIC:
            size = sum(map(len, shn_blocks(raw)))
            r = o2n_shntex.smaller(raw, o)
            if not r:
                return path, None, size, size, []
            out, less, (old, new, db) = r
            name = os.path.basename(path).split(".")[0]
            return path, out, size, size - less, [(name, old, new, less, db)]
        raw = unpack(raw)
        out, rows = smaller(raw, o, picture_sizes(raw))
        if out is None:
            return path, None, len(raw), len(raw), []
        z = pack(out)
        if unpack(z) != out:
            raise Error("the packed file does not unpack to itself")
        return path, z, len(raw), len(out), rows
    except (Error, struct.error, ValueError, IndexError) as e:
        raise Error("%s: %s" % (path, e))


# --- the games' packs -------------------------------------------------------------------


def find_packs(romfs):
    """The game's packs."""
    return sorted(os.path.relpath(os.path.join(folder, n), romfs).replace(os.sep, "/")
                  for folder, _, files in os.walk(romfs) for n in files if n.endswith(".pack.zs"))


def pack_names(args):
    """The names a pack of the game holds that are among names."""
    path, romfs, names = args
    try:
        with open(os.path.join(romfs, path), "rb") as f:
            return path, [n for n, _, _ in sarc_files(unpack(f.read())) if n in names]
    except (Error, struct.error, ValueError, IndexError) as e:
        raise Error("%s: %s" % (path, e))


def pack_again(path, romfs, names, files):
    """shrink for a pack that holds changed files (main's files; names says
    under which name each is) again: each gets its new bytes there too."""
    with open(os.path.join(romfs, path), "rb") as f:
        raw = f.read()
    raw, new = unpack(raw), {}
    held = sarc_files(raw)
    for i, (n, a, b) in enumerate(held):
        if n not in names:
            continue
        with open(os.path.join(romfs, names[n]), "rb") as f:
            if unpack(f.read()) != raw[a:b]:
                raise Error("%s: its %s is not the one outside" % (path, n))
        new[i] = unpack(files[names[n]][1])
    out = sarc_put(raw, new)
    for i, ((n, a, b), (m, c, d)) in enumerate(zip(held, sarc_files(out), strict=True)):
        if n != m or c % min(a & -a, PAGE) or out[c:d] != new.get(i, raw[a:b]):
            raise Error("%s: %s is not right in the new pack" % (path, n))
    z = pack(out)
    if unpack(z) != out:
        raise Error("%s: the packed file does not unpack to itself" % path)
    return z, len(raw), len(out), len(new)


# --- CRA archives -----------------------------------------------------------------------


def cra_index(romfs, path):
    """The files of the CRA archive path: o2n_cra.Index.files()."""
    with open(os.path.join(romfs, path), "rb") as f:
        if f.read(4) != o2n_cra.MAGIC:
            raise Error("%s is not a CRA archive" % path)
    for n in saved_modules(romfs, []):
        with open(n, "rb") as f:
            try:
                return o2n_cra.Index(f.read()).files()
            except o2n_cra.Error:
                continue
    raise Error("no module holds the file table of %s: start the game once on the console, then "
                "copy the modules it saved with scripts/sdftp.py pull-modules" % path)


def cra_find(romfs, globs):
    """[(archive, its file's entry)] of the patterns with a #."""
    out = []
    for path in sorted({g.split("#", 1)[0] for g in globs}):
        mine = [g.split("#", 1)[1] for g in globs if g.split("#", 1)[0] == path]
        out += [(path, e) for e in cra_index(romfs, path)
                if any(fnmatch.fnmatchcase(e[1], g) for g in mine)]
    return out


def cra_open(m):
    """A member of a CRA file, unpacked."""
    return o2n_cra.undo(m, unpack)


def cra_members(o, path, entry):
    """A CRA file's bytes and its members (None: not an archive of members)."""
    with open(os.path.join(o.romfs, path), "rb") as f:
        d = o2n_cra.read(f, entry)
    return d, o2n_cra.narc_members(d, entry[1]) if d[:4] == b"NARC" else None


def cra_sizes(args):
    """picture_sizes of a CRA file's members."""
    (path, entry), o = args
    units = {}
    try:
        for m in cra_members(o, path, entry)[1] or ():
            if m[:1] in (b"M", b"Z"):
                for name, size in picture_sizes(cra_open(m)).items():
                    have = units.get(name, (0, 0))
                    units[name] = (max(have[0], size[0]), max(have[1], size[1]))
    except (Error, o2n_cra.Error, struct.error, ValueError, IndexError) as e:
        raise Error("%s#%s: %s" % (path, entry[1], e))
    return units


def cra_shrink(args):
    """shrink for a CRA file: the bytes for the start of its place, scrambled,
    the checksum's block last; zeros are to follow."""
    (path, entry), o, units = args
    name, size = "%s#%s" % (path, entry[1]), entry[2]
    try:
        d, members = cra_members(o, path, entry)
        new, rows, was, now = {}, [], 0, 0
        for i, m in enumerate(members or ()):
            if m[:4] not in (b"MMMM", b"Z\0\0\0"):
                continue
            raw = cra_open(m)
            if raw[:4] not in (b"SARC", b"BNTX"):
                continue
            out, r = smaller(raw, o, units)
            was, now = was + len(raw), now + len(out if out else raw)
            if out:
                new[i] = o2n_cra.pack_member(out, pack, chunks=m[:4] == b"MMMM")
                if cra_open(new[i]) != out:
                    raise Error("the packed member does not unpack to itself")
                rows += r
        if not new:
            return name, None, was, was, []
        d = o2n_cra.narc_put(d, new)
        body = o2n_cra.shorter(entry, d, os.path.join(o.romfs, path))
        return (name, body, was, now, rows) if body else (name, None, was, was, [])
    except (Error, o2n_cra.Error, struct.error, ValueError, IndexError) as e:
        raise Error("%s: %s" % (name, e))


def check(old, new, changed):
    """The new file as the game will read it: every other byte of content is the old one's."""
    if old[:4] == b"SARC":
        a, b = sarc_files(old), sarc_files(new)
        for (n, p, q), (m, r, s) in zip(a, b, strict=True):
            if n != m or p % PAGE and (r % min(p & -p, PAGE)):
                raise Error("%s moved in the new archive" % n)
            if old[p:p + 4] == b"BNTX":
                check(old[p:q], new[r:s], changed)
            elif old[p:q] != new[r:s]:
                raise Error("%s changed in the new archive" % n)
        return
    a, b = Bntx(old), Bntx(new)
    for i, (t, u) in enumerate(zip(a.tex, b.tex, strict=True)):
        same = (all(t[k] == u[k] for k in ("name", "w", "h", "align", "swizzle")) and
                u["fmt"] == (changed[i][4] if i in changed else t["fmt"]))
        body = new[u["off"]:u["off"] + u["size"]]
        want = changed[i][3] if i in changed else old[t["off"]:t["off"] + t["size"]]
        if not same or body != want or u["off"] % 0x200:
            raise Error("%s is not right in the new file" % t["name"])


# --- the resource size table ------------------------------------------------------------


def table(d, less):
    """The RESTBL d with less[path] bytes off each path's entry."""
    if d[:6] != b"RESTBL":
        raise Error("not a RESTBL")
    ver, width, n, named = struct.unpack_from("<IIII", d, 6)
    if ver != 1 or len(d) != 22 + n * 8 + named * (width + 4):
        raise Error("an unknown RESTBL layout")
    out, at = bytearray(d), {}
    for i in range(n):
        at[struct.unpack_from("<I", d, 22 + i * 8)[0]] = 26 + i * 8
    for i in range(named):
        p = 22 + n * 8 + i * (width + 4)
        at[text(d, p)] = p + width
    for path, cut in less.items():
        p = at.get(path, at.get(binascii.crc32(path.encode())))
        if p is None:
            raise Error("%s is not in it" % path)
        size, = struct.unpack_from("<I", d, p)
        if size <= cut:
            raise Error("%s has %d bytes in it" % (path, size))
        struct.pack_into("<I", out, p, size - cut)
    return bytes(out)


# --- the pack ---------------------------------------------------------------------------


def write_pack(out, files):
    """files: {path: (the old file's size, the new file: its bytes or the name
    of a file with them, which is removed)}."""
    if len(files) > MAX_FILES:
        raise Error("more than %d files" % MAX_FILES)
    at = HEADER + ENTRY * len(files)
    head, body = bytearray(MAGIC + struct.pack("<II", len(files), ENTRY)), []
    for path in sorted(files, key=lambda p: p.encode()):
        name, (old, new) = path.encode(), files[path]
        size = os.path.getsize(new) if isinstance(new, str) else len(new)
        if not name or len(name) >= PATH_MAX:
            raise Error("bad path %r" % path)
        at += -at % 16
        head += name.ljust(PATH_MAX, b"\0") + struct.pack("<QQQ", old, size, at)
        body.append((at, new))
        at += size
    with open(out + ".tmp", "wb") as f:
        f.write(head)
        for at, new in body:
            f.seek(at)
            if isinstance(new, str):
                with open(new, "rb") as g:
                    shutil.copyfileobj(g, f, 1 << 20)
                os.remove(new)
            else:
                f.write(new)
    os.replace(out + ".tmp", out)


def write_places(out, romfs, places):
    """A pack of places in files: [(path, offset, the old data's length, the new
    data)]. What the new data leaves of the old length is to be zeros."""
    if len(places) > MAX_PLACES:
        raise Error("more than %d places" % MAX_PLACES)
    at = HEADER + ENTRY_PLACE * len(places)
    places = sorted(places, key=lambda p: (p[0].encode(), p[1]))
    with open(out + ".tmp", "wb") as f:
        f.write(MAGIC_PLACES + struct.pack("<II", len(places), ENTRY_PLACE))
        for path, off, old, new in places:
            name, file = path.encode(), os.path.join(romfs, path)
            if not name or len(name) >= PATH_MAX or len(new) > old:
                raise Error("a bad place in %r" % path)
            with open(file, "rb") as g:
                g.seek(off)
                seen = zlib.crc32(g.read(min(old, CHECK)))
            at += -at % 16
            f.write(name.ljust(PATH_MAX, b"\0") + struct.pack(
                "<6Q", os.path.getsize(file), off, old, seen, len(new), at))
            at += len(new)
        for _, _, _, new in places:
            f.write(bytes(-f.tell() % 16) + new)
    os.replace(out + ".tmp", out)


def entries(path):
    """A pack's (magic, [(path, the entry's numbers)])."""
    with open(path, "rb") as f:
        head = f.read(HEADER)
        kind = {MAGIC: (ENTRY, MAX_FILES), MAGIC_PLACES: (ENTRY_PLACE, MAX_PLACES)}.get(head[:8])
        if len(head) < HEADER or not kind:
            raise Error("%s is not a picture pack" % path)
        n, size = struct.unpack_from("<II", head, 8)
        if size != kind[0] or n > kind[1]:
            raise Error("%s: an unknown pack layout" % path)
        d = f.read(size * n)
        end = f.seek(0, os.SEEK_END)
    if len(d) < size * n:
        raise Error("%s is cut short" % path)
    out = []
    for i in range(0, size * n, size):
        numbers = struct.unpack_from("<%dQ" % ((size - PATH_MAX) // 8), d, i + PATH_MAX)
        if numbers[-1] + numbers[-2] > end:
            raise Error("%s is cut short" % path)
        out.append((d[i:i + PATH_MAX].split(b"\0", 1)[0].decode(), numbers))
    return head[:8], out


def read_pack(path):
    """A pack's whole files: [(path, the old file's size, the new one's, where
    it is in the pack)]."""
    magic, rows = entries(path)
    return [(name, *n) for name, n in rows] if magic == MAGIC else []


def read_places(path, romfs):
    """A pack's places in files: [(path, the file's size, offset, the old
    data's length, the new data's, where it is in the pack)], checked against
    romfs."""
    magic, rows = entries(path)
    out = []
    for name, (size, off, old, seen, new, at) in rows if magic == MAGIC_PLACES else ():
        file = os.path.join(romfs, *name.split("/"))
        good = os.path.isfile(file) and os.path.getsize(file) == size and new <= old
        if good:
            with open(file, "rb") as f:
                f.seek(off)
                good = zlib.crc32(f.read(min(old, CHECK))) == seen
        if not good:
            raise Error("%s was made from other game files (%s): make it again" % (path, name))
        out.append((name, size, off, old, new, at))
    return out


def find(romfs, globs):
    """The files of romfs the patterns name, a * in folders too."""
    out = set()
    for g in globs:
        for p in glob.glob(g, root_dir=romfs):
            p = p.replace(os.sep, "/")
            if fnmatch.fnmatchcase(p, g) and os.path.isfile(os.path.join(romfs, p)):
                out.add(p)
    return sorted(out)


def archives(o, paths):
    """main for Koei Tecmo's archives (tools/host/o2n_g1t.py)."""
    import o2n_g1t  # it needs this module
    try:
        jobs = o2n_g1t.jobs(o.romfs, paths)
        print("o2n_pictures: %d files" % len(paths), flush=True)
        places, rows = [], []
        with ProcessPoolExecutor(o.jobs) as ex:
            for i, got in enumerate(ex.map(o2n_g1t.work, [(j, o) for j in jobs])):
                places += [r[:4] for r in got]
                rows += [r[4] for r in got]
                print("[%d/%d] %s: %d pictures, %d KiB less" % (
                    i + 1, len(jobs), jobs[i][0], len(got), sum(r[4][3] for r in got) >> 10),
                    flush=True)
                if o.list:
                    for name, old, new, cut, db in (r[4] for r in got):
                        print("  %s %dx%d -> %dx%d, %d KiB less, %.1f dB" % (
                            name, *old, *new, cut >> 10, db))
    except (o2n_g1t.ph.Error, struct.error, ValueError, zlib.error) as e:
        raise Error(str(e))
    if not places:
        raise Error("no picture to shrink")
    os.makedirs(o.work, exist_ok=True)
    out = o.pack or os.path.join(o.work, "pictures.pack")
    write_places(out, o.romfs, places)
    print("%s: %d pictures, %d MiB less in memory if all were loaded, %d MiB less on the card; "
          "%d MiB" % (out, len(rows), sum(r[3] for r in rows) >> 20, sum(
              old - len(new) for _, _, old, new in places) >> 20, os.path.getsize(out) >> 20))
    print("the least alike: " + ", ".join("%s %.1f dB" % (r[0], r[4]) for r in sorted(
        rows, key=lambda r: r[4])[:5]))


def main():
    p = argparse.ArgumentParser(usage="%(prog)s --files GLOB [options] ROMFS WORK")
    p.add_argument("--files", action="append", required=True)
    p.add_argument("--table")
    p.add_argument("--screen", default="1280x720")
    p.add_argument("--units", type=int, default=1920)
    p.add_argument("--min", type=int, default=256)
    p.add_argument("--astc", default=os.path.join(ROOT, "external", "bin", "o2n-astc" + (
        ".exe" if os.name == "nt" else "")))
    p.add_argument("--jobs", type=int, default=4)
    p.add_argument("--pack")
    p.add_argument("--list", action="store_true")
    p.add_argument("romfs")
    p.add_argument("work")
    o = p.parse_args()
    o.width, o.height = map(int, o.screen.split("x"))
    if not os.path.isfile(o.astc):
        raise Error("%s is not there" % o.astc)
    inside = [g for g in o.files if "#" in g]
    if inside and (len(inside) < len(o.files) or o.table):
        raise Error("files in an archive go without others and without a table")
    paths = cra_find(o.romfs, inside) if inside else find(o.romfs, o.files)
    os.makedirs(o.work, exist_ok=True)
    if not inside and paths and all(p.endswith(".fdata") for p in paths):
        return archives(o, paths)
    packs = find_packs(o.romfs) if o.table else []
    total = len(paths) + bool(packs)
    print("o2n_pictures: %d files" % len(paths), flush=True)
    files, places, less, n, was, now, worst = {}, [], {}, 0, 0, 0, []
    with ProcessPoolExecutor(o.jobs) as ex:
        if inside:
            units = {}
            for part in ex.map(cra_sizes, [(q, o) for q in paths], chunksize=8):
                for name, size in part.items():
                    have = units.get(name, (0, 0))
                    units[name] = (max(have[0], size[0]), max(have[1], size[1]))
            done = ex.map(cra_shrink, [(q, o, units) for q in paths])
        else:
            done = ex.map(shrink, [(q, o) for q in paths])
        for i, (path, z, a, b, rows) in enumerate(done):
            print("[%d/%d] %s: %s" % (i + 1, total, path, "%d pictures, %d -> %d KiB" % (
                len(rows), a >> 10, b >> 10) if z else "as it is"), flush=True)
            if not z:
                continue
            if inside:
                archive, (_, _, size, off, _) = paths[i]
                places.append((archive, off, size // 16 * 16, z))
            else:
                files[path] = (os.path.getsize(os.path.join(o.romfs, path)), z)
            less[path[:-3] if path.endswith(".zs") else path] = a - b
            n, was, now = n + len(rows), was + a, now + b
            worst += [(r[4], path, r[0], r[1], r[2]) for r in rows]
            if o.list:
                for name, old, new, cut, db in rows:
                    print("  %s %dx%d -> %dx%d, %d KiB less, %.1f dB" % (
                        name, *old, *new, cut >> 10, db))
        if packs:
            names, again = {q.removesuffix(".zs"): q for q in files}, {}
            for path, held in ex.map(pack_names, [(q, o.romfs, frozenset(names)) for q in packs],
                                     chunksize=64):
                if not held:
                    continue
                z, a, b, held = pack_again(path, o.romfs, names, files)
                again[path] = (os.path.getsize(os.path.join(o.romfs, path)), z)
                less[path[:-3]] = a - b
                print("%s: %d of them again, %d -> %d KiB" % (path, held, a >> 10, b >> 10),
                      flush=True)
            files.update(again)
            print("[%d/%d] the game's packs: %d of %d changed" % (
                total, total, len(again), len(packs)), flush=True)
    if not files and not places:
        raise Error("no picture to shrink")
    if o.table:
        with open(os.path.join(o.romfs, o.table), "rb") as f:
            raw = f.read()
        files[o.table] = (len(raw), pack(table(unpack(raw), less)))
    os.makedirs(o.work, exist_ok=True)
    out = o.pack or os.path.join(o.work, "pictures.pack")
    if places:
        write_places(out, o.romfs, places)
        print("%d files in %s get %d MiB shorter" % (len(places), places[0][0], sum(
            old - len(new) for _, _, old, new in places) >> 20))
    else:
        write_pack(out, files)
    worst.sort()
    print("%s: %d pictures in %d files, %d -> %d MiB in memory if all were loaded; %d MiB" % (
        out, n, len(less), was >> 20, now >> 20, os.path.getsize(out) >> 20))
    print("the least alike: " + ", ".join("%s %.1f dB" % (w[2], w[0]) for w in worst[:5]))


if __name__ == "__main__":
    try:
        main()
    except (Error, OSError) as e:
        sys.exit("o2n_pictures: %s" % e)
