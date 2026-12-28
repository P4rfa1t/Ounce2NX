"""Builds a shader pack (include/o2n/nvn_pack.h) from translated shaders.

usage: python3 -I tools/host/o2n_shpack.py [--part-mib N] [--base PACK | --fix-pack] <out.pack> <dksh dir>:<meta dir> [...]
       python3 -I tools/host/o2n_shpack.py --sbuf-table <out.sbuf> <pack> <meta dir> [...]
       python3 -I tools/host/o2n_shpack.py --compress <pack> <out.pack>

Each input pair names a folder of DKSH modules (<key>.dksh, one program each,
as uam writes them) and a folder of the translator's resource files
(<key>.json: stage, cbufs, textures, images, sbufs). Keys are 16 hex digits.
When a key is in several inputs, the first input that has a valid module
wins, so list reruns first. --base PACK (it and its parts) adds every entry
of an existing pack whose key no input has, unchanged: a fix pack is updated
with a few rebuilt modules without the folders it was made from.

shaders.fix.pack beside a pack belongs to the pack writer: the runtime
searches it first, so one left from an earlier build would replace newer
entries. Writing a pack's parts removes it. With --fix-pack and the pack
already at <out.pack>, only the entries that differ from it (new or changed
modules) are written, to shaders.fix.pack beside it, and the parts are left
as they are: a copy to the card then sends that file alone. The fix pack is
made again from the inputs each time, so it holds every change since the
parts were written. The parts are written whole instead when a shader in
them is no longer built, when the changes come to more than a quarter of the
pack's bytes, or when the first queue's scratch would differ from a whole
pack's; with no change, the fix pack is removed. An <out.pack> that is
itself named shaders.fix.pack is written as any pack. shaders.uam.json beside
a pack names the uam that built it (o2n_shbuild.py writes it after the pack);
any write here removes it, since this tool does not know the uam.

Every entry is packed on its own (include/o2n/nvn_pack.h, O2N_PACK_MAGIC_Z):
the runtime reads and unpacks single shaders. Packs written before that hold
them as they are; every option here reads both. --compress writes such a pack
again as a compressed one, its later parts in the same file while they fit
in one, and leaves it as it is.

A pack larger than --part-mib (default 3584: below FAT32's 4 GiB file limit
and the format's 32-bit offsets) is written as several parts, each a complete
pack of consecutive keys: <out>, then <out without .pack>.1.pack, .2.pack, and
so on (O2N_PACK_PARTS in include/o2n/nvn_pack.h). Stale higher parts from an
earlier build are removed.

The pack holds code translated from a game's shaders: it is game data. Write
it outside the source tree and never commit it.

Binding rules (resource file -> pack):
  cbufs     {binding, slot}: slot is the hardware constant bank the shader
            reads, stored as it is. The runtime maps it: banks 3 and up are
            the game's uniform buffer slots (bank - 3), bank 1 the shader's
            own constants (the c1 segment of its code), bank 0 the driver's,
            bank 2 its texture handle tables.
  sbufs     {binding, slot, cb_slot, cb_offset}: the translator's slot only
            numbers a shader's storage buffers in order of first use; the
            game's slot is where the buffer's descriptor (16 bytes) is in
            bank 0: from word 196 for compute, from word 68 + 64 * s for
            graphics stage s (vertex 0, tess control 1, tess evaluation 2,
            geometry 3, fragment 4). The pack stores the game's slot.
            Inferred from the game's shaders and binds.
            cb_slot 255 (the translator's sentinel) offsets 0, 1, 2: raw
            global memory's pool table, write log and window, stored as
            slots 0x80, 0x81, 0x82; the runtime binds its own buffers there.
  textures  {binding, handle, array, cbuf_slot}: handle is a word offset into
            the driver constant buffer; combined texture slot r is at byte
            0x20 + 8r. Bindless textures (cbuf_slot >= 0) are not bound.
  images    same, image slot r at byte 0x120 + 8r.
  A texture whose handle is an image slot (TXQ on an image handle) is stored
  with slot 0x80 | r: the runtime binds that image's handle as the texture.
  A texture whose handle is made from other words of bank 2 (separate
  textures from byte 0x168, separate samplers from 0x568, a texture word
  alone) is stored as a bank 2 record {binding, kind, texture word offset,
  sampler word offset or ID} (include/o2n/nvn_pack.h O2nPackC2Tex). The
  game's whole texture and sampler pools (array of 4096 or more) need no
  binding: the runtime binds the pools themselves.

--sbuf-table: packs written before storage slots were mapped hold the
translator's order instead. This writes the corrections for such a pack
(include/o2n/nvn_pack.h, O2N_SBUF_NAME): for each entry with storage
buffers, the resource file whose pairs match the entry's gives the game's
slots; entries already right are left out. The runtime applies the table
when it loads a shader; a slot of 0xff leaves that binding unbound.
"""
import collections
import concurrent.futures
import hashlib
import json
import os
import struct
import sys
import time
import zlib

MAGIC = b"O2NSHPK1"  # include/o2n/nvn_pack.h O2N_PACK_MAGIC: entries as they are
MAGIC_Z = b"O2NSHPK2"  # O2N_PACK_MAGIC_Z: each entry packed
Z_GROUP = 32  # O2N_PACK_Z_GROUP: a scheduling word, then three instructions
Z_LEVEL = 6  # 9 takes twice as long for 0.1 % less
FIX_NAME = "shaders.fix.pack"  # include/o2n/nvn_pack.h O2N_PACK_FIX_NAME
# Which uam built the pack beside it: written by tools/shaders/o2n_shbuild.py
# after the pack, removed here whenever the pack or its fix pack changes.
RECORD_NAME = "shaders.uam.json"
FIX_SHARE = 4  # a fix pack holds at most 1/FIX_SHARE of the pack's bytes
DKSH_MAGIC = 0x48534B44
DK_STAGE = {"vs": 0, "hs": 1, "ds": 2, "gs": 3, "ps": 4, "cs": 5}
MAX_TEX, MAX_IMG, MAX_BUF = 32, 8, 16
TEX_FROM_IMAGE = 0x80  # include/o2n/nvn_pack.h O2N_PACK_TEX_FROM_IMAGE
PACK_GS_PASSTHROUGH = 0x01  # O2N_PACK_GS_PASSTHROUGH (entry flags)
# src/runtime/nvn_dk.c: the first queue's scratch per warp is the largest
# graphics need in the pack (O2nPackHeader.gfx_scratch, include/o2n/nvn_pack.h),
# aligned, at least the other queues' and at most QUEUE_SCRATCH_CEIL; a compute
# shader that needs more runs on the big-scratch queue, up to BIG_SCRATCH_MAX.
SMALL_SCRATCH, QUEUE_SCRATCH_CEIL, BIG_SCRATCH_MAX = 0x2000, 0x20000, 0x100000
SCRATCH_ALIGN = 0x200  # DK_PER_WARP_SCRATCH_MEM_ALIGNMENT
PACK_SCRATCH_SET = 0x80000000  # O2N_PACK_SCRATCH_SET


# Bank 2, the driver's texture handle tables (include/o2n/nvn_pack.h O2N_PACK_C2_*):
# one handle word every 8 bytes up to C2_END. Records: {binding, kind, tex, samp}.
C2_BANK, C2_END = 2, 0x968
C2_ALONE, C2_SAMP_IMM = 0, 3
POOL_ARRAY = 4096  # a texture or sampler array this long is the game's whole pool


def c2_texture(t):
    """(kind, texture word byte offset, sampler word byte offset or ID) of a texture whose
    handle is made from bank 2 words, or None. The translator's handle packs the two
    word offsets and the handle type (its TextureHandle.PackOffsets), and cbuf_slot the
    banks of the two words (PackSlots; below 0 both are the default bank, 2)."""
    cs, h = t.get("cbuf_slot", -1), t["handle"] & 0xFFFFFFFF
    o0, o1, kind = h & 0x3FFF, (h >> 14) & 0x3FFF, h >> 28
    if cs < 0:
        tb = sb = C2_BANK
    else:
        tb = cs & 0xFFFF
        sb = (cs >> 16) - 1 if cs >> 16 else tb
    if tb != C2_BANK or kind > C2_SAMP_IMM or 4 * o0 + 4 > C2_END:
        return None
    if kind == C2_ALONE:
        return kind, 4 * o0, 0
    if kind == C2_SAMP_IMM:
        return kind, 4 * o0, o1
    if sb != C2_BANK or 4 * o1 + 4 > C2_END:
        return None
    return kind, 4 * o0, 4 * o1


def slot_of(handle, base, limit):
    off = 4 * handle - base
    if off < 0 or off % 8:
        return None
    s = off // 8
    return s if s < limit else None


# Uniform pairs name the hardware constant bank (include/o2n/nvn_pack.h): 0 the
# driver's, 1 the shader's own constants, 2 the driver's texture handle tables,
# 3 + s the game's uniform slot s < 16, 24 the NVN2 push constants.
CBUF_BANKS = 3 + 16
CBUF_PUSH = 24  # NVN2 push constants (include/o2n/nvn_pack.h O2N_PACK_CBUF_PUSH)


def buffers(lst):
    """The {binding, bank} pairs the runtime can bind, and how many it cannot."""
    ok = [(c["binding"], c["slot"]) for c in lst
          if 0 <= c.get("binding", -1) < MAX_BUF
          and (0 <= c.get("slot", -1) < CBUF_BANKS or c.get("slot") == CBUF_PUSH)]
    return ok, len(lst) - len(ok)


SBUF_BASE = {"vs": 68, "hs": 132, "ds": 196, "gs": 260, "ps": 324, "cs": 196}  # words
# Compute's uniform buffer table, words 132.. (0x210 + 16 r, where the translator
# maps a Switch 2 compute shader's uniform entries): reads through it are uniform
# buffer r, bound as storage (include/o2n/nvn_pack.h O2N_PACK_SBUF_FROM_UBO).
UBO_TABLE_CS = 132
SBUF_FROM_UBO = 0x40
SBUF_RAW = 0x80  # + cb_offset of a cb_slot 255 entry (include/o2n/nvn_pack.h O2N_PACK_SBUF_POOLS)
SBUF_MAGIC = b"O2NSBUF1"


def sbuf_slot(stage, b):
    """The game's storage buffer slot of a translator sbuf entry (SBUF_FROM_UBO | r
    for a compute uniform slot read through global memory), or None."""
    if b.get("cb_slot", -1) == 255 and b.get("cb_offset", -1) in (0, 1, 2, 3):
        return SBUF_RAW + b["cb_offset"]
    if b.get("cb_slot", -1) != 0:
        return None
    o = b.get("cb_offset", -1)
    if stage == "cs" and UBO_TABLE_CS <= o < SBUF_BASE["cs"]:
        return SBUF_FROM_UBO | (o - UBO_TABLE_CS) // 4 if (o - UBO_TABLE_CS) % 4 == 0 else None
    off = o - SBUF_BASE[stage]
    if off < 0 or off % 4:
        return None
    s = off // 4
    return s if s < MAX_BUF else None


def storage(stage, lst):
    """The {binding, game slot} pairs the runtime can bind, and how many it cannot."""
    ok = []
    for b in lst:
        s = sbuf_slot(stage, b)
        if s is not None and 0 <= b.get("binding", -1) < MAX_BUF:
            ok.append((b["binding"], s))
    return ok, len(lst) - len(ok)


def scratch_of(dksh):
    """per_warp_scratch_sz of the module's program (deko3d dksh.h)."""
    po = struct.unpack_from("<I", dksh, 16)[0]
    return struct.unpack_from("<I", dksh, po + 20)[0] if po + 24 <= len(dksh) else 0


def entry(meta, dksh):
    """(pack entry, bindless textures/images skipped, other bindings dropped)."""
    st = DK_STAGE[meta["stage"]]
    cb, dropped_cb = buffers(meta.get("cbufs", []))
    sb, dropped_sb = storage(meta["stage"], meta.get("sbufs", []))
    dropped = dropped_cb + dropped_sb
    tx, im, c2, skipped = [], [], [], 0
    for t in meta.get("textures", []):
        if t.get("array", 1) >= POOL_ARRAY:
            continue
        bound = t.get("cbuf_slot", -1) < 0
        s = slot_of(t["handle"], 0x20, MAX_TEX) if bound else None
        if s is None:
            si = slot_of(t["handle"], 0x120, MAX_IMG) if bound else None
            if si is not None and t.get("array", 1) <= 1 and t["binding"] < MAX_TEX:
                tx.append((t["binding"], TEX_FROM_IMAGE | si))
                continue
            rec = c2_texture(t)
            n = max(1, t.get("array", 1))
            if rec and (n == 1 or rec[0] == C2_ALONE):
                kind, to, so = rec
                for i in range(n):
                    if t["binding"] + i < MAX_TEX and to + 8 * i + 4 <= C2_END:
                        c2.append((t["binding"] + i, kind, to + 8 * i, so))
                    else:
                        dropped += 1
                continue
            if bound:
                dropped += 1
            else:
                skipped += 1
            continue
        for i in range(max(1, t.get("array", 1))):
            if t["binding"] + i < MAX_TEX and s + i < MAX_TEX:
                tx.append((t["binding"] + i, s + i))
            else:
                dropped += 1
    for t in meta.get("images", []):
        if t.get("array", 1) >= POOL_ARRAY:
            continue
        bound = t.get("cbuf_slot", -1) < 0
        s = slot_of(t["handle"], 0x120, MAX_IMG) if bound else None
        if s is None or t["binding"] >= MAX_IMG:
            if bound:
                dropped += 1
            else:
                skipped += 1
            continue
        im.append((t["binding"], s))
    flags = PACK_GS_PASSTHROUGH if meta.get("gs_passthrough") else 0
    hdr = struct.pack("<7Bx", st, len(cb), len(tx), len(im), len(sb), flags, len(c2))
    pairs = b"".join(struct.pack("<2B", b, s) for b, s in cb + tx + im + sb)
    body = hdr + pairs + b"".join(struct.pack("<2B2H", *r) for r in c2)
    body += b"\0" * (-len(body) % 8)
    return body + dksh, skipped, dropped


def valid_dksh(d):
    if len(d) < 24:
        return False
    magic, hsize, csize, code, _po, count = struct.unpack_from("<6I", d)
    return magic == DKSH_MAGIC and hsize == 24 and count == 1 and code and csize + code <= len(d)


ROUND_BYTES = 64 << 20  # entries read before they are packed (read_shaders)
MAX_PARTS = 8  # include/o2n/nvn_pack.h O2N_PACK_PARTS
PART_BYTES = 3584 << 20  # below FAT32's 4 GiB file limit


def part_name(out, n):
    if n == 0:
        return out
    base = out[:-5] if out.endswith(".pack") else out
    return "%s.%d.pack" % (base, n)


def gfx_scratch(shaders):
    """The most scratch per warp any graphics module among them needs."""
    return max([s.scratch for s in shaders if s.stage != "cs"] or [0])


def queue_scratch(gfx):
    """The first queue's scratch per warp for a pack whose largest graphics
    module needs gfx (the runtime's pack_open)."""
    a = (gfx + SCRATCH_ALIGN - 1) & ~(SCRATCH_ALIGN - 1)
    return min(max(a, SMALL_SCRATCH), QUEUE_SCRATCH_CEIL)


def module_at(blob):
    """Where the DKSH module starts in a pack entry."""
    ncb, ntx, nim, nsb, _flags, nc2 = struct.unpack_from("<6B", blob, 1)
    return (8 + 2 * (ncb + ntx + nim + nsb) + 6 * nc2 + 7) & ~7


def z_order(b, back=False):
    """An entry with its code's scheduling words before the instructions
    (O2N_PACK_Z_GROUP), or with back, one in that order as it was."""
    at = module_at(b)
    code = at + struct.unpack_from("<I", b, at + 8)[0]
    n = (len(b) - code) // Z_GROUP
    if n <= 0:
        return b
    end = code + n * Z_GROUP
    src = memoryview(b[code:end]).cast("Q")
    out = bytearray(n * Z_GROUP)
    dst = memoryview(out).cast("Q")
    for i in range(3):
        if back:
            dst[i + 1::4] = src[n + i::3]
        else:
            dst[n + i::3] = src[i + 1::4]
    if back:
        dst[::4] = src[:n]
    else:
        dst[:n] = src[::4]
    return b"".join((b[:code], out, b[end:]))


def pack_entry(b):
    c = zlib.compressobj(Z_LEVEL, zlib.DEFLATED, -15)
    return c.compress(z_order(b)) + c.flush()


def unpack_entry(z, size):
    d = zlib.decompressobj(-15)
    b = d.decompress(z, size + 1)
    if len(b) != size or not d.eof:
        raise ValueError("a damaged entry")
    return z_order(b, back=True)


def in_threads(work, items, n=0):
    """work's results for items, in order, from n threads (0: one for each
    of the CPU's). zlib leaves the interpreter to other threads while it
    works; only a few results wait at a time."""
    n = n or os.cpu_count() or 2
    with concurrent.futures.ThreadPoolExecutor(n) as ex:
        todo = collections.deque()
        for i in items:
            todo.append(ex.submit(work, i))
            if len(todo) >= 8 * n:
                yield todo.popleft().result()
        while todo:
            yield todo.popleft().result()


class PackFile:
    """One pack file, compressed or not: its keys and entries. ValueError for
    a file that is none or is cut short."""

    def __init__(self, path):
        self.path = path
        self.f = open(path, "rb")
        head = self.f.read(16)
        if len(head) != 16 or head[:8] not in (MAGIC, MAGIC_Z):
            self.f.close()
            raise ValueError("%s: not a shader pack" % path)
        self.z = head[:8] == MAGIC_Z
        self.count, self.word = struct.unpack_from("<II", head, 8)
        n = self.count + self.z
        raw = self.f.read(16 * n)
        if len(raw) != 16 * n:
            self.f.close()
            raise ValueError("%s: cut short" % path)
        # (key, offset, size unpacked, bytes stored)
        rows = list(struct.iter_unpack("<QII", raw))
        self.index = [(k, off, size, rows[i + 1][1] - off if self.z else size)
                      for i, (k, off, size) in enumerate(rows[:self.count])]

    def __enter__(self):
        return self

    def __exit__(self, *_a):
        self.f.close()

    def stored(self, row):
        _key, off, _size, n = row
        self.f.seek(off)
        b = self.f.read(n)
        if len(b) != n:
            raise ValueError("%s: cut short" % self.path)
        return b

    def unpack(self, row, b):
        try:
            return unpack_entry(b, row[2]) if self.z else b
        except (ValueError, zlib.error, struct.error) as e:
            raise ValueError("%s: shader %016x: %s" % (self.path, row[0], e)) from None

    def entries(self):
        """(key, entry) of each, in the file's order."""
        if not self.z:
            for row in self.index:
                yield "%016x" % row[0], self.stored(row)
            return
        yield from in_threads(lambda x: ("%016x" % x[0][0], self.unpack(*x)),
                              ((row, self.stored(row)) for row in self.index))


def pack_files(path):
    """The pack at path and its later parts that are there."""
    files = [path] if os.path.exists(path) else []
    while files and len(files) < MAX_PARTS and os.path.exists(part_name(path, len(files))):
        files.append(part_name(path, len(files)))
    return files


def write_part(path, keys, sizes, packed, scratch):
    """Writes one compressed pack file: the packed entries of keys, sizes
    unpacked, scratch the most any graphics module among them needs."""
    off = 16 + 16 * (len(keys) + 1)
    index = []
    for k, size, z in zip(keys, sizes, packed):
        index.append(struct.pack("<QII", int(k, 16), off, size))
        off += len(z)
        if off >= 1 << 32:
            sys.exit("pack part over 4 GiB")
    index.append(struct.pack("<QII", (1 << 64) - 1, off, 0))
    chunks = [MAGIC_Z + struct.pack("<II", len(keys), PACK_SCRATCH_SET | scratch),
              b"".join(index)] + packed
    if not same_file(path, chunks, off):
        with open(path + ".tmp", "wb") as f:
            for c in chunks:
                f.write(c)
        os.replace(path + ".tmp", path)
    return off


def compress(paths, out, part_bytes=PART_BYTES):
    """Writes the pack files at paths (a pack and its later parts, in order)
    as one compressed pack at out, an entry at a time; what does not fit in
    part_bytes goes on in parts of its own. (Size before, the files
    written.)"""
    packs, tmps = [], []
    try:
        for p in paths:
            packs.append(PackFile(p))
        keys = [row[0] for p in packs for row in p.index]
        if any(a >= b for a, b in zip(keys, keys[1:])):
            raise ValueError("%s: its parts do not follow each other" % paths[0])
        word = 0
        if all(p.word & PACK_SCRATCH_SET for p in packs):
            word = max(p.word for p in packs)
        elif len(packs) > 1:
            word = PACK_SCRATCH_SET | max(
                p.word & ~PACK_SCRATCH_SET if p.word & PACK_SCRATCH_SET else
                max((scratch_of(entry_dksh(b)) for _k, b in p.entries() if b[0] != DK_STAGE["cs"]),
                    default=0) for p in packs)
        sizes = [row[2] for p in packs for row in p.index]
        packed = in_threads(pack_entry, (b for p in packs for _k, b in p.entries()))
        at, z = 0, next(packed, None)
        while z is not None:
            tmps.append(part_name(out, len(tmps)) + ".tmp")
            with open(tmps[-1], "wb") as f:
                # Room for the index of all the shaders left.
                off = 16 + 16 * (len(keys) - at + 1)
                f.seek(off)
                index = []
                while z is not None and (not index or off + len(z) <= part_bytes):
                    index.append(struct.pack("<QII", keys[at], off, sizes[at]))
                    f.write(z)
                    off += len(z)
                    at, z = at + 1, next(packed, None)
                f.seek(0)
                f.write(MAGIC_Z + struct.pack("<II", len(index), word) + b"".join(index) +
                        struct.pack("<QII", (1 << 64) - 1, off, 0))
        if not 0 < len(tmps) <= MAX_PARTS:
            raise ValueError("%s: %d parts needed, the runtime reads 1 to %d" % (
                paths[0], len(tmps), MAX_PARTS))
        before = sum(os.path.getsize(p) for p in paths)
        files = [t[:-4] for t in tmps]
        for t, name in zip(tmps, files):
            os.replace(t, name)
        for n in range(len(files), MAX_PARTS):  # of an earlier, larger pack
            if os.path.exists(part_name(out, n)):
                os.remove(part_name(out, n))
        return before, files
    finally:
        for p in packs:
            p.__exit__()
        for t in tmps:
            if os.path.exists(t):
                os.remove(t)


def same_file(path, chunks, size):
    """True if the file at path holds exactly the chunks (size bytes in all).
    Such a file is left as it is: its date stays, so a copy record that
    compares sizes and dates (tools/engine/o2n_engine.py) does not see a
    change."""
    try:
        if os.path.getsize(path) != size:
            return False
        with open(path, "rb") as f:
            for c in chunks:
                if f.read(len(c)) != c:
                    return False
        return True
    except OSError:
        return False


def pack_entries(path):
    """(key, stage name, cbufs, sbufs) of every entry with storage buffers in a
    pack and its later parts."""
    names = {v: k for k, v in DK_STAGE.items()}
    for p in pack_files(path):
        try:
            with PackFile(p) as f:
                for key, b in f.entries():
                    st, ncb, ntx, nim, nsb = struct.unpack_from("<5B", b)
                    if not nsb:
                        continue
                    at = 8 + 2 * (ncb + ntx + nim)
                    yield key, names[st], [tuple(b[i:i + 2]) for i in range(at, at + 2 * nsb, 2)]
        except ValueError as e:
            sys.exit(str(e))


def sbuf_table(out, pack, metas):
    """Writes the storage slot corrections for a pack (see --sbuf-table)."""
    rows, unmatched, right = [], 0, 0
    for key, stage, sb in pack_entries(pack):
        fix = None
        for m in metas:
            mp = os.path.join(m, key + ".json")
            if not os.path.exists(mp):
                continue
            meta = json.load(open(mp))
            lst = [b for b in meta.get("sbufs", []) if 0 <= b.get("binding", -1) < MAX_BUF and
                   0 <= b.get("slot", -1) < MAX_BUF]
            if sorted((b["binding"], b["slot"]) for b in lst) != sorted(sb):
                continue
            fix = []
            for b in lst:
                s = sbuf_slot(stage, b)
                fix.append((b["binding"], 0xFF if s is None else s))
            break
        if fix is None:
            unmatched += 1
        elif sorted(fix) == sorted(sb):
            right += 1
        else:
            rows.append((int(key, 16), sorted(fix)))
    rows.sort()
    with open(out + ".tmp", "wb") as f:
        f.write(SBUF_MAGIC + struct.pack("<II", len(rows), 0))
        for key, fix in rows:
            pairs = b"".join(struct.pack("<2B", b, s) for b, s in fix)
            f.write(struct.pack("<QB7x", key, len(fix)) + pairs + b"\0" * (32 - len(pairs)))
    os.replace(out + ".tmp", out)
    print("%s: %d correction(s); %d entr(ies) already right, %d without a matching resource "
          "file" % (out, len(rows), right, unmatched))


def read_pack(path):
    """({key: raw entry}, [header scratch word of each part]) of a pack and
    its later parts; ValueError when it is missing or not a pack."""
    out, words = {}, []
    files = pack_files(path)
    if not files:
        raise ValueError("%s: no such pack" % path)
    for p in files:
        with PackFile(p) as f:
            words.append(f.word)
            for key, b in f.entries():
                out.setdefault(key, b)
    return out, words


def base_entries(path):
    """{key: raw entry} of a pack and its later parts."""
    try:
        return read_pack(path)[0]
    except ValueError as e:
        sys.exit(str(e))


Shader = collections.namedtuple("Shader", "stage size scratch skipped dropped digest packed kept")


def digest(blob):
    return hashlib.sha1(blob).digest()


def read_files(places):
    """(resource file's bytes, module) of the first (module, resource file)
    of places that is there and valid, or None."""
    for dk, mp in places:
        try:
            with open(mp, "rb") as f:
                meta = f.read()
        except FileNotFoundError:
            continue
        with open(dk, "rb") as f:
            d = f.read()
        if valid_dksh(d):
            return meta, d
    return None


def read_shaders(keys, places, kept, pack):
    """{key: Shader} of the keys that have one: from its files, else its
    entry in kept, another pack's. With pack, packed holds the entry packed,
    else digest names its bytes. Only that stays in memory: a large game's
    entries take gigabytes. A line every 2 s says how far it is
    (tools/engine/o2n_engine.py PROGRESS)."""
    stages = {v: k for k, v in DK_STAGE.items()}

    def entries():
        # Windows' virus scanner looks at each file as it is opened: four at
        # once there. Elsewhere more threads only cost time.
        where = (places.get(k, ()) for k in keys)
        read = in_threads(read_files, where, 4) if os.name == "nt" else map(read_files, where)
        for k, files in zip(keys, read):
            if files:
                meta = json.loads(files[0])
                b, skipped, dropped = entry(meta, files[1])
                yield b, (meta["stage"], len(b), scratch_of(files[1]), skipped, dropped), False
            elif k in kept:
                b = kept[k]
                yield b, (stages.get(b[0], "?"), len(b), scratch_of(entry_dksh(b)), 0, 0), True
            else:
                yield None

    def finish(e):
        return e and Shader(*e[1], None if pack else digest(e[0]),
                            pack_entry(e[0]) if pack else None, e[2])

    def rounds():
        # Read, then packed, a round at a time: threads that pack while
        # others read wait for the interpreter most of the time.
        size, some = 0, []
        for e in entries():
            some.append(e)
            size += len(e[0]) if e else 0
            if size >= ROUND_BYTES:
                yield some
                size, some = 0, []
        yield some

    out, n, shown = {}, 0, time.monotonic()
    print("o2n_shpack: packed 0 of %d" % len(keys), flush=True)
    for some in rounds():
        for s in in_threads(finish, some):
            if s:
                out[keys[n]] = s
            n += 1
            now = time.monotonic()
            if n == len(keys) or now - shown >= 2:
                shown = now
                print("o2n_shpack: packed %d of %d" % (n, len(keys)), flush=True)
    return out


def fix_plan(out, keys, shaders):
    """The keys of the entries a fix pack beside the pack at out needs to
    hold (see --fix-pack), or why the parts are written whole instead. The
    pack is compared entry by entry as it is read: a large pack is not held
    in memory."""
    same, words = set(), []
    try:
        for p in pack_files(out):
            with PackFile(p) as f:
                if not f.z:
                    return "the pack there is not compressed"
                if not f.word & PACK_SCRATCH_SET:
                    return "the pack there was written before its scratch was recorded"
                words.append(f.word)
                for k, b in f.entries():
                    if k not in shaders:
                        return "a shader in the pack is no longer built (%s)" % k
                    if shaders[k].digest == digest(b):
                        same.add(k)
    except (OSError, ValueError) as e:
        return "the pack there cannot be read (%s)" % e
    if not words:
        return "no pack there"
    diff = [k for k in keys if k not in same]
    size = sum(24 + shaders[k].size for k in diff)
    total = sum(24 + shaders[k].size for k in keys)
    if size * FIX_SHARE > total:
        return "%d of %d shaders changed, %.1f of %.1f MiB: more than a quarter of the pack" % (
            len(diff), len(keys), size / 2**20, total / 2**20)
    before = max(w & ~PACK_SCRATCH_SET for w in words)
    fix = gfx_scratch(shaders[k] for k in diff)
    if queue_scratch(max(before, fix)) != queue_scratch(gfx_scratch(shaders.values())):
        return "the first queue's scratch would differ from a whole pack's"
    return diff


def remove_record(out):
    """Removes the uam record beside the pack at out (see RECORD_NAME)."""
    rec = os.path.join(os.path.dirname(os.path.abspath(out)), RECORD_NAME)
    if os.path.exists(rec):
        os.remove(rec)


def module_constants(head):
    """(offset in the module, size) of the constant data of the DKSH module
    at the start of `head` (its program's constbuf1, in the code section),
    None when head is too short to tell."""
    if len(head) < 24:
        return None
    control, _code, poff = struct.unpack_from("<3I", head, 8)
    if poff + 20 > len(head):
        return None
    off, size = struct.unpack_from("<2I", head, poff + 12)
    return control + off, size


def entries_with_zeros(path):
    """{key: True if its module has constant data and all of it is 0} of a
    pack and its later parts."""
    out = {}
    for p in pack_files(path):
        with PackFile(p) as f:
            for key, b in f.entries():
                at = module_at(b)
                off, size = module_constants(b[at:]) or (0, 0)
                data = b[at + off:at + off + size]
                out.setdefault(key, len(data) != 0 and not any(data))
    return out


def old_dfdy_count(pack):
    """How many shaders the runtime would load from the pack at `pack` (its
    fix pack first) whose module has constant data that is all 0. uam before
    the dFdy fix (tools/shaders/uam/changes.json, e015ad728c5b1a80) left 16
    such bytes in every shader that calls dFdy; the constant data of a later
    uam holds the shader's own constants, never 0. A pack without a uam
    record with such shaders needs them built again."""
    have = entries_with_zeros(pack)
    fix = os.path.join(os.path.dirname(os.path.abspath(pack)), FIX_NAME)
    if os.path.exists(fix):
        have.update(entries_with_zeros(fix))
    return sum(1 for v in have.values() if v)


def remove_fix(out, why):
    """Removes the fix pack beside the pack at out (see --fix-pack)."""
    fix = os.path.join(os.path.dirname(os.path.abspath(out)), FIX_NAME)
    if os.path.exists(fix):
        os.remove(fix)
        print("%s removed: %s" % (fix, why))


def entry_dksh(blob):
    """The DKSH module inside a pack entry."""
    return blob[module_at(blob):]


def split_pair(arg, nt=os.name == "nt"):
    """'<dksh dir>:<meta dir>' as its two folders. On Windows a drive's
    colon at the start (C:\\...) is not the one between them."""
    start = 2 if nt and len(arg) > 2 and arg[0].isalpha() and arg[1] == ":" and \
        arg[2] in "\\/" else 0
    i = arg.find(":", start)
    if i < 0:
        sys.exit("o2n_shpack: %s is not <dksh dir>:<meta dir>" % arg)
    return arg[:i], arg[i + 1:]


def main():
    args = sys.argv[1:]
    if args[:1] == ["--sbuf-table"]:
        if len(args) < 4:
            sys.exit(__doc__)
        sbuf_table(args[1], args[2], args[3:])
        return
    if args[:1] == ["--compress"]:
        if len(args) != 3 or os.path.abspath(args[1]) == os.path.abspath(args[2]):
            sys.exit(__doc__)
        try:
            before, files = compress(pack_files(args[1]) or args[1:2], args[2])
            print("%s: %.1f -> %.1f MiB" % (", ".join(files), before / 2**20,
                                            sum(os.path.getsize(p) for p in files) / 2**20))
        except (OSError, ValueError) as e:
            sys.exit(str(e))
        return
    part_bytes = PART_BYTES
    base = None
    fix_mode = False
    while args[:1] in (["--part-mib"], ["--base"], ["--fix-pack"]):
        if args[0] == "--fix-pack":
            fix_mode, args = True, args[1:]
            continue
        if len(args) < 2:
            break
        if args[0] == "--part-mib":
            part_bytes = int(args[1]) << 20
        else:
            base = args[1]
        args = args[2:]
    if len(args) < 2 or part_bytes <= 0 or (base and fix_mode):
        sys.exit(__doc__)
    out, pairs = args[0], args[1:]
    main_pack = os.path.basename(out) != FIX_NAME
    places = collections.defaultdict(list)  # key -> its files, the first input's first
    for p in pairs:
        dk, meta = split_pair(p)
        for name in os.listdir(dk):
            if name.endswith(".dksh") and len(name) == 16 + 5:
                places[name[:-5]].append((os.path.join(dk, name),
                                          os.path.join(meta, name[:-5] + ".json")))
    kept = base_entries(base) if base else {}
    keys = sorted(set(places) | set(kept), key=lambda k: int(k, 16))
    fixing = fix_mode and main_pack and os.path.exists(out)
    shaders = read_shaders(keys, places, kept, not fixing)
    keys = [k for k in keys if k in shaders]
    if not keys:
        sys.exit("no shaders")
    skipped = sum(s.skipped for s in shaders.values())
    dropped = sum(s.dropped for s in shaders.values())
    worst = max((shaders[k].scratch, k) for k in keys)
    queue = queue_scratch(gfx_scratch(shaders.values()))
    big, refused = [], []
    for k in keys:
        if shaders[k].scratch > queue:
            if shaders[k].stage == "cs" and shaders[k].scratch <= BIG_SCRATCH_MAX:
                big.append(k)
            else:
                refused.append(k)
    if main_pack:
        remove_record(out)
    if fixing:
        plan = fix_plan(out, keys, shaders)
        if isinstance(plan, list) and 16 + sum(24 + shaders[k].size for k in plan) > part_bytes:
            plan = "the changes do not fit in one file"
        if isinstance(plan, list):
            if not plan:
                print("%s: all %d shaders as they are in the pack" % (out, len(keys)))
                remove_fix(out, "no shader differs from the pack's")
                return
            fix = os.path.join(os.path.dirname(os.path.abspath(out)), FIX_NAME)
            shaders = read_shaders(plan, places, kept, True)
            fsize = write_part(fix, plan, [shaders[k].size for k in plan],
                               [shaders[k].packed for k in plan], gfx_scratch(shaders.values()))
            print("%s: %d of %d shaders differ from %s (%.1f MiB); its parts are left as they "
                  "are" % (fix, len(plan), len(keys), out, fsize / 2**20))
            if refused:
                print("%d shader(s) need more scratch than the runtime allows: refused at load "
                      "(%s)" % (len(refused), " ".join(refused)))
            return
        print("%s: the whole pack is written: %s" % (out, plan))
        shaders = read_shaders(keys, places, kept, True)
    # Consecutive keys per part; each part stays under part_bytes.
    parts, cur, size = [], [], 32
    for k in keys:
        need = 16 + len(shaders[k].packed)
        if cur and size + need > part_bytes:
            parts.append(cur)
            cur, size = [], 32
        cur.append(k)
        size += need
    parts.append(cur)
    if len(parts) > MAX_PARTS:
        sys.exit("%d parts needed; the runtime reads at most %d" % (len(parts), MAX_PARTS))
    off = 0
    for n, part in enumerate(parts):
        psize = write_part(part_name(out, n), part, [shaders[k].size for k in part],
                           [shaders[k].packed for k in part],
                           gfx_scratch(shaders[k] for k in part))
        off += psize
        if len(parts) > 1:
            print("%s: part %d, %d shaders, %.1f MiB" % (part_name(out, n), n, len(part),
                                                       psize / 2**20))
    for n in range(len(parts), MAX_PARTS):
        if os.path.exists(part_name(out, n)):
            os.remove(part_name(out, n))
    if main_pack:
        remove_fix(out, "the pack holds its shaders")
    by = collections.Counter(s.stage for s in shaders.values())
    print("%s: %d shaders (%s), %.1f MiB (%.1f unpacked); %d bindless texture/image binding(s) "
          "not bound" % (out, len(keys), ", ".join("%s %d" % kv for kv in sorted(by.items())),
                         off / 2**20, sum(s.size for s in shaders.values()) / 2**20, skipped))
    old = sum(s.kept for s in shaders.values())
    if old:
        print("%d shader(s) kept from %s, %d from the inputs" % (old, base, len(keys) - old))
    if dropped:
        print("%d binding(s) outside the runtime's slot ranges were dropped" % dropped)
    print("largest scratch per warp: 0x%x (%s)" % worst)
    print("the first queue's scratch: 0x%x per warp (%d MiB on 2 x 128 warps)" % (
        queue, queue * 256 >> 20))
    if big:
        print("%d compute shader(s) need more than 0x%x per warp: the runtime runs them on "
              "its big-scratch queue (%s)" % (len(big), queue, " ".join(big)))
    if refused:
        print("%d shader(s) need more scratch than the runtime allows: refused at load (%s)" % (
            len(refused), " ".join(refused)))


if __name__ == "__main__":
    main()
