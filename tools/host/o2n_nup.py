#!/usr/bin/env python3
"""Writes a game dump packed as a NUP container (a .nup file, SPEC.md v1 of
https://github.com/a55uka/nup) back out as the dump folder it was packed
from, the layout the rest of Ounce2NX takes:

  OUT/updates/<version>/exefs/  romfs/   an update
  OUT/base/exefs/  romfs/                the base game
  OUT/dlc/<id>/<version>/romfs/          a DLC (add-on content)

One game package is written: the newest update (else the base game), or the
one --version names. An update without a RomFS of its own gets the base
game's, which it runs with. Without --only and --no-dlc, the DLC of that
program comes along (their IDs are the program's + 0x1000 + their index), each in its own
folder; a DLC update goes to its own version folder beside the DLC's, so
the newest version is there to pick. A DLC folder there already that was
not written from this container is left as it is, and a DLC that cannot be
written is named in the result; neither stops the game's.

A dump packed without a base folder is the base game to a NUP, also one with
an update in it. --as-version writes such a base game as that update; 'code'
lists the build of its modules, which tells what it is.

Every file is checked against the size and SHA-256 the container records
before it takes its name (it is written as NAME.o2n-part first). A run that
stopped part way goes on where it stopped when it is started again with the
same container and folder: OUT/.o2n-nup.json (outside the exefs and romfs
folders, so it is never copied to the console) records what was started. A
package folder that is there already and was not written from this
container is refused.

The table of contents is checked before anything is read through it (SPEC
section 6.1): its SHA-256, the bounds of every record, names that are no
paths, a folder tree without loops or shared folders. Metadata written with
type numbers one too low (some versions of the reference packer) is read
either way.

Raw and LZ4B files work with Python alone. The optional lz4.block module
speeds up LZ4B reads. Zstd files need Python's zstd module: compression.zstd (Python
3.14+) or backports.zstd. 'info' needs it only for a program ID that the
metadata does not carry.

  o2n_nup.py info FILE [--json]
  o2n_nup.py extract FILE OUT [--version N] [--title-id HEX]
                     [--only exefs|romfs] [--jobs N] [--resume] [--keys FILE] [--no-dlc] [--json]

Exits 0 when done, 1 on an error (its last line 'o2n_nup: error: CODE:
TEXT'), 2 on wrong usage. While extracting it prints 'o2n_nup: progress
DONE TOTAL' lines (bytes); with --json its last line is the result."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import errno
from pathlib import Path
import threading
from types import SimpleNamespace
import hashlib
import json
import mmap
import os
import stat
import tempfile
import re
import shutil
import struct
import sys
import time
import unicodedata

try:
    from compression import zstd
except ImportError:
    try:
        from backports import zstd
    except ImportError:
        zstd = None

try:
    from lz4 import block as lz4_block
except ImportError:
    lz4_block = None

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
import o2n_profile  # noqa: E402

SUPER = struct.Struct("<4sHHQQ32sQQII16s32s")  # 0x80
TOC = struct.Struct("<4sIQQQQQ")  # 0x30
PKG = struct.Struct("<QIIIIBBHIQI20x")  # 0x40
DIR = struct.Struct("<IIIIQ")  # 0x18
FILE = struct.Struct("<IIQQQ32sBBH12x")  # 0x50
TLV = struct.Struct("<HHI")
LZ4B_HDR = struct.Struct("<4sIII")
CODEC_RAW = 0
CODEC_ZSTD = 1
CODEC_LZ4B = 2
NO_DIR = 0xFFFFFFFF
BASE, UPDATE, ADDON, ADDON_UPDATE = 0, 1, 2, 3
KINDS = ("base", "update", "addon", "addon_update", "system")
STANDALONE = 1  # package flags bit 0: an update in a container with no base game
# Meta block types (SPEC section 5).
T_NPDM, T_NACP, T_ICON, T_DISPLAY, T_NAME, T_BUILD_ID = 1, 2, 3, 4, 5, 7
NACP_SIZE = 0x4000
ARTIFACTS = {b".listing"}  # dump-tool files (SPEC section 6.3): not game files
CODE_RE = re.compile(rb"rtld|main|sdk|subsdk[0-9]")  # the modules in an exefs
PART = ".o2n-part"
MARKER = ".o2n-nup.json"
CHUNK = 4 << 20
ROOM_MARGIN = 64 << 20


class Error(Exception):
    def __init__(self, code, text):
        super().__init__(text)
        self.code, self.text = code, text


def _lz4_decompress_block(src, expected_size):
    """Decode one raw LZ4 block, bounded by its recorded output size."""
    data = bytearray()
    pos = 0

    def length(value):
        nonlocal pos
        if value == 15:
            while True:
                if pos == len(src):
                    raise Error("bad_nup", "truncated LZ4 block length")
                extra = src[pos]
                pos += 1
                value += extra
                if extra != 255:
                    break
        return value

    while pos < len(src):
        token = src[pos]
        pos += 1
        literals = length(token >> 4)
        if pos + literals > len(src) or len(data) + literals > expected_size:
            raise Error("bad_nup", "LZ4 block literal length is out of bounds")
        data.extend(src[pos:pos + literals])
        pos += literals
        if pos == len(src):
            if len(data) != expected_size:
                raise Error("bad_nup", "LZ4 block does not match its size")
            return bytes(data)

        if pos + 2 > len(src):
            raise Error("bad_nup", "truncated LZ4 block match offset")
        distance = struct.unpack_from("<H", src, pos)[0]
        pos += 2
        if not 0 < distance <= len(data):
            raise Error("bad_nup", "LZ4 block match offset is out of bounds")
        match = length(token & 15) + 4
        if len(data) + match > expected_size:
            raise Error("bad_nup", "LZ4 block match length is out of bounds")
        # An overlapping match repeats the bytes before the write position.
        start = len(data) - distance
        seed = data[start:start + min(distance, match)]
        repeats, tail = divmod(match, len(seed))
        data.extend(seed * repeats)
        data.extend(seed[:tail])

    raise Error("bad_nup", "LZ4 block has no final literal sequence")


def mac_folded(name):
    """Two names are one to macOS when these are the same: it ignores case in
    every script, and whether an accent is a character of its own."""
    text = unicodedata.normalize("NFD", name.decode("utf-8", "surrogateescape"))
    return unicodedata.normalize("NFD", text.casefold())


def is_image(v):
    return v is not None and (v[:2] == b"\xff\xd8" or v[:4] == b"\x89PNG")


def is_npdm(v):
    return v is not None and v[:4] == b"META" and len(v) >= 0x80


def program_id(npdm):
    """The ACI0 program ID of an NPDM, or None."""
    if not is_npdm(npdm):
        return None
    off = struct.unpack_from("<I", npdm, 0x70)[0]
    if off + 0x18 > len(npdm) or npdm[off:off + 4] != b"ACI0":
        return None
    return struct.unpack_from("<Q", npdm, off + 0x10)[0]


def shifted(recs):
    """Whether a meta block uses type numbers one too low (NPDM as 0, icon
    as 2): the content decides where it can, else the markers of such a
    block (a type 0, or a build ID that is not 32 bytes)."""
    for test, at in ((is_image, T_ICON), (is_npdm, T_NPDM),
                     (lambda v: v is not None and len(v) == NACP_SIZE and not is_image(v),
                      T_NACP)):
        low, spec = test(recs.get(at - 1)), test(recs.get(at))
        if low != spec:
            return low
    bid = recs.get(T_BUILD_ID)
    return 0 in recs or (bid is not None and len(bid) != 32)


class Package:
    def __init__(self, nup, index, rec):
        (self.title_id, self.root, self.exefs, self.romfs, self.version, self.kind,
         self.flags, r1, r2, self.meta_off, self.meta_size) = rec
        self.nup, self.index = nup, index
        if self.kind >= len(KINDS):
            raise Error("bad_nup", "package %d is of an unknown kind %d" % (index, self.kind))
        if r1 or r2 or self.flags & ~STANDALONE:
            raise Error("bad_nup", "package %d has reserved fields set" % index)
        self._meta = None

    def meta(self):
        """{type: first payload} in SPEC numbering."""
        if self._meta is None:
            recs, b, p = {}, self.nup.mm[self.meta_off:self.meta_off + self.meta_size], 0
            while p + TLV.size <= len(b):
                t, _r, n = TLV.unpack_from(b, p)
                p += TLV.size
                if p + n > len(b):
                    raise Error("bad_nup", "package %d: a meta record runs past its block" %
                                self.index)
                recs.setdefault(t, bytes(b[p:p + n]))
                p += n
            self._meta = {t + 1: v for t, v in recs.items()} if shifted(recs) else recs
        return self._meta

    def text(self, t):
        v = self.meta().get(t)
        if v is None or is_image(v):
            return ""
        return v.decode("utf-8", "replace").strip("\0").strip()

    def npdm(self):
        """The package's NPDM: exefs/main.npdm, else the meta record."""
        i = self.nup.child(self.exefs, b"main.npdm") if self.exefs != NO_DIR else None
        if i is not None and (self.nup.files[i][5] != CODEC_ZSTD or zstd is not None):
            return self.nup.read(i)
        return self.meta().get(T_NPDM)

    def bytes(self):
        return sum(self.nup.tree_bytes(d) for d in (self.exefs, self.romfs) if d != NO_DIR)

    def empty(self):
        return self.nup.tree_bytes(self.root) == 0


class Nup:
    """A validated NUP container (SPEC section 6.1)."""

    def __init__(self, path):
        self.path = path
        try:
            with open(path, "rb") as f:
                self.mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        except ValueError:
            raise Error("bad_nup", "%s is empty" % path) from None
        except OSError as e:
            raise Error("no_file", "%s: %s" % (path, e.strerror or e)) from None
        try:
            self._read()
        except BaseException:
            self.close()
            raise

    def close(self):
        self.mm.close()

    def __enter__(self):
        return self

    def __exit__(self, *_a):
        self.close()

    def _read(self):
        mm = self.mm
        if len(mm) < SUPER.size or mm[:3] != b"NUP":
            raise Error("bad_nup", "%s is not a NUP file" % self.path)
        (magic, hsize, _hv, toc_off, toc_size, toc_sha, self.blob, fsize, npkg, flags,
         self.uuid, _res) = SUPER.unpack_from(mm)
        if magic[3] != 1:
            raise Error("bad_nup", "NUP format version %d; this reads version 1" % magic[3])
        if hsize < SUPER.size or toc_off != hsize or flags:
            raise Error("bad_nup", "unsupported NUP header")
        if fsize != len(mm):
            raise Error("bad_nup", "the file has %d bytes, its header says %d (copied only "
                        "in part?)" % (len(mm), fsize))
        if self.blob < toc_off + toc_size or self.blob % 16 or self.blob > fsize:
            raise Error("bad_nup", "the table of contents and the data overlap")
        toc = mm[toc_off:toc_off + toc_size]
        if hashlib.sha256(toc).digest() != toc_sha:
            raise Error("bad_nup", "the table of contents does not match its SHA-256 "
                        "(damaged file)")
        self.toc_sha = toc_sha.hex()
        tmagic, tpkg, nd, nf, pool_off, pool_size, _r = TOC.unpack_from(toc)
        need = TOC.size + tpkg * PKG.size + nd * DIR.size + nf * FILE.size
        if (tmagic != b"TOC\x01" or tpkg != npkg or not npkg or len(toc) < need or
                pool_off < need or pool_off + pool_size > len(toc) or (pool_off - need) % 4):
            raise Error("bad_nup", "malformed table of contents")
        pool = toc[pool_off:pool_off + pool_size]

        def name(o, n):
            if o + n > len(pool):
                raise Error("bad_nup", "a name lies outside the string pool")
            return pool[o:o + n]

        p = TOC.size
        self.packages = [Package(self, i, PKG.unpack_from(toc, p + i * PKG.size))
                         for i in range(npkg)]
        p += npkg * PKG.size
        self.ndirs = nd
        self.dirs = []  # (name, first child slot, child count)
        for _ in range(nd):
            o, n, first, count, _r = DIR.unpack_from(toc, p)
            p += DIR.size
            self.dirs.append((name(o, n), first, count))
        self.files = []  # (name, size, sha256, extent offset, extent size, codec)
        for _ in range(nf):
            o, n, size, eoff, esz, sha, codec, cflags, _r = FILE.unpack_from(toc, p)
            p += FILE.size
            nm = name(o, n)
            if codec not in (CODEC_RAW, CODEC_ZSTD, CODEC_LZ4B):
                raise Error("unsupported_codec", "%r uses codec %d; this reads raw, zstd and LZ4B" %
                            (nm, codec))
            if cflags:
                raise Error("unsupported_codec", "%r uses unsupported codec flags %d" % (nm, cflags))
            if size and (eoff < self.blob or eoff + esz > fsize or eoff % 16 or not esz or
                         (codec == CODEC_RAW and esz != size)):
                raise Error("bad_nup", "%r lies outside the file" % nm)
            if not size and (eoff or esz or codec):
                raise Error("bad_nup", "the empty file %r has data" % nm)
            self.files.append((nm, size, sha, eoff, esz, codec))
        self.slots = struct.unpack_from("<%dI" % ((pool_off - p) // 4), toc, p)
        for n, first, count in self.dirs:
            if first + count > len(self.slots):
                raise Error("bad_nup", "folder %r lies outside the table" % n)
        for k in self.packages:
            if (k.root >= nd or any(d != NO_DIR and d >= nd for d in (k.exefs, k.romfs)) or
                    (k.meta_size and k.meta_off + k.meta_size > fsize)):
                raise Error("bad_nup", "package %d lies outside the file" % k.index)
        self._tree()
        self._sizes = {}

    def _tree(self):
        """Every slot names a node; every name is a plain name, once per
        folder; each folder has at most one parent and none contains
        itself."""
        total = self.ndirs + len(self.files)
        parent = [-1] * self.ndirs
        fold = os.name == "nt" or sys.platform == "darwin"  # names that differ in case collide
        key_of = mac_folded if sys.platform == "darwin" else bytes.lower if fold else bytes
        for d, (dname, first, count) in enumerate(self.dirs):
            seen = set()
            for s in self.slots[first:first + count]:
                if s >= total:
                    raise Error("bad_nup", "folder %r names node %d, which is not there" %
                                (dname, s))
                nm = self.dirs[s][0] if s < self.ndirs else self.files[s - self.ndirs][0]
                if (not nm or nm in (b".", b"..") or b"/" in nm or b"\\" in nm or
                        b"\0" in nm):
                    raise Error("bad_nup", "%r in folder %r is not a plain name" % (nm, dname))
                key = key_of(nm)
                if key in seen:
                    raise Error("bad_nup", "folder %r holds %r twice%s" %
                                (dname, nm, " (as names that differ only in case, which "
                                 "this system's files do not tell apart)" if fold else ""))
                seen.add(key)
                if s < self.ndirs:
                    if parent[s] != -1 or s == d:
                        raise Error("bad_nup", "folder %r is reached twice (damaged file)" %
                                    self.dirs[s][0])
                    parent[s] = d
        for d in range(self.ndirs):  # a loop: a folder above itself
            seen, cur = set(), d
            while cur != -1:
                if cur in seen:
                    raise Error("bad_nup", "folder %r contains itself (damaged file)" %
                                self.dirs[d][0])
                seen.add(cur)
                cur = parent[cur]

    def children(self, d):
        """[(name, is folder, index)] of folder d, dump-tool files left out."""
        _n, first, count = self.dirs[d]
        out = []
        for s in self.slots[first:first + count]:
            if s < self.ndirs:
                out.append((self.dirs[s][0], True, s))
            elif self.files[s - self.ndirs][0] not in ARTIFACTS:
                out.append((self.files[s - self.ndirs][0], False, s - self.ndirs))
        return out

    def child(self, d, name):
        return next((i for n, isdir, i in self.children(d) if n == name and not isdir), None)

    def walk(self, d, prefix=()):
        """(path parts, file index) of every file under folder d."""
        stack = [(d, prefix)]
        while stack:
            cur, parts = stack.pop()
            for n, isdir, i in self.children(cur):
                if isdir:
                    stack.append((i, parts + (n,)))
                else:
                    yield parts + (n,), i

    def walk_dirs(self, d, prefix=()):
        """The path parts of every folder under folder d (empty ones too)."""
        stack = [(d, prefix)]
        while stack:
            cur, parts = stack.pop()
            for n, isdir, i in self.children(cur):
                if isdir:
                    yield parts + (n,)
                    stack.append((i, parts + (n,)))

    def tree_bytes(self, d):
        if d not in self._sizes:
            self._sizes[d] = sum(self.files[i][1] for _p, i in self.walk(d))
        return self._sizes[d]

    def _lz4b_blocks(self, start, stored, length, offset, end):
        if stored < LZ4B_HDR.size:
            raise Error("bad_nup", "truncated LZ4B header")
        magic, shift, count, flags = LZ4B_HDR.unpack_from(self.mm, start)
        if magic != b"LZ4B" or flags or not 1 <= shift <= 24:
            raise Error("bad_nup", "invalid LZ4B header")
        unit = 1 << shift
        table = start + LZ4B_HDR.size
        table_end = LZ4B_HDR.size + (count + 1) * 8
        if count != (length + unit - 1) // unit or table_end > stored:
            raise Error("bad_nup", "invalid LZ4B block count or table size")
        if (struct.unpack_from("<Q", self.mm, table)[0] != table_end or
                struct.unpack_from("<Q", self.mm, table + count * 8)[0] != stored):
            raise Error("bad_nup", "invalid LZ4B table endpoints")

        for b in range(offset >> shift, ((end - 1) >> shift) + 1):
            lo, hi = struct.unpack_from("<QQ", self.mm, table + b * 8)
            pos = b * unit
            expected = min(unit, length - pos)
            if not table_end <= lo < hi <= stored or hi - lo > expected:
                raise Error("bad_nup", "invalid LZ4B block offsets")
            block = self.mm[start + lo:start + hi]
            if hi - lo < expected:
                if lz4_block is None:
                    block = _lz4_decompress_block(block, expected)
                else:
                    try:
                        block = lz4_block.decompress(block, uncompressed_size=expected)
                    except (lz4_block.LZ4BlockError, ValueError) as exc:
                        raise Error("bad_nup", "invalid LZ4 block: %s" % exc) from None
                    if len(block) != expected:
                        raise Error("bad_nup", "wrong LZ4 output size")
            yield block[max(0, offset - pos):end - pos]

    def blocks(self, i, offset=0, size=None):
        name, length, sha, start, stored, codec = self.files[i]
        end = length if size is None else min(length, offset + size)
        if offset < 0 or (size is not None and size < 0):
            raise ValueError("negative read range")
        digest = hashlib.sha256() if offset == 0 and end == length and sha is not None else None
        pos = offset
        if codec == CODEC_LZ4B and end > offset:
            for block in self._lz4b_blocks(start, stored, length, offset, end):
                if digest:
                    digest.update(block)
                pos += len(block)
                yield block
        elif codec == CODEC_ZSTD and end > offset:
            if zstd is None:
                raise Error("no_zstd", "install backports.zstd or use Python 3.14")
            decoder = zstd.ZstdDecompressor()
            pos = 0
            cursor = start
            try:
                while not decoder.eof:
                    data = b""
                    if decoder.needs_input:
                        data = self.mm[cursor:min(cursor + CHUNK, start + stored)]
                        if not data:
                            raise Error("bad_nup", "truncated zstd stream")
                        cursor += len(data)
                    block = decoder.decompress(data, CHUNK)
                    if pos + len(block) > length:
                        raise Error("bad_nup", "oversized zstd stream")
                    if digest:
                        digest.update(block)
                    if pos + len(block) > offset:
                        yield block[max(0, offset - pos):end - pos]
                    pos += len(block)
                    if pos >= end and end < length:
                        return
            except (zstd.ZstdError, EOFError) as exc:
                raise Error("bad_nup", str(exc)) from None
        else:
            while pos < end:
                block = self.range_bytes(start + pos, min(CHUNK, end - pos))
                if not block:
                    raise Error("bad_nup", "short container read")
                if digest:
                    digest.update(block)
                pos += len(block)
                yield block
        if pos < end or (digest and digest.digest() != sha):
            raise Error("bad_nup", "%r does not match its size or SHA-256 (damaged file)" % name)

    def range_bytes(self, start, size):
        return self.mm[start:start + size]

    def copy(self, i, out, tick=None):
        n = 0
        for block in self.blocks(i):
            out.write(block)
            n += len(block)
            if tick:
                tick(n)
        return n

    def read(self, i):
        class Buf(bytearray):
            write = bytearray.extend
        b = Buf()
        self.copy(i, b)
        return bytes(b)

    # ---- what it holds ----

    def real(self):
        """The base and update packages that contain game files."""
        return [k for k in self.packages
                if k.kind in (BASE, UPDATE) and not k.empty()]

    def label(self):
        """(name, display version) from the metadata: the base game's, else
        the first package's."""
        k = next((k for k in self.packages if k.kind == BASE), self.packages[0])
        return k.text(T_NAME), k.text(T_DISPLAY)


def _decrypt(key, mode, data):
    try:
        from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
    except ImportError:
        raise Error("no_crypto", "encrypted NCA input requires cryptography") from None
    ctx = Cipher(algorithms.AES(key), getattr(modes, mode[0])(*mode[1:])).decryptor()
    return ctx.update(data) + ctx.finalize()


class Nca(Nup):
    """Standalone NCA3 RomFS, plaintext or standard AES-CTR with a key area."""

    def __init__(self, path, keys):
        self.keys = keys
        super().__init__(path)

    def _read(self):
        keys = {}
        if self.keys:
            for line in Path(self.keys).read_text(encoding="utf-8-sig").splitlines():
                name, sep, value = line.partition("=")
                if sep:
                    keys[name.strip().lower()] = value.split("#")[0].strip()

        def key(name, length=16):
            try:
                result = bytes.fromhex(keys.get(name, ""))
                if len(result) == length:
                    return result
            except ValueError:
                pass
            raise Error("bad_keys", "missing or invalid " + name)

        h = self.mm[:0xc00]
        if len(h) != 0xc00:
            raise Error("bad_nca", "short NCA header")
        if h[0x200:0x204] != b"NCA3":
            h = b"".join(_decrypt(key("header_key", 32), ("XTS", i.to_bytes(16, "big")),
                                   h[i * 512:(i + 1) * 512]) for i in range(6))
        if h[0x200:0x204] != b"NCA3":
            raise Error("bad_nca", "expected NCA3 header, check --keys")
        self.toc_sha = hashlib.sha256(h + struct.pack("<q", os.stat(self.path).st_mtime_ns)).hexdigest()
        for i in range(4):
            lo, hi = struct.unpack_from("<II", h, 0x240 + i * 16)
            fs = h[0x400 + 512 * i:0x600 + 512 * i]
            if hi and fs[2] == 0:
                break
        else:
            raise Error("no_romfs", "no RomFS section")
        if not 6 <= lo < hi <= len(self.mm) // 512 or any(fs[0x148:0x1a0]):
            raise Error("bad_nca", "invalid, sparse or compressed NCA section")
        self.ctr_key = None
        if fs[4] in (3, 5):
            if any(h[0x230:0x240]) or h[0x207] > 2:
                raise Error("bad_nca", "NCA requires a standard key area")
            gen = max(1, h[0x206], h[0x220]) - 1
            kind = ("application", "ocean", "system")[h[0x207]]
            kek = key(f"key_area_key_{kind}_{gen:02x}")
            self.ctr_key = _decrypt(kek, ("ECB",), h[0x320:0x330])
            self.counter = fs[0x140:0x148][::-1]
        elif fs[4] != 1:
            raise Error("bad_nca", "unsupported NCA section encryption or patch")
        start, length = 0, (hi - lo) * 512
        if fs[8:12] == b"IVFC":
            levels = struct.unpack_from("<I", fs, 0x14)[0]
            if not 2 <= levels <= 7:
                raise Error("bad_nca", "invalid IVFC levels")
            start, length = struct.unpack_from("<QQ", fs, 0x18 + (levels - 2) * 24)
        if length < 80 or start + length > (hi - lo) * 512:
            raise Error("bad_nca", "invalid RomFS bounds")
        self._index(lo * 512 + start, length)

    def range_bytes(self, start, size):
        if not self.ctr_key:
            return super().range_bytes(start, size)
        skip = start % 16
        iv = self.counter + (start // 16).to_bytes(8, "big")
        return _decrypt(self.ctr_key, ("CTR", iv), self.mm[start - skip:start + size])[skip:]

    def _index(self, base, length):
        header = struct.unpack("<10Q", self.range_bytes(base, 80))
        if header[0] != 80 or header[9] > length:
            raise Error("bad_nca", "invalid RomFS header, check keys")
        self.entries, self.folders, self.files = [], [], []
        seen, names = set(), set()
        pending = [(True, 0, ())]
        while pending:
            directory, pos, parent = pending.pop()
            if pos == 0xffffffff:
                continue
            table, size = header[3:5] if directory else header[7:9]
            fmt = "<6I" if directory else "<IIQQII"
            fixed = struct.calcsize(fmt)
            if (directory, pos) in seen or table + size > length or pos + fixed > size:
                raise Error("bad_nca", "invalid RomFS metadata link")
            seen.add((directory, pos))
            at = base + table + pos
            _, sibling, a, b, _, n = struct.unpack(fmt, self.range_bytes(at, fixed))
            if n >= 0x300 or pos + fixed + n > size:
                raise Error("bad_nca", "invalid RomFS name length")
            name = self.range_bytes(at + fixed, n)
            if directory and not pos:
                if name or sibling != 0xffffffff:
                    raise Error("bad_nca", "invalid RomFS root")
                path = ()
            else:
                if (name in (b"", b".", b"..") or any(c in name for c in b"/\\:\0")
                        or len(b"/".join(parent + (name,))) >= 0x300):
                    raise Error("bad_nca", "unsafe RomFS name")
                path = parent + (name,)
                label = os.path.normcase(b"/".join(path).decode())
                if label in names:
                    raise Error("bad_nca", "duplicate RomFS path")
                names.add(label)
                pending.append((directory, sibling, parent))
            if directory:
                self.folders.append((b"romfs",) + path)
                pending.extend(((True, a, path), (False, b, path)))
            else:
                if header[9] + a + b > length:
                    raise Error("bad_nca", "invalid RomFS extent")
                self.entries.append(((b"romfs",) + path, len(self.files)))
                self.files.append((name, b, None, base + header[9] + a, b, 0))


def container(path, keys=None):
    return Nca(path, keys) if Path(path).suffix.lower() == ".nca" else Nup(path)


class StreamingNupReader:
    """Context manager. iter_files yields relative POSIX names and byte counts."""

    def __init__(self, path, keys=None, version=None, title_id=None):
        self.archive = container(path, keys)
        try:
            self.package, base = pick(self.archive, version, title_id)
            files, dirs = plan(self.archive, self.package, base, "romfs")
            self.index = {b"/".join(p[1:]).decode(): i for p, i in files}
            self.dirs = [b"/".join(p[1:]).decode() for p in dirs]
        except BaseException:
            self.close()
            raise

    def close(self):
        self.archive.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def iter_files(self):
        for name, i in self.index.items():
            yield name, self.archive.files[i][1]

    def iter_bytes(self, path, offset=0, size=None):
        return self.archive.blocks(self.index[path.lstrip("/")], offset, size)

    def read(self, path, offset=0, size=None):
        return b"".join(self.iter_bytes(path, offset, size))


VirtualNupRomFS = StreamingNupReader


def pid_of(k):
    return program_id(k.npdm())


def pick(nup, version=None, title_id=None):
    """(package, base package or None) to write: the update of `version`
    (0: the base game), else the newest update, else the base game; of the
    program `title_id` when given."""
    if isinstance(nup, Nca):
        if version or title_id is not None:
            raise Error("usage", "a single NCA has no package selection")
        return SimpleNamespace(kind=BASE, version=0, exefs=NO_DIR), None
    real = nup.real()
    if title_id is None:
        # Several programs (a Switch 2 Edition also holds the Switch 1
        # program): the one Switch 2 program (IDs 04...), else name one.
        progs = {pid_of(k) for k in real} - {None}
        s2 = [p for p in progs if p >> 56 == 0x04]
        if len(progs) > 1:
            if len(s2) != 1:
                raise Error("several_programs", "this NUP holds several programs: name one "
                            "with --title-id (%s)" % ", ".join("%016x" % p for p in sorted(progs)))
            title_id = s2[0]
    if title_id is not None:
        mine = [k for k in real if pid_of(k) == title_id]
        loose = [k for k in real if k.kind == BASE and pid_of(k) is None]
        if not mine:
            name = nup.label()[0]
            raise Error("other_game", "this NUP holds another game" +
                        (" (%s)" % name if name else ""))
        real = mine + (loose if len(loose) == 1 else [])
    bases = [k for k in real if k.kind == BASE]
    updates = sorted((k for k in real if k.kind == UPDATE), key=lambda k: k.version)
    if len(bases) > 1:
        raise Error("bad_nup", "this NUP holds %d base games" % len(bases))
    if len({k.version for k in updates}) != len(updates):
        raise Error("bad_nup", "this NUP holds two updates of one version")
    base = bases[0] if bases else None
    name = nup.label()[0]
    this = "this NUP" + (" (%s)" % name if name else "")
    if version == 0:
        if not base:
            raise Error("no_package", "%s holds no base game, only %s" % (this, held(updates)))
        return base, None
    if version is not None:
        k = next((k for k in updates if k.version == version), None)
        if k is None:
            raise Error("no_package", "%s holds no update %d, only %s" %
                        (this, version, held(updates, base)))
        return k, base
    if updates:
        return updates[-1], base
    if base:
        return base, None
    raise Error("no_package", "%s holds no game files" % this)


def held(updates, base=None):
    parts = (["the base game"] if base else []) + ["update %d" % k.version for k in updates]
    return ", ".join(parts) if parts else "nothing else"


def target_of(k):
    if k.kind in (ADDON, ADDON_UPDATE):
        return "dlc/%016x/%d" % (k.title_id, k.version)
    return os.path.join("updates", str(k.version)) if k.kind == UPDATE else "base"


def addons(nup, k):
    """The DLC packages of k's program that hold a RomFS: one per ID and
    version (a DLC update over a DLC of the same version)."""
    pid = pid_of(k)
    want = (k.title_id if pid is None else pid) & ~0xfff | 0x1000
    found = {}
    for a in nup.packages:
        if (a.kind in (ADDON, ADDON_UPDATE) and a.title_id & ~0xfff == want and
                a.title_id & 0xfff and a.romfs != NO_DIR):
            have = found.get((a.title_id, a.version))
            if have is None or a.kind == ADDON_UPDATE:
                found[(a.title_id, a.version)] = a
    return [found[x] for x in sorted(found)]


def plan(nup, k, base, only=None):
    """([(path under the package folder, file index)], [folder paths]):
    what to write (an empty folder too: a game may list one)."""
    if isinstance(nup, Nca):
        if only == "exefs":
            raise Error("no_code", "NCA reader exposes RomFS only")
        return nup.entries, nup.folders
    out, dirs = [], []
    if only in (None, "exefs"):
        if k.exefs == NO_DIR or nup.child(k.exefs, b"main.npdm") is None:
            raise Error("no_code", "the %s has no exefs/main.npdm" % what(k))
        out += [((b"exefs",) + p, i) for p, i in nup.walk(k.exefs)]
        dirs += [(b"exefs",)] + [(b"exefs",) + p for p in nup.walk_dirs(k.exefs)]
    if only in (None, "romfs"):
        romfs = k.romfs if k.romfs != NO_DIR else base.romfs if base else NO_DIR
        if romfs == NO_DIR:
            raise Error("no_romfs", "the %s has no romfs, and no base game here has one" %
                        what(k))
        out += [((b"romfs",) + p, i) for p, i in nup.walk(romfs)]
        dirs += [(b"romfs",)] + [(b"romfs",) + p for p in nup.walk_dirs(romfs)]
    return out, dirs


def what(k):
    if k.kind in (ADDON, ADDON_UPDATE):
        return "DLC %d" % (k.title_id & 0xfff)
    return "update %d" % k.version if k.kind == UPDATE else "base game"


def say(text):
    print("o2n_nup: " + text, flush=True)


def gib(n):
    return "%.2f GiB" % (n / 2 ** 30)


def load_marker(out):
    try:
        with open(os.path.join(out, MARKER), encoding="utf-8") as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


def check_output_path(root, target):
    root = Path(root).absolute()
    parts = Path(target).absolute().relative_to(root).parts
    current = Path(root.anchor)
    for part in (*root.parts[1:], *parts):
        if part == '..':
            raise Error('bad_name', 'output outside extraction folder')
        current /= part
        try:
            info = current.lstat()
        except FileNotFoundError:
            continue
        if (stat.S_ISLNK(info.st_mode) or
                getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise Error('exists', '%s is a link or reparse point' % current)


def save_marker(out, d, name=MARKER):
    path = os.path.join(out, name)
    check_output_path(out, path)
    with tempfile.NamedTemporaryFile('w', dir=out, delete=False, encoding='utf-8') as f:
        json.dump(d, f, indent=1, sort_keys=True)
    try:
        os.replace(f.name, path)
    finally:
        Path(f.name).unlink(missing_ok=True)


def drop_parts(folder):
    for top, _dirs, names in os.walk(folder):
        for sub in _dirs:
            check_output_path(folder, os.path.join(top, sub))
        for n in names:
            if n.endswith(PART):
                os.remove(os.path.join(top, n))


def free_room(path):
    p = os.path.abspath(path)
    while not os.path.isdir(p):
        up = os.path.dirname(p)
        if up == p:
            break
        p = up
    return shutil.disk_usage(p).free


RESUME = ".o2n-nup-resume.json"
JOBS = min(4, os.cpu_count() or 1)


def tree_plan(nup, d, top):
    """plan()'s lists for folder d written as top."""
    return ([((top,) + p, i) for p, i in nup.walk(d)],
            [(top,)] + [(top,) + p for p in nup.walk_dirs(d)])


def base_code(nup):
    """The build of the base game's code: {"modules": {exefs file: its module
    ID in hex}, "nros": the SHA-256s its NRRs list, or None without one}."""
    k, _ = pick(nup, 0)
    modules, nros = {}, None
    for name, isdir, i in nup.children(k.exefs) if k.exefs != NO_DIR else ():
        if not isdir and CODE_RE.fullmatch(name):
            mod = o2n_profile.module_id_of(bytes(nup.read(i)[:0x60]))
            if mod is not None:
                modules[name.decode()] = mod.hex()
    for parts, i in nup.walk(k.romfs) if k.romfs != NO_DIR else ():
        if len(parts) == 2 and parts[0] == b".nrr" and nup.files[i][1] <= o2n_profile.NRR_MAX:
            table = o2n_profile.nrr_table(nup.read(i))
            if table is not None:
                nros = (nros or []) + table
    return {"modules": modules, "nros": nros}


def extract(nup, out, version=None, title_id=None, only=None, jobs=JOBS, resume=False, with_dlc=True, as_version=None):
    if jobs < 1:
        raise Error("usage", "--jobs must be positive")
    k, base = pick(nup, version, title_id)
    if as_version is not None and (k.kind != BASE or as_version <= 0):
        raise Error("usage", "--as-version takes an update's version, for the base game "
                    "(--version 0)")
    files, dirs = plan(nup, k, base, only)
    rel = target_of(k) if as_version is None else os.path.join("updates", str(as_version))
    folder = os.path.join(out, rel)
    ident = {"size": len(nup.mm), "toc_sha256": nup.toc_sha}
    for target in (folder, os.path.join(out, MARKER), os.path.join(out, RESUME)):
        check_output_path(out, target)
    marker = load_marker(out)
    started = set(marker.get("started", [])) if marker.get("nup") == ident else set()
    if os.path.lexists(folder) and rel not in started:
        raise Error("exists", "%s is there already and was not written from this NUP" %
                    folder)
    # (rel, package, files, folders): the game first, then its DLC.
    tasks, dlc = [(rel, k, files, dirs)], []
    for a in addons(nup, k) if only is None and with_dlc and not isinstance(nup, Nca) else []:
        arel = target_of(a)
        check_output_path(out, os.path.join(out, arel))
        if os.path.lexists(os.path.join(out, arel)) and arel not in started:
            say("%s: %s is there already and was not written from this NUP; left as it is" %
                (what(a), os.path.join(out, arel)))
            dlc.append(dlc_item(out, a, error="exists"))
            continue
        tasks.append((arel,) + (a,) + tree_plan(nup, a.romfs, b"romfs"))
    total = sum(nup.files[i][1] for j in tasks for _p, i in j[2])
    when = os.stat(nup.path).st_mtime_ns

    checkpoint = {"source": ident, "completed": {}}
    if resume and started:
        try:
            saved = json.loads((Path(out) / RESUME).read_bytes())
            if (isinstance(saved, dict) and saved.get("source") == ident
                    and isinstance(saved.get("completed"), dict)):
                checkpoint = saved
        except (ValueError, OSError):
            pass

    def done_already(top, parts, i):
        p = os.path.join(top, *(x.decode("utf-8", "surrogateescape") for x in parts))
        try:
            check_output_path(out, p)
            if os.path.getsize(p) != nup.files[i][1]:
                return False
            record = checkpoint["completed"].get(os.path.relpath(p, out))
            expected = nup.files[i][2]
            if expected:
                # The source TOC can recover a completed rename lost between checkpoints.
                record = {"size": nup.files[i][1], "sha256": expected.hex()}
            if not isinstance(record, dict) or record.get("size") != nup.files[i][1]:
                return False
            h = hashlib.sha256()
            with open(p, "rb") as src:
                for block in iter(lambda: src.read(CHUNK), b""):
                    h.update(block)
            if h.hexdigest() != record.get("sha256"):
                return False
            return os.path.relpath(p, out), record
        except OSError:
            return False

    if any(part.endswith(PART.encode()) or b":" in part
           for _rel, _a, jfiles, _dirs in tasks for parts, _ in jfiles for part in parts):
        raise Error("bad_name", "unsafe output name or reserved partial file suffix")
    left = 0
    pending_by_task = {}
    dirty = set()
    for jrel, _a, jfiles, _d in tasks:
        top = os.path.join(out, jrel)
        if jrel in started:
            for parts in [(), *_d]:
                d = os.path.join(top, *(x.decode("utf-8", "surrogateescape") for x in parts))
                check_output_path(out, d)
            drop_parts(top)
            # Overlap independent reads and hashes, bounding read buffers and
            # futures. Publish checkpoint entries only on the planning thread.
            pending = []
            with ThreadPoolExecutor(max_workers=min(jobs, 4)) as readers:
                for start in range(0, len(jfiles), 256):
                    batch = jfiles[start:start + 256]
                    checked = readers.map(lambda item: done_already(top, *item), batch)
                    for item, result in zip(batch, checked):
                        if not result:
                            pending.append(item)
                        elif resume:
                            path, record = result
                            checkpoint["completed"][path] = record
        else:
            pending = jfiles
        pending_by_task[jrel] = pending
        dirty.update(jrel + "/" + p[0].decode() for p, _i in pending)
        left += sum(nup.files[i][1] for _, i in pending)
    room = free_room(out)
    if left + ROOM_MARGIN > room:
        raise Error("no_room", "it needs %s in %s, %s is free" % (gib(left), out, gib(room)))
    os.makedirs(out, exist_ok=True)
    if not started >= {j[0] for j in tasks} or dirty.intersection(marker.get("done", [])):
        marker = {"nup": ident, "started": sorted(started | {j[0] for j in tasks}),
                  "done": [d for d in marker.get("done", []) if d not in dirty] if started else []}
        save_marker(out, marker)
    marker.setdefault("done", [])
    done, last, written = total - left, 0.0, 0
    lock = threading.Lock()

    def write(jrel, a, jfiles, jdirs):
        nonlocal done, last, written
        top = os.path.join(out, jrel)
        say("%s, %s: %d files, %s -> %s" % (os.path.basename(nup.path), what(a),
                                            len(jfiles), gib(sum(nup.files[i][1] for _, i in jfiles)), top))
        for parts in jdirs:
            d = os.path.join(top, *(x.decode("utf-8", "surrogateescape") for x in parts))
            check_output_path(out, d)
            if os.path.lexists(d) and (not os.path.isdir(d) or os.path.islink(d)):
                raise Error("exists", "%s is there and is no folder" % d)
            os.makedirs(d, exist_ok=True)
        pending = pending_by_task.pop(jrel)

        def unpack(item):
            nonlocal done, last, written
            parts, i = item
            path = os.path.join(top, *(x.decode("utf-8", "surrogateescape") for x in parts))
            check_output_path(out, path)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            digest = hashlib.sha256() if resume and nup.files[i][2] is None else None
            try:
                with open(path + PART, "xb") as f:
                    for block in nup.blocks(i):
                        f.write(block)
                        if digest:
                            digest.update(block)
                        with lock:
                            done += len(block)
                            now = time.monotonic()
                            if now - last >= 0.25:
                                say("progress %d %d" % (done, total))
                                last = now
                os.replace(path + PART, path)
                os.utime(path, ns=(when, when))
            except BaseException:
                Path(path + PART).unlink(missing_ok=True)
                raise
            with lock:
                written += 1
                if resume:
                    checkpoint["completed"][os.path.relpath(path, out)] = {
                        "size": nup.files[i][1],
                        "sha256": digest.hexdigest() if digest else nup.files[i][2].hex()}
                    if written == 1 or written % 2048 == 0:
                        save_marker(out, checkpoint, RESUME)

        try:
            with ThreadPoolExecutor(max_workers=jobs) as pool:
                for start in range(0, len(pending), 512):
                    for _ in pool.map(unpack, pending[start:start + 512]):
                        pass
        finally:
            if resume:
                save_marker(out, checkpoint, RESUME)
        for d in set(jrel + "/" + p[0].decode() for p, _i in jfiles):
            if d not in marker["done"]:
                marker["done"].append(d)
        marker["done"].sort()
        save_marker(out, marker)
        return len(pending)

    write(*tasks[0])
    for j in tasks[1:]:
        size, before = sum(nup.files[i][1] for _p, i in j[2]), done
        try:
            dlc.append(dlc_item(out, j[1], files=len(j[2]), written=write(*j), size=size))
        except (Error, OSError) as e:
            say("%s: not written: %s" % (what(j[1]), e))
            shutil.rmtree(os.path.join(out, j[0]), ignore_errors=True)
            done = before + size
            dlc.append(dlc_item(out, j[1], error="io"))
    dlc.sort(key=lambda d: (d["id"], d["version"]))
    say("progress %d %d" % (total, total))
    say("wrote %d of %d files, %s in all" % (written, sum(len(j[2]) for j in tasks),
                                             gib(total)))
    return {"folder": folder, "exefs": os.path.join(folder, "exefs"), "kind": KINDS[k.kind],
            "version": k.version if as_version is None else as_version,
            "files": len(files), "written": written,
            "bytes": sum(nup.files[i][1] for _p, i in files), "dlc": dlc}


def dlc_item(out, a, files=0, written=0, size=0, error=""):
    return {"id": "%016x" % a.title_id, "index": a.title_id & 0xfff, "version": a.version,
            "folder": os.path.join(out, target_of(a)), "files": files, "written": written,
            "bytes": size, "error": error}


def info(nup):
    name, display = nup.label()
    pk = []
    for k in nup.packages:
        pid = pid_of(k) if k.kind in (BASE, UPDATE) else None
        pk.append({"index": k.index, "kind": KINDS[k.kind], "title_id": "%016x" % k.title_id,
                   "program_id": "%016x" % pid if pid is not None else "",
                   "version": k.version, "standalone": bool(k.flags & STANDALONE),
                   "exefs": k.exefs != NO_DIR, "romfs": k.romfs != NO_DIR,
                   "bytes": k.bytes(), "empty": k.empty()})
    return {"name": name, "display_version": display, "size": len(nup.mm), "packages": pk,
            "zstd": zstd is not None}


def main(argv=None):
    ap = argparse.ArgumentParser(prog="o2n_nup.py", description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("info", help="what the NUP holds")
    a.add_argument("file")
    a.add_argument("--keys")
    a.add_argument("--json", action="store_true")
    a = sub.add_parser("code", help="the build of the base game's modules")
    a.add_argument("file")
    a.add_argument("--json", action="store_true")
    a = sub.add_parser("extract", help="write one package out as a dump folder")
    a.add_argument("file")
    a.add_argument("out")
    a.add_argument("--version", type=int, help="the update's version number; 0: the base game")
    a.add_argument("--title-id", help="the program's ID (16 hex digits)")
    a.add_argument("--as-version", type=int,
                   help="write the base game as this update, which is in it")
    a.add_argument("--only", choices=("exefs", "romfs"))
    a.add_argument("--no-dlc", action="store_true", help="write the game alone")
    a.add_argument("--json", action="store_true")
    a.add_argument("--jobs", type=int, default=JOBS)
    a.add_argument("--resume", action="store_true")
    a.add_argument("--keys")
    args = ap.parse_args(argv)
    try:
        tid = None
        if getattr(args, "title_id", None):
            try:
                tid = int(args.title_id, 16)
            except ValueError:
                raise Error("usage", "--title-id takes 16 hex digits") from None
        with container(args.file, getattr(args, "keys", None)) as nup:
            if args.cmd == "info":
                if isinstance(nup, Nca):
                    if args.json:
                        print(json.dumps({"files": len(nup.files)}))
                    else:
                        say("NCA RomFS: %d files" % len(nup.files))
                    return 0
                d = info(nup)
                if args.json:
                    print(json.dumps(d), flush=True)
                    return 0
                print("%s%s, %s" % (d["name"] or os.path.basename(args.file),
                                    " " + d["display_version"] if d["display_version"] else "",
                                    gib(d["size"])))
                for p in d["packages"]:
                    print("  %d %-12s %s%s%s%s%s" % (
                        p["index"], p["kind"] + (" %d" % p["version"] if p["kind"] == "update"
                                                 else ""),
                        p["program_id"] or p["title_id"], " exefs" if p["exefs"] else "",
                        " romfs" if p["romfs"] else "",
                        " (no files)" if p["empty"] else " " + gib(p["bytes"]),
                        " standalone" if p["standalone"] else ""))
                return 0
            if args.cmd == "code":
                d = base_code(nup)
                if args.json:
                    print(json.dumps(d), flush=True)
                    return 0
                for name in sorted(d["modules"]):
                    print("  %-8s %s" % (name, d["modules"][name]))
                for h in d["nros"] or []:
                    print("  %-8s %s" % ("nro", h))
                return 0
            r = extract(nup, args.out, args.version, tid, args.only, args.jobs, args.resume, not args.no_dlc,
                        args.as_version)
            if args.json:
                print(json.dumps(r), flush=True)
            return 0
    except ValueError as e:
        say("error: bad_container: %s" % e)
        return 1
    except Error as e:
        say("error: %s: %s" % (e.code, e.text))
        return 1
    except OSError as e:
        # A folder that cannot be written (a read-only drive) and a full
        # drive have their own codes: another folder helps there.
        code = ("no_write" if e.errno in (errno.EACCES, errno.EPERM, errno.EROFS) else
                "no_room" if e.errno in (errno.ENOSPC, getattr(errno, "EDQUOT", errno.ENOSPC))
                else "io")
        if code == "no_write" and e.filename:
            say("error: no_write: cannot write to %s" % e.filename)
        else:
            say("error: %s: %s%s" % (code, e.strerror or e, ": " + e.filename if e.filename
                                     else ""))
        return 1


if __name__ == "__main__":
    sys.exit(main())
