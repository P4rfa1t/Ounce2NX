"""Builds a shader pack (include/o2n/nvn_pack.h) from translated shaders.

usage: python3 -I tools/host/o2n_shpack.py [--deflate] [--part-mib N] [--base PACK | --fix-pack] <out.pack> <dksh dir>:<meta dir> [...]
       python3 -I tools/host/o2n_shpack.py --sbuf-table <out.sbuf> <pack> <meta dir> [...]

       python3 -I tools/host/o2n_shpack.py --compress <pack> <out.pack>

All input packs may be raw, legacy LZ4 or deflate. New packs are raw by
default. --deflate writes upstream O2NSHPK2, and --compress repacks an
existing pack and its parts into that format.

Each input pair names a folder of DKSH modules (<key>.dksh, one program each,
as uam writes them) and a folder of the translator's resource files
(<key>.json: stage, cbufs, textures, images, sbufs). Keys are 16 hex digits.
When a key is in several inputs, the first input that has a valid module
wins, so list reruns first. --base PACK (it and its parts) adds every entry
of an existing pack whose key no input has, unchanged: a fix pack is updated
with a few rebuilt modules without the folders it was made from.

--swap-pack PACK KEY,KEY,... keeps those private replacements in the output
fix pack across full and incremental builds. Other old entries are discarded.

--push-buffers FILE adds compute push layouts from a profile JSON mapping
shader keys to [block, count]. These describe address and extent rows at
the start of the named compute push block.

--tiled-uploads FILE marks the compute copy-batch keys listed in FILE for
conversion of staged Switch 2 block-linear uploads.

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
            0x20 + 8r. Static texture and image bindings must resolve
            to runtime slots or bank 2 records. Unknown bindings abort packing.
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
import argparse
import collections
import concurrent.futures
import hashlib
import json
import os
import struct
import sys
import tempfile
import zlib
from pathlib import Path

MAGIC = b"O2NSHPK1"
MAGIC_Z = b"O2NSHPK2"  # shared by deflate and legacy LZ4
HEADER = struct.Struct("<8sII")
INDEX = struct.Struct("<QII")
SIZE = struct.Struct("<I")
END_KEY = (1 << 64) - 1
MAX_ENTRY = 64 << 20  # runtime limit for compressed and decoded entries
PART_BYTES = 3584 << 20
Z_GROUP, Z_LEVEL = 32, 6
RAW, LZ4, DEFLATE = "raw", "lz4", "deflate"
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
PACK_TILED_UPLOAD = 0x02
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
    if b.get("cb_slot", -1) == 255 and b.get("cb_offset", -1) in (0, 1, 2, 3, 4):
        return SBUF_RAW + b["cb_offset"]
    if b.get("cb_slot") != 0 or not isinstance(b.get("cb_offset"), int):
        return None
    o = b["cb_offset"]
    if stage == "cs" and UBO_TABLE_CS <= o < SBUF_BASE["cs"]:
        return SBUF_FROM_UBO | (o - UBO_TABLE_CS) // 4 if (o - UBO_TABLE_CS) % 4 == 0 else None
    off = o - SBUF_BASE[stage]
    if off < 0 or off % 4:
        return None
    s = off // 4
    return s if s < MAX_BUF else None


def storage(stage, lst, key="<unknown>"):
    """Every compiled SSBO must have a runtime binding, even for a patch pack."""
    ok = []
    for b in lst:
        s = sbuf_slot(stage, b)
        binding = b.get("binding")
        if s is None or not isinstance(binding, int) or not 0 <= binding < MAX_BUF:
            raise ValueError(f"shader {key} stage={stage}: unresolved SSBO binding={binding} "
                             f"cb_slot={b.get('cb_slot')} cb_offset={b.get('cb_offset')}. "
                             "Retranslate this shader before packing.")
        ok.append((binding, s))
    return ok


def scratch_of(dksh):
    """per_warp_scratch_sz of the module's program (deko3d dksh.h)."""
    po = struct.unpack_from("<I", dksh, 16)[0]
    return struct.unpack_from("<I", dksh, po + 20)[0] if po + 24 <= len(dksh) else 0


def unresolved(meta, resource):
    raise ValueError(f"shader {meta.get('key', '<unknown>')} stage={meta['stage']}: "
                     f"unresolved texture/image binding={resource.get('binding')} "
                     f"cb_slot={resource.get('cbuf_slot', -1)} handle={resource.get('handle')} "
                     f"array={resource.get('array', 1)}. Retranslate with native pool handles "
                     f"and check the static limits ({MAX_TEX} textures, {MAX_IMG} images).")


def static_resources(meta, kind, limit):
    for t in meta.get(kind, []):
        n = t.get("array", 1)
        if n >= POOL_ARRAY:
            continue  # The shader indexes the native descriptor pool itself.
        if n < 1 or not 0 <= t["binding"] <= limit - n:
            unresolved(meta, t)
        yield t, n


def entry(meta, dksh):
    """Return the packed entry and legacy skip counters. Static resources must resolve."""
    st = DK_STAGE[meta["stage"]]
    cb, dropped_cb = buffers(meta.get("cbufs", []))
    sb = storage(meta["stage"], meta.get("sbufs", []), meta.get("key", "<unknown>"))
    tx, im, c2 = [], [], []
    for t, n in static_resources(meta, "textures", MAX_TEX):
        bound = t.get("cbuf_slot", -1) < 0
        s = slot_of(t["handle"], 0x20, MAX_TEX) if bound else None
        if s is not None:
            if s + n > MAX_TEX:
                unresolved(meta, t)
            tx.extend((t["binding"] + i, s + i) for i in range(n))
            continue
        si = slot_of(t["handle"], 0x120, MAX_IMG) if bound else None
        if si is not None and n == 1:
            tx.append((t["binding"], TEX_FROM_IMAGE | si))
            continue
        rec = c2_texture(t)
        if not rec or (n > 1 and rec[0] != C2_ALONE):
            unresolved(meta, t)
        kind, to, so = rec
        if to + 8 * (n - 1) + 4 > C2_END:
            unresolved(meta, t)
        c2.extend((t["binding"] + i, kind, to + 8 * i, so) for i in range(n))
    for t, n in static_resources(meta, "images", MAX_IMG):
        s = slot_of(t["handle"], 0x120, MAX_IMG) if t.get("cbuf_slot", -1) < 0 else None
        if s is None or s + n > MAX_IMG:
            unresolved(meta, t)
        im.extend((t["binding"] + i, s + i) for i in range(n))
    flags = PACK_GS_PASSTHROUGH if meta.get("gs_passthrough") else 0
    if meta.get("tiled_upload"):
        if st != DK_STAGE["cs"] or not {3, 4} <= {bank for _, bank in cb}:
            raise ValueError("%s: tiled upload needs compute banks 3 and 4"
                             % meta.get("key", "<unknown>"))
        flags |= PACK_TILED_UPLOAD
    push = 0
    if "push_buffers" in meta:
        layout = meta["push_buffers"]
        valid_fields = isinstance(layout, list) and len(layout) == 2 and all(
            type(field) is int for field in layout
        )
        if (not valid_fields or not 0 <= layout[0] < 8 or not 1 <= layout[1] < 16
                or st != DK_STAGE["cs"] or not any(bank == 24 for _, bank in cb)):
            raise ValueError("%s: invalid compute push buffer layout" % meta.get("key", "<unknown>"))
        block, count = layout
        push = block << 4 | count
    hdr = struct.pack("<8B", st, len(cb), len(tx), len(im), len(sb), flags, len(c2), push)
    pairs = b"".join(struct.pack("<2B", b, s) for b, s in cb + tx + im + sb)
    body = hdr + pairs + b"".join(struct.pack("<2B2H", *r) for r in c2)
    body += b"\0" * (-len(body) % 8)
    return body + dksh, 0, dropped_cb


def valid_dksh(d):
    if len(d) < 24:
        return False
    magic, hsize, csize, code, _po, count = struct.unpack_from("<6I", d)
    return magic == DKSH_MAGIC and hsize == 24 and count == 1 and code and csize + code <= len(d)


MAX_PARTS = 8  # include/o2n/nvn_pack.h O2N_PACK_PARTS
MAX_ENTRIES = 1 << 20  # include/o2n/nvn_pack.h O2N_PACK_MAX
MAX_PART_BYTES = (1 << 32) - 1  # offsets in O2nPackIndex are 32-bit


def part_name(out, n):
    out = os.fspath(out)
    if n == 0:
        return out
    base = out[:-5] if out.endswith(".pack") else out
    return "%s.%d.pack" % (base, n)


IN_MEMORY_BYTES = 32 << 20


class StoredEntry:
    __slots__ = ("file", "offset", "size", "graphics")

    def __init__(self, file, blob, graphics=None):
        self.file = file
        self.offset = file.seek(0, os.SEEK_END)
        self.size = file.write(blob)
        self.graphics = gfx_scratch([blob]) if graphics is None else graphics

    def __len__(self):
        return self.size

    def read(self):
        self.file.seek(self.offset)
        data = self.file.read(self.size)
        if len(data) != self.size:
            raise OSError("short read from shader staging file")
        return data


def entry_bytes(blob):
    return blob.read() if isinstance(blob, StoredEntry) else blob


def gfx_scratch(blobs):
    """The most scratch per warp any graphics module among the entries needs."""
    return max((b.graphics if isinstance(b, StoredEntry) else
                (0 if b[0] == DK_STAGE["cs"] else scratch_of(entry_dksh(b))) for b in blobs), default=0)


def queue_scratch(gfx):
    """The first queue's scratch per warp for a pack whose largest graphics
    module needs gfx (the runtime's pack_open)."""
    a = (gfx + SCRATCH_ALIGN - 1) & ~(SCRATCH_ALIGN - 1)
    return min(max(a, SMALL_SCRATCH), QUEUE_SCRATCH_CEIL)


def module_at(blob):
    ncb, ntx, nim, nsb, _flags, nc2 = struct.unpack_from("<6B", blob, 1)
    return (8 + 2 * (ncb + ntx + nim + nsb) + 6 * nc2 + 7) & ~7


def z_order(blob, back=False):
    """Move each Maxwell bundle's scheduling word ahead of the instructions."""
    at = module_at(blob)
    code = at + struct.unpack_from("<I", blob, at + 8)[0]
    if not at + 24 <= code <= len(blob):
        raise ValueError("bad DKSH code offset")
    count = (len(blob) - code) // Z_GROUP
    if not count:
        return blob
    end = code + count * Z_GROUP
    src = memoryview(blob)[code:end].cast("Q")
    reordered = bytearray(end - code)
    dst = memoryview(reordered).cast("Q")
    if back:
        dst[::4] = src[:count]
        for i in range(3):
            dst[i + 1::4] = src[count + i::3]
    else:
        dst[:count] = src[::4]
        for i in range(3):
            dst[count + i::3] = src[i + 1::4]
    return b"".join((blob[:code], reordered, blob[end:]))


def pack_entry(blob):
    if not 0 < len(blob) <= MAX_ENTRY:
        raise ValueError("oversized shader entry")
    compressor = zlib.compressobj(Z_LEVEL, zlib.DEFLATED, -15)
    packed = compressor.compress(z_order(blob)) + compressor.flush()
    if len(packed) > MAX_ENTRY:
        raise ValueError("oversized compressed entry")
    return packed


def unpack_entry(packed, size):
    decoder = zlib.decompressobj(-15)
    blob = decoder.decompress(packed, size + 1)
    if len(blob) != size or not decoder.eof:
        raise ValueError("damaged deflate entry")
    return z_order(blob, back=True)


def lz4_decompress_block(src, expected_size):
    """Decode one raw LZ4 block, bounded by its recorded output size."""
    data = bytearray()
    pos = 0

    def length(value):
        nonlocal pos
        if value == 15:
            while True:
                if pos == len(src):
                    raise ValueError("truncated LZ4 block length")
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
            raise ValueError("LZ4 block literal length is out of bounds")
        data.extend(src[pos:pos + literals])
        pos += literals
        if pos == len(src):
            if len(data) != expected_size:
                raise ValueError("LZ4 block does not match its size")
            return bytes(data)

        if pos + 2 > len(src):
            raise ValueError("truncated LZ4 block match offset")
        distance = struct.unpack_from("<H", src, pos)[0]
        pos += 2
        if not 0 < distance <= len(data):
            raise ValueError("LZ4 block match offset is out of bounds")
        match = length(token & 15) + 4
        if len(data) + match > expected_size:
            raise ValueError("LZ4 block match length is out of bounds")
        # An overlapping match repeats the bytes before the write position.
        start = len(data) - distance
        seed = data[start:start + min(distance, match)]
        repeats, tail = divmod(match, len(seed))
        data.extend(seed * repeats)
        data.extend(seed[:tail])

    raise ValueError("LZ4 block has no final literal sequence")


def unpack_lz4(packed):
    size, = SIZE.unpack_from(packed)
    if not 0 < size <= MAX_ENTRY:
        raise ValueError("bad LZ4 decoded size")
    try:
        from lz4 import block
    except ImportError:
        return lz4_decompress_block(memoryview(packed)[SIZE.size:], size)
    try:
        data = block.decompress(packed)
    except block.LZ4BlockError as e:
        raise ValueError(str(e)) from e
    if len(data) != size:
        raise ValueError("damaged LZ4 entry")
    return data


def in_threads(work, items, n=0, *, weight=None):
    """Yield results in order, with bounded entry count and byte read-ahead."""
    n = n or min(8, os.cpu_count() or 2)
    with concurrent.futures.ThreadPoolExecutor(n) as ex:
        pending = collections.deque()
        used = 0
        for item in items:
            size = weight(item) if weight else 0
            while pending and (len(pending) >= 2 * n or used + size > IN_MEMORY_BYTES):
                future, reserved = pending.popleft()
                used -= reserved
                yield future.result()
            pending.append((ex.submit(work, item), size))
            used += size
        while pending:
            future, _reserved = pending.popleft()
            yield future.result()


def parse_index(stream, path, *, legacy_magic=None):
    end = stream.seek(0, os.SEEK_END)
    stream.seek(0)
    head = stream.read(HEADER.size)
    if len(head) != HEADER.size:
        raise ValueError("%s: short shader pack header" % path)
    magic, count, word = HEADER.unpack(head)
    if (magic not in (MAGIC, MAGIC_Z) or not 0 < count <= MAX_ENTRIES
            or (legacy_magic is not None and magic != legacy_magic)):
        raise ValueError("%s: invalid shader pack header" % path)
    data = stream.read(count * INDEX.size)
    if len(data) != count * INDEX.size:
        raise ValueError("%s: short shader pack index" % path)
    start = stream.tell()
    mode = RAW
    if magic == MAGIC_Z:
        mode = LZ4
        sentinel = stream.read(INDEX.size)
        if len(sentinel) == INDEX.size and INDEX.unpack(sentinel) == (END_KEY, end, 0):
            mode = DEFLATE
            start += INDEX.size
    rows = list(INDEX.iter_unpack(data))
    index = []
    previous = -1
    for i, (key, off, size) in enumerate(rows):
        stored = size
        if mode == DEFLATE:
            following = rows[i + 1][1] if i + 1 < count else end
            stored = following - off
            valid = key != END_KEY and 0 < stored <= MAX_ENTRY and 0 < size <= MAX_ENTRY
        elif mode == LZ4:
            valid = off % 8 == 0 and SIZE.size < stored <= MAX_ENTRY
            size = None  # the decoded size is in the block, not in its row
        else:
            valid = stored > 0
            if legacy_magic is not None:
                valid = valid and off % 8 == 0 and stored <= MAX_ENTRY
        if not valid or key <= previous or off < start or off + stored > end:
            raise ValueError("%s: bad shader index at row %d" % (path, i))
        index.append((key, off, size, stored))
        previous = key
    return word, mode, index


def read_span(stream, off, size):
    stream.seek(off)
    data = stream.read(size)
    if len(data) != size:
        raise ValueError("short shader read")
    return data


class PackFile:
    """Read one pack part. Index rows hold key, offset, decoded size and stored size.
    LZ4 rows have no decoded size in their index (it lives in the payload)."""

    def __init__(self, path):
        self.path = path
        self.f = open(path, "rb")
        try:
            self.word, self.mode, self.index = parse_index(self.f, path)
        except BaseException:
            self.f.close()
            raise
        self.count = len(self.index)
        self.z = self.mode == DEFLATE

    def __enter__(self):
        return self

    def __exit__(self, *_args):
        self.f.close()

    def stored(self, row):
        return read_span(self.f, row[1], row[3])

    def unpack(self, row, data):
        try:
            if self.mode == DEFLATE:
                return unpack_entry(data, row[2])
            if self.mode == LZ4:
                return unpack_lz4(data)
            return data
        except (ValueError, zlib.error, struct.error) as e:
            raise ValueError("%s: shader %016x: %s" % (self.path, row[0], e)) from e

    def read(self, row, prefix=None):
        if prefix is not None and self.mode == RAW:
            return read_span(self.f, row[1], min(row[3], prefix))
        blob = self.unpack(row, self.stored(row))
        return blob if prefix is None else blob[:prefix]

    def entries(self):
        for row in self.index:
            yield "%016x" % row[0], self.read(row)


def pack_files(path):
    files = []
    for n in range(MAX_PARTS):
        part = part_name(path, n)
        if not os.path.exists(part):
            break
        files.append(part)
    return files


def split_parts(blobs, part_bytes, *, mode=RAW):
    """Plan consecutive parts within the runtime's count and offset limits."""
    limit = min(part_bytes, MAX_PART_BYTES)
    start_size = HEADER.size + (INDEX.size if mode == DEFLATE else 0)
    parts, start, size = [], 0, start_size
    for i, blob in enumerate(blobs):
        need = INDEX.size + len(blob) + (7 if mode != DEFLATE else 0)
        if i > start and (i - start >= MAX_ENTRIES or size + need > limit):
            parts.append(range(start, i))
            start, size = i, start_size
        if size + need > limit:
            raise ValueError("a shader does not fit in one pack part")
        size += need
    if start < len(blobs):
        parts.append(range(start, len(blobs)))
    if len(parts) > MAX_PARTS:
        raise ValueError("%d parts needed; the runtime reads at most %d" % (len(parts), MAX_PARTS))
    return parts


def write_payloads(path, keys, blobs, word, *, mode, sizes=None, replace=True, verify=None):
    """Write one part from already encoded payloads; shared LZ4 blocks use one span."""
    path = os.fspath(path)
    count = len(keys)
    if not 0 < count <= MAX_ENTRIES or count != len(blobs) or (sizes is not None and count != len(sizes)):
        raise ValueError("shader pack entry count outside runtime limits")
    off = HEADER.size + INDEX.size * (count + (mode == DEFLATE))
    index, chunks, seen = bytearray(), [], {}
    previous = -1
    for i, (k, blob) in enumerate(zip(keys, blobs)):
        key = int(k, 16)
        if key <= previous or (mode == DEFLATE and key == END_KEY):
            raise ValueError("shader pack keys must be strictly increasing")
        previous = key
        if not len(blob) or (mode != RAW and len(blob) > MAX_ENTRY):
            raise ValueError("shader entry outside runtime limits")
        if mode == DEFLATE and (sizes is None or not 0 < sizes[i] <= MAX_ENTRY):
            raise ValueError("decoded shader entry outside runtime limits")
        span = seen.get(id(blob)) if mode == LZ4 else None
        if span is None:
            pad = -off % 8 if mode != DEFLATE else 0
            off += pad
            span = (off, sizes[i] if sizes is not None else len(blob))
            chunks.append((pad, blob))
            off += len(blob)
            if mode == LZ4:
                seen[id(blob)] = span
        if off > MAX_PART_BYTES:
            raise ValueError("pack part over 4 GiB")
        index.extend(INDEX.pack(key, *span))
    if mode == DEFLATE:
        index.extend(INDEX.pack(END_KEY, off, 0))

    def data():
        yield HEADER.pack(MAGIC if mode == RAW else MAGIC_Z, count, word)
        yield index
        for pad, blob in chunks:
            if pad:
                yield bytes(pad)
            yield entry_bytes(blob)

    if replace and same_file(path, data(), off):
        return off
    with tempfile.NamedTemporaryFile(dir=os.path.dirname(os.path.abspath(path)), delete=False) as f:
        temporary = f.name
        try:
            for chunk in data():
                f.write(chunk)
            f.close()
            if verify is not None:
                verify(temporary)
            if replace:
                os.replace(temporary, path)
            elif os.name == "nt":
                os.rename(temporary, path)  # Windows rename refuses an existing destination.
            else:
                # Link publishes atomically without overwriting an existing output.
                os.link(temporary, path)
        finally:
            f.close()
            if os.path.exists(temporary):
                os.unlink(temporary)
    return off


def deflate_blobs(blobs, staging):
    packed = in_threads(pack_entry, (entry_bytes(blob) for blob in blobs), weight=len)
    return [StoredEntry(staging, data, 0) for data in packed]


def write_part(path, keys, blobs, *, mode=RAW):
    if not 0 < len(keys) <= MAX_ENTRIES or len(keys) != len(blobs):
        raise ValueError("shader pack entry count outside runtime limits")
    word = PACK_SCRATCH_SET | gfx_scratch(blobs)
    if mode == DEFLATE:
        with tempfile.TemporaryFile() as staging:
            packed = deflate_blobs(blobs, staging)
            return write_payloads(path, keys, packed, word, mode=mode, sizes=list(map(len, blobs)))
    return write_payloads(path, keys, blobs, word, mode=mode)


def write_deflate_part(path, keys, sizes, packed, scratch):
    """Compatibility entry point for callers that already encoded their entries."""
    return write_payloads(path, keys, packed, PACK_SCRATCH_SET | scratch, mode=DEFLATE, sizes=sizes)


def remove_later_parts(out, count):
    for n in range(count, MAX_PARTS):
        name = part_name(out, n)
        if os.path.exists(name):
            os.remove(name)


def compress(paths, out, part_bytes=PART_BYTES):
    """Repack ordered parts into deflate, staging compressed entries on disk."""
    paths = list(paths)
    if not paths or part_bytes <= 0:
        raise ValueError("no shader packs or invalid part size")
    if any(os.path.abspath(p) == os.path.abspath(out) for p in paths):
        raise ValueError("source and output pack must differ")
    before = sum(os.path.getsize(p) for p in paths)
    keys, sizes, payloads, words = [], [], [], []
    with tempfile.TemporaryFile() as staging:
        for path in paths:
            with PackFile(path) as pack:
                word = pack.word

                def encode(item):
                    key, blob = item
                    graphics = gfx_scratch([blob]) if not pack.word & PACK_SCRATCH_SET and len(paths) > 1 else 0
                    return key, len(blob), pack_entry(blob), graphics

                for key, size, data, graphics in in_threads(encode, pack.entries(), weight=lambda item: len(item[1])):
                    if keys and key <= keys[-1]:
                        raise ValueError("%s: its parts do not follow each other" % paths[0])
                    keys.append(key)
                    sizes.append(size)
                    payloads.append(StoredEntry(staging, data, graphics))
                    if len(paths) > 1 and not pack.word & PACK_SCRATCH_SET:
                        word = max(word, graphics)
                words.append(word)
        word = words[0] if len(words) == 1 else PACK_SCRATCH_SET | max(w & ~PACK_SCRATCH_SET for w in words)
        parts = split_parts(payloads, part_bytes, mode=DEFLATE)
        files = []
        temporary = []
        try:
            for n, idx in enumerate(parts):
                name = part_name(out, n)
                with tempfile.NamedTemporaryFile(dir=os.path.dirname(os.path.abspath(name)), delete=False) as f:
                    temporary.append(f.name)
                write_payloads(temporary[-1], [keys[i] for i in idx], [payloads[i] for i in idx],
                               word, mode=DEFLATE, sizes=[sizes[i] for i in idx])
                files.append(name)
            for file, name in zip(temporary, files):
                os.replace(file, name)
            remove_later_parts(out, len(files))
        finally:
            for file in temporary:
                if os.path.exists(file):
                    os.unlink(file)
    return before, files


def entries(stream, magic):
    """Legacy compression helper: scratch word and stored-span index triples."""
    word, _mode, index = parse_index(stream, getattr(stream, "name", "pack"), legacy_magic=magic)
    return word, [(key, off, stored) for key, off, _size, stored in index]


def payload(stream, row):
    return read_span(stream, row[1], row[2])


def compress_lz4(source, output):
    """Legacy single-part LZ4 writer with shared blocks and verified round trips."""
    from lz4 import block

    source, output = Path(source), Path(output)
    if output.exists() or source.resolve() == output.resolve():
        raise FileExistsError(output)
    with PackFile(source) as src, tempfile.TemporaryFile() as staging:
        keys, blobs, seen = [], [], {}
        for row in src.index:
            if src.mode == RAW and (row[1] % 8 or row[3] > MAX_ENTRY):
                raise ValueError("invalid shader index")
            data = src.read(row)
            if not 32 <= len(data) <= MAX_ENTRY:
                raise ValueError("short or oversized module")
            digest = hashlib.sha256(data).digest()
            if digest not in seen:
                compressed = block.compress(data, mode="high_compression", compression=9, store_size=True)
                if len(compressed) > MAX_ENTRY:
                    raise ValueError("oversized compressed entry")
                seen[digest] = StoredEntry(staging, compressed, 0)
            keys.append("%016x" % row[0])
            blobs.append(seen[digest])

        def verify(path):
            with PackFile(path) as dst:
                if dst.word != src.word or dst.count != src.count:
                    raise ValueError("metadata mismatch")
                for old, new in zip(src.index, dst.index):
                    if old[0] != new[0] or src.read(old) != dst.read(new):
                        raise ValueError("shader round trip failed")

        write_payloads(output, keys, blobs, src.word, mode=LZ4, replace=False, verify=verify)
    return len(keys), len(seen)


def lz4_main():
    parser = argparse.ArgumentParser(description="Compress one shader pack part for legacy LZ4 deployment.")
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    total, unique = compress_lz4(args.source, args.output)
    print(f"{total} shaders verified, {unique} distinct blocks, {args.output.stat().st_size} bytes")


def same_file(path, chunks, size):
    """True if the file at path holds exactly the chunks (size bytes in all).
    Such a file is left as it is: its date stays, so a copy record that
    compares sizes and dates (tools/engine/o2n_engine.py) does not see a
    change."""
    try:
        with open(path, "rb") as f:
            return os.fstat(f.fileno()).st_size == size and all(f.read(len(c)) == c for c in chunks)
    except OSError:
        return False


def pack_entries(path):
    """(key, stage name, sbufs) of every entry with storage buffers in a
    pack and its later parts."""
    names = {v: k for k, v in DK_STAGE.items()}
    for p in pack_files(path):
        with PackFile(p) as f:
            for row in f.index:
                head = f.read(row, 8) if f.mode == RAW else f.read(row)
                st, ncb, ntx, nim, nsb = struct.unpack_from("<5B3x", head)
                if nsb:
                    at = 8 + 2 * (ncb + ntx + nim)
                    if f.mode == RAW:
                        head = f.read(row, at + 2 * nsb)
                    sb = list(struct.iter_unpack("<2B", head[at:at + 2 * nsb]))
                    yield "%016x" % row[0], names[st], sb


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
            fix = storage(stage, lst, key)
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


def read_pack(path, store=None, wanted=None):
    """({key: raw entry}, [header scratch word of each part]) of a pack and
    its later parts; ValueError when it is missing or not a pack."""
    out, words = {}, []
    files = pack_files(path)
    if not files:
        raise ValueError("%s: no such pack" % path)
    for part in files:
        with PackFile(part) as f:
            words.append(f.word)
            for row in f.index:
                name = "%016x" % row[0]
                if name in out or (wanted is not None and name not in wanted):
                    continue
                blob = f.read(row)
                out[name] = store(blob) if store else blob
    return out, words


def base_entries(path, store=None):
    """{key: raw entry} of a pack and its later parts."""
    try:
        return read_pack(path, store)[0]
    except ValueError as e:
        sys.exit(str(e))


def fix_plan(out, keys, blobs):
    """The indexes of the entries a fix pack beside the pack at out needs to
    hold (see --fix-pack), or why the parts are written whole instead. The
    pack is compared entry by entry as it is read: a large pack is not held
    in memory a second time."""
    at = {int(k, 16): i for i, k in enumerate(keys) if k == "%016x" % int(k, 16)}
    same, seen, words = set(), set(), []
    try:
        for part in pack_files(out):
            with PackFile(part) as f:
                if not f.word & PACK_SCRATCH_SET:
                    return "the pack there was written before its scratch was recorded"
                words.append(f.word)
                for row in f.index:
                    key, _off, size, _stored = row
                    if key in seen:
                        continue
                    seen.add(key)
                    i = at.get(key)
                    if i is None:
                        return "a shader in the pack is no longer built (%016x)" % key
                    if (size is None or len(blobs[i]) == size) and f.read(row) == entry_bytes(blobs[i]):
                        same.add(i)
    except (OSError, ValueError, struct.error) as e:
        return "the pack there cannot be read (%s)" % e
    if not words:
        return "no pack there"
    diff = [i for i in range(len(keys)) if i not in same]
    size = sum(24 + len(blobs[i]) for i in diff)
    total = sum(24 + len(b) for b in blobs)
    if size * FIX_SHARE > total:
        return "%d of %d shaders changed, %.1f of %.1f MiB: more than a quarter of the pack" % (
            len(diff), len(keys), size / 2**20, total / 2**20)
    before = max(w & ~PACK_SCRATCH_SET for w in words)
    fix = gfx_scratch([blobs[i] for i in diff])
    if queue_scratch(max(before, fix)) != queue_scratch(gfx_scratch(blobs)):
        return "the first queue's scratch would differ from a whole pack's"
    return diff


def remove_record(out):
    """Removes the uam record beside the pack at out (see RECORD_NAME)."""
    rec = os.path.join(os.path.dirname(os.path.abspath(out)), RECORD_NAME)
    if os.path.exists(rec):
        os.remove(rec)


def module_has_constants(head):
    """True if the DKSH module at the start of `head` has constant data
    (its program's constbuf1), None when head is too short to tell."""
    constants = module_constants(head)
    return None if constants is None else constants[1] != 0


def entries_with_constants(path):
    """{key: True if its module has constant data} of a pack and its later
    parts, reading only the start of each entry."""
    out = {}
    for part in pack_files(path):
        with PackFile(part) as f:
            for row in f.index:
                key = "%016x" % row[0]
                if key in out:
                    continue
                blob = f.read(row, 1024) if f.mode == RAW else f.read(row)
                has = module_has_constants(entry_dksh(blob))
                if has is None and f.mode == RAW and row[3] > len(blob):
                    has = module_has_constants(entry_dksh(f.read(row)))
                out[key] = bool(has)
    return out


def module_constants(head):
    """Offset and size of constbuf1, or None for a short module."""
    if len(head) < 24:
        return None
    control, _code, poff = struct.unpack_from("<3I", head, 8)
    if poff + 20 > len(head):
        return None
    off, size = struct.unpack_from("<2I", head, poff + 12)
    return control + off, size


def entries_with_zeros(path):
    out = {}
    for part in pack_files(path):
        with PackFile(part) as f:
            for key, blob in f.entries():
                dksh = entry_dksh(blob)
                off, size = module_constants(dksh) or (0, 0)
                data = dksh[off:off + size]
                out.setdefault(key, bool(data) and not any(data))
    return out


def old_dfdy_count_z(pack):
    have = entries_with_zeros(pack)
    fix = os.path.join(os.path.dirname(os.path.abspath(pack)), FIX_NAME)
    if os.path.exists(fix):
        have.update(entries_with_zeros(fix))
    return sum(have.values())


def old_dfdy_count(pack):
    """How many shaders the runtime would load from the pack at `pack` (its
    fix pack first) whose module has constant data. uam before the dFdy fix
    (tools/shaders/uam/changes.json, e015ad728c5b1a80) left 16 bytes of it
    in every shader that calls dFdy, and the fixed uam leaves none in any
    shader: a pack without a uam record with such shaders needs them built
    again."""
    have = entries_with_constants(pack)
    fix = os.path.join(os.path.dirname(os.path.abspath(pack)), FIX_NAME)
    if os.path.exists(fix):
        have.update(entries_with_constants(fix))
    return sum(1 for v in have.values() if v)


def remove_fix(out, why):
    update_fix(out, {}, why)


def update_fix(out, entries, why, *, mode=RAW):
    """Keep private replacements alongside any incremental changes."""
    fix = os.path.join(os.path.dirname(os.path.abspath(out)), FIX_NAME)
    if entries:
        keys = sorted(entries)
        return write_part(fix, keys, [entries[k] for k in keys], mode=mode)
    if os.path.exists(fix):
        os.remove(fix)
        print("%s removed: %s" % (fix, why))


def entry_dksh(blob):
    """The DKSH module inside a pack entry."""
    return memoryview(blob)[module_at(blob):]


def split_pair(arg, nt=os.name == "nt"):
    """'<dksh dir>:<meta dir>' as its two folders. On Windows a drive's
    colon at the start (C:\\...) is not the one between them."""
    start = 2 if nt and len(arg) > 2 and arg[0].isalpha() and arg[1] == ":" and \
        arg[2] in "\\/" else 0
    i = arg.find(":", start)
    if i < 0:
        sys.exit("o2n_shpack: %s is not <dksh dir>:<meta dir>" % arg)
    return arg[:i], arg[i + 1:]


def main(*, mode=RAW):
    args = sys.argv[1:]
    if args[:1] == ["--compress"]:
        if len(args) != 3 or os.path.abspath(args[1]) == os.path.abspath(args[2]):
            sys.exit(__doc__)
        try:
            before, files = compress(pack_files(args[1]) or args[1:2], args[2])
            print("%s: %.1f -> %.1f MiB" % (", ".join(files), before / 2**20,
                                           sum(os.path.getsize(p) for p in files) / 2**20))
        except (OSError, ValueError, struct.error) as e:
            sys.exit(str(e))
        return
    with tempfile.TemporaryFile() as staging:
        _pack(staging, mode)


def _pack(staging, mode):
    remaining = IN_MEMORY_BYTES

    def store(blob):
        nonlocal remaining
        if len(blob) <= remaining:
            remaining -= len(blob)
            return blob
        return StoredEntry(staging, blob)

    args = sys.argv[1:]
    if args[:1] == ["--sbuf-table"]:
        if len(args) < 4:
            sys.exit(__doc__)
        sbuf_table(args[1], args[2], args[3:])
        return
    part_bytes = PART_BYTES
    base = None
    fix_mode = False
    swaps = {}
    push_buffers = {}
    tiled_uploads = set()
    while args[:1] in (["--part-mib"], ["--base"], ["--fix-pack"], ["--swap-pack"],
                       ["--push-buffers"], ["--tiled-uploads"], ["--deflate"]):
        if args[0] == "--deflate":
            mode, args = DEFLATE, args[1:]
            continue
        if args[0] == "--swap-pack":
            if len(args) < 3:
                sys.exit(__doc__)
            try:
                entries, _ = read_pack(args[1], store, set(args[2].split(",")))
                swaps = {k: entries[k] for k in args[2].split(",")}
            except (OSError, ValueError, struct.error, KeyError) as e:
                sys.exit("cannot load shader_swap replacements from %s: %s" % (args[1], e))
            del entries
            args = args[3:]
            continue
        if args[0] == "--fix-pack":
            fix_mode, args = True, args[1:]
            continue
        if len(args) < 2:
            break
        if args[0] == "--part-mib":
            part_bytes = int(args[1]) << 20
        elif args[0] == "--push-buffers":
            with open(args[1], encoding="utf-8") as f:
                push_buffers.update(json.load(f))
        elif args[0] == "--tiled-uploads":
            with open(args[1], encoding="utf-8") as f:
                tiled_uploads.update(f.read().split())
        else:
            base = args[1]
        args = args[2:]
    if len(args) < 2 or part_bytes <= 0 or (base and fix_mode):
        sys.exit(__doc__)
    out, pairs = args[0], args[1:]
    main_pack = os.path.basename(out) != FIX_NAME
    chosen = {}
    skipped = dropped = 0
    for p in pairs:
        dk, meta_dir = split_pair(p)
        for name in sorted(os.listdir(dk)):
            if not name.endswith(".dksh"):
                continue
            key = name[:-5]
            if key in chosen or key in swaps or len(key) != 16:
                continue
            mp = os.path.join(meta_dir, key + ".json")
            try:
                mf = open(mp, encoding="utf-8")
            except FileNotFoundError:
                continue
            with mf:
                with open(os.path.join(dk, name), "rb") as f:
                    d = f.read()
                if not valid_dksh(d):
                    continue
                meta = json.load(mf)
            meta["key"] = key
            if key in push_buffers:
                meta["push_buffers"] = push_buffers[key]
            if key in tiled_uploads:
                meta["tiled_upload"] = True
            try:
                blob, s, drops = entry(meta, d)
            except ValueError as exc:
                sys.exit(str(exc))
            skipped += s
            dropped += drops
            chosen[key] = (store(blob), meta["stage"], scratch_of(d))
    kept = {}
    if base:
        kept = {k: b for k, b in base_entries(base, store).items() if k not in chosen}
    keys = sorted(set(chosen) | set(kept), key=lambda k: int(k, 16))
    if not keys:
        sys.exit("no shaders")
    stage_name = {v: k for k, v in DK_STAGE.items()}
    stages = {}
    blobs, worst, big, refused = [], (-1, ""), [], []
    scratch = {}
    for k in keys:
        if k in kept:
            b = kept[k]
            raw = entry_bytes(b)
            stages[k], scratch[k] = stage_name.get(raw[0], "?"), scratch_of(entry_dksh(raw))
        else:
            b, stages[k], scratch[k] = chosen[k]
        blobs.append(b)
        worst = max(worst, (scratch[k], k))
    queue = queue_scratch(gfx_scratch(blobs))
    for k in keys:
        if scratch[k] > queue:
            if stages[k] == "cs" and scratch[k] <= BIG_SCRATCH_MAX:
                big.append(k)
            else:
                refused.append(k)
    if len(swaps) > MAX_ENTRIES or (swaps and 16 + sum(23 + len(b) for b in swaps.values()) >
                                    min(part_bytes, MAX_PART_BYTES)):
        sys.exit("shader swap replacements do not fit in one fix pack")
    if main_pack:
        remove_record(out)
    if fix_mode and main_pack and os.path.exists(out):
        plan = fix_plan(out, keys, blobs)
        swap_bytes = sum(24 + len(b) for b in swaps.values())
        if isinstance(plan, list) and (len(set(swaps) | {keys[i] for i in plan}) > MAX_ENTRIES or
                                      16 + swap_bytes + sum(24 + len(blobs[i]) for i in plan) >
                                      min(part_bytes, MAX_PART_BYTES)):
            plan = "the changes do not fit in one file"
        if isinstance(plan, list):
            if not plan:
                print("%s: all %d shaders as they are in the pack" % (out, len(keys)))
                update_fix(out, swaps, "no shader differs from the pack's", mode=mode)
                return
            fix = os.path.join(os.path.dirname(os.path.abspath(out)), FIX_NAME)
            swaps.update((keys[i], blobs[i]) for i in plan)
            fsize = update_fix(out, swaps, "", mode=mode)
            print("%s: %d of %d shaders differ from %s (%.1f MiB); its parts are left as they "
                  "are" % (fix, len(plan), len(keys), out, fsize / 2**20))
            if refused:
                print("%d shader(s) need more scratch than the runtime allows: refused at load "
                      "(%s)" % (len(refused), " ".join(refused)))
            return
        print("%s: the whole pack is written: %s" % (out, plan))
    try:
        with tempfile.TemporaryFile() as encoded:
            sizes = list(map(len, blobs)) if mode == DEFLATE else None
            payloads = deflate_blobs(blobs, encoded) if mode == DEFLATE else blobs
            parts = split_parts(payloads, part_bytes, mode=mode)
            off = 0
            for n, idx in enumerate(parts):
                name = part_name(out, n)
                word = PACK_SCRATCH_SET | gfx_scratch([blobs[i] for i in idx])
                psize = write_payloads(name, [keys[i] for i in idx], [payloads[i] for i in idx],
                                       word, mode=mode, sizes=[sizes[i] for i in idx] if sizes else None)
                off += psize
                if len(parts) > 1:
                    print("%s: part %d, %d shaders, %.1f MiB" % (name, n, len(idx), psize / 2**20))
    except (ValueError, struct.error) as exc:
        sys.exit(str(exc))
    remove_later_parts(out, len(parts))
    if main_pack:
        update_fix(out, swaps, "the pack holds its shaders", mode=mode)
    by = {}
    for k in keys:
        by[stages[k]] = by.get(stages[k], 0) + 1
    print("%s: %d shaders (%s), %.1f MiB; %d bindless texture/image binding(s) not bound" % (
        out, len(keys), ", ".join("%s %d" % kv for kv in sorted(by.items())), off / 2**20,
        skipped))
    if kept:
        print("%d shader(s) kept from %s, %d from the inputs" % (len(kept), base, len(chosen)))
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
