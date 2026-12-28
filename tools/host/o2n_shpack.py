"""Builds a shader pack (include/o2n/nvn_pack.h) from translated shaders.

usage: python3 -I tools/host/o2n_shpack.py [--part-mib N] [--base PACK | --fix-pack] <out.pack> <dksh dir>:<meta dir> [...]
       python3 -I tools/host/o2n_shpack.py --sbuf-table <out.sbuf> <pack> <meta dir> [...]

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
import json
import os
import struct
import sys
import tempfile

MAGIC = b"O2NSHPK1"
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
    if n == 0:
        return out
    base = out[:-5] if out.endswith(".pack") else out
    return "%s.%d.pack" % (base, n)


IN_MEMORY_BYTES = 32 << 20


class StoredEntry:
    __slots__ = ("file", "offset", "size", "graphics")

    def __init__(self, file, blob):
        self.file = file
        self.offset = file.seek(0, os.SEEK_END)
        self.size = file.write(blob)
        self.graphics = gfx_scratch([blob])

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


def split_parts(blobs, part_bytes):
    """Plan consecutive parts within the runtime's count and offset limits."""
    limit = min(part_bytes, MAX_PART_BYTES)
    parts, start, size = [], 0, 16
    for i, blob in enumerate(blobs):
        # One index row plus at most seven bytes of alignment per entry.
        need = 16 + len(blob) + 7
        if i > start and (i - start >= MAX_ENTRIES or size + need > limit):
            parts.append(range(start, i))
            start, size = i, 16
        if size + need > limit:
            raise ValueError("a shader does not fit in one pack part")
        size += need
    if start < len(blobs):
        parts.append(range(start, len(blobs)))
    if len(parts) > MAX_PARTS:
        raise ValueError("%d parts needed; the runtime reads at most %d" % (len(parts), MAX_PARTS))
    return parts


def write_part(path, keys, blobs):
    if not 0 < len(keys) <= MAX_ENTRIES or len(keys) != len(blobs):
        raise ValueError("shader pack entry count outside runtime limits")
    off = 16 + 16 * len(keys)
    index = bytearray(16 * len(keys))
    for i, (k, b) in enumerate(zip(keys, blobs)):
        off += -off % 8
        if off + len(b) > MAX_PART_BYTES:
            sys.exit("pack part over 4 GiB")
        struct.pack_into("<QII", index, i * 16, int(k, 16), off, len(b))
        off += len(b)

    def chunks():
        yield MAGIC + struct.pack("<II", len(keys), PACK_SCRATCH_SET | gfx_scratch(blobs))
        yield index
        pad = 0
        for b in blobs:
            if pad:
                yield bytes(pad)
            yield entry_bytes(b)
            pad = -len(b) % 8

    if not same_file(path, chunks(), off):
        with open(path + ".tmp", "wb") as f:
            for c in chunks():
                f.write(c)
        os.replace(path + ".tmp", path)
    return off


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
    """(key, stage name, cbufs, sbufs) of every entry with storage buffers in a
    pack and its later parts."""
    names = {v: k for k, v in DK_STAGE.items()}
    for n in range(MAX_PARTS):
        p = path if n == 0 else part_name(path, n)
        if not os.path.exists(p):
            break
        with open(p, "rb") as f:
            magic, count = f.read(8), struct.unpack("<I", f.read(8)[:4])[0]
            if magic != MAGIC:
                sys.exit("%s: not a shader pack" % p)
            index = [struct.unpack_from("<QII", f.read(16)) for _ in range(count)]
            for key, off, _size in index:
                f.seek(off)
                st, ncb, ntx, nim, nsb = struct.unpack("<5B3x", f.read(8))
                if not nsb:
                    continue
                pairs = f.read(2 * (ncb + ntx + nim + nsb))
                sb = [tuple(pairs[i:i + 2]) for i in range(2 * (ncb + ntx + nim), len(pairs), 2)]
                yield "%016x" % key, names[st], sb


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
    for n in range(MAX_PARTS):
        p = path if n == 0 else part_name(path, n)
        if not os.path.exists(p):
            if n == 0:
                raise ValueError("%s: no such pack" % p)
            break
        with open(p, "rb") as f:
            head = f.read(16)
            if len(head) != 16 or head[:8] != MAGIC:
                raise ValueError("%s: not a shader pack" % p)
            count, word = struct.unpack_from("<II", head, 8)
            words.append(word)
            if not 0 < count <= MAX_ENTRIES:
                raise ValueError("%s: bad entry count" % p)
            index = f.read(16 * count)
            if len(index) != 16 * count:
                raise ValueError("%s: cut short" % p)
            length = os.fstat(f.fileno()).st_size
            for key, off, size in struct.iter_unpack("<QII", index):
                name = "%016x" % key
                if off < 16 + len(index) or off + size > length:
                    raise ValueError("%s: bad entry bounds" % p)
                if name in out or (wanted is not None and name not in wanted):
                    continue
                f.seek(off)
                b = f.read(size)
                if len(b) != size:
                    raise ValueError("%s: cut short" % p)
                out[name] = store(b) if store else b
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
    same, words = set(), []
    try:
        for n in range(MAX_PARTS):
            p = out if n == 0 else part_name(out, n)
            try:
                f = open(p, "rb")
            except FileNotFoundError:
                break
            with f:
                head = f.read(16)
                if len(head) != 16 or head[:8] != MAGIC:
                    return "%s is not a shader pack" % p
                count, word = struct.unpack_from("<II", head, 8)
                if not word & PACK_SCRATCH_SET:
                    return "the pack there was written before its scratch was recorded"
                words.append(word)
                if 16 + 16 * count > os.fstat(f.fileno()).st_size:
                    return "%s: cut short" % p
                index = f.read(16 * count)
                if len(index) != 16 * count:
                    return "%s: cut short" % p
                pos = 16 + len(index)
                for key, off, size in struct.iter_unpack("<QII", index):
                    i = at.get(key)
                    if i is None:
                        return "a shader in the pack is no longer built (%016x)" % key
                    if len(blobs[i]) == size:
                        if pos != off:
                            f.seek(off)
                        if f.read(size) == entry_bytes(blobs[i]):
                            same.add(i)
                        pos = off + size
    except (OSError, struct.error) as e:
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
    if len(head) < 24:
        return None
    poff = struct.unpack_from("<I", head, 16)[0]
    if poff + 20 > len(head):
        return None
    return struct.unpack_from("<I", head, poff + 16)[0] != 0


def entries_with_constants(path):
    """{key: True if its module has constant data} of a pack and its later
    parts, reading only the start of each entry."""
    out = {}
    for n in range(MAX_PARTS):
        p = path if n == 0 else part_name(path, n)
        if not os.path.exists(p):
            break
        with open(p, "rb") as f:
            head = f.read(16)
            if len(head) != 16 or head[:8] != MAGIC:
                raise ValueError("%s: not a shader pack" % p)
            count = struct.unpack_from("<I", head, 8)[0]
            index = [struct.unpack_from("<QII", f.read(16)) for _ in range(count)]
            for key, off, size in index:
                f.seek(off)
                b = f.read(min(size, 1024))
                ncb, ntx, nim, nsb, _flags, nc2 = struct.unpack_from("<6B", b, 1)
                at = (8 + 2 * (ncb + ntx + nim + nsb) + 6 * nc2 + 7) & ~7
                has = module_has_constants(b[at:])
                if has is None:
                    f.seek(off)
                    has = module_has_constants(entry_dksh(f.read(size))) or False
                out.setdefault("%016x" % key, has)
    return out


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


def update_fix(out, entries, why):
    """Keep private replacements alongside any incremental changes."""
    fix = os.path.join(os.path.dirname(os.path.abspath(out)), FIX_NAME)
    if entries:
        keys = sorted(entries)
        return write_part(fix, keys, [entries[k] for k in keys])
    if os.path.exists(fix):
        os.remove(fix)
        print("%s removed: %s" % (fix, why))


def entry_dksh(blob):
    """The DKSH module inside a pack entry."""
    ncb, ntx, nim, nsb, _flags, nc2 = struct.unpack_from("<6B", blob, 1)
    return memoryview(blob)[(8 + 2 * (ncb + ntx + nim + nsb) + 6 * nc2 + 7) & ~7:]


def main():
    with tempfile.TemporaryFile() as staging:
        _pack(staging)


def _pack(staging):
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
    part_bytes = 3584 << 20
    base = None
    fix_mode = False
    swaps = {}
    push_buffers = {}
    tiled_uploads = set()
    while args[:1] in (["--part-mib"], ["--base"], ["--fix-pack"], ["--swap-pack"],
                       ["--push-buffers"], ["--tiled-uploads"]):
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
        drive, dirs = os.path.splitdrive(p)
        # A single-letter relative folder can also look like a drive prefix.
        if not dirs.startswith(("/", "\\")) or ":" not in dirs:
            drive, dirs = "", p
        dk, meta_dir = dirs.split(":", 1)
        dk = drive + dk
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
                update_fix(out, swaps, "no shader differs from the pack's")
                return
            fix = os.path.join(os.path.dirname(os.path.abspath(out)), FIX_NAME)
            swaps.update((keys[i], blobs[i]) for i in plan)
            fsize = update_fix(out, swaps, "")
            print("%s: %d of %d shaders differ from %s (%.1f MiB); its parts are left as they "
                  "are" % (fix, len(plan), len(keys), out, fsize / 2**20))
            if refused:
                print("%d shader(s) need more scratch than the runtime allows: refused at load "
                      "(%s)" % (len(refused), " ".join(refused)))
            return
        print("%s: the whole pack is written: %s" % (out, plan))
    # Consecutive keys per part, bounded by both file size and runtime count.
    try:
        parts = split_parts(blobs, part_bytes)
    except ValueError as exc:
        sys.exit(str(exc))
    off = 0
    for n, idx in enumerate(parts):
        psize = write_part(part_name(out, n), [keys[i] for i in idx], [blobs[i] for i in idx])
        off += psize
        if len(parts) > 1:
            print("%s: part %d, %d shaders, %.1f MiB" % (part_name(out, n), n, len(idx),
                                                       psize / 2**20))
    for n in range(len(parts), MAX_PARTS):
        if os.path.exists(part_name(out, n)):
            os.remove(part_name(out, n))
    if main_pack:
        update_fix(out, swaps, "the pack holds its shaders")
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
