#!/usr/bin/env python3
"""Placeholders for a game's own shaders. The runtime draws with the shaders
of the shader pack and needs of the game's own only their keys, so the game
data for the card can have a few bytes in place of their code
(include/o2n/nvn_pack.h, "A placeholder").

  o2n_placeholders.py [--pictures <pictures.pack>] <romfs folder> <out file>
                      <shader pack> ...

Reads the archives of the RomFS and writes the changed pieces to <out file>,
and to <out file>.json where they belong; o2n_romfs_pack.py --placeholders
puts them in place of the originals. A run over an unchanged RomFS and the
same shaders writes nothing. Only shaders the shader packs (all the parts,
and the fix pack) hold get a placeholder.

Archives, by the kind of file (sources):
  fdata  Koei Tecmo's RDB data. An entry keeps its place and its length, and
         what its shorter data leaves is a hole in the packed RomFS, so the
         archive's index stays right. Entries that would save less than
         HOLE_MIN are left alone.
  cra    Camelot's archive (tools/shaders/o2n_cra.py). A member with shaders
         keeps its place in its file; the rest of it becomes a hole. The
         file table is in the game's module: the modules folder next to the
         RomFS (sdftp.py pull-modules).
  zstd   a file packed with zstd: packed again, so the file gets shorter.
  shn    Shin'en's .shdr: its code block packed again, a shorter file too.
  plain  a file with shaders as it is: holes where their code was.
--pictures names the pictures.pack that goes to the card as well: a file it
changes is taken from there, and the output has both changes.

The output is made from a dump: game data, keep it outside the tree.
Exits 0 when done, 1 on an error, 2 on wrong usage."""

import collections
import concurrent.futures
import hashlib
import json
import mmap
import os
import re
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
for _p in (HERE, os.path.join(HERE, "..", "shaders")):
    if _p not in sys.path:
        sys.path.insert(0, _p)
import o2n_shextract as shx  # noqa: E402
import o2n_cra  # noqa: E402
import o2n_pictures  # noqa: E402
import o2n_shpack  # noqa: E402

FORMAT = 2                 # of the output and its record: another one is made again
MAGIC = b"O2NSHKEY"        # O2N_PLACEHOLDER_MAGIC
HOLE_MIN = 0x10000         # the least an fdata entry must save
PIECE = 0x4000             # an entry's data is packed in pieces of this size
PIECES = 0x400000          # the entry flags of such data (o2n_shextract.py idrk_data)
PIECES_MASK = 0x500000
CONTAINERS = (b"_S2G", b"_DOK")  # the entries with shaders (o2n_shextract.py idrk_shaders)
M64 = (1 << 64) - 1
SMALL_MIN = 0x1000         # the least a cra or plain change must save: o2n_romfs_pack.py HOLE_MIN
ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"
PLAIN = (b"BNSH", b"NDSR", b"BAHS", b"SARC", shx.GLSLC_MAGIC)
START = 16                 # the bytes a code area is looked for by: a handful of ways
SAMPLES = 40               # pieces looked at for each number of the checksum's table


class Error(Exception):
    pass


# --- The checksum of a piece ---------------------------------------------------
#
# A piece: u16 length of the packed data, u64 checksum, the packed data (a zlib
# stream). The checksum is a number k from a table of 32, taken by the length,
# plus 0 to 3 words of the packed data; k and the first words say which.

def spot(z, k):
    """(offset, length) of the words the checksum of z adds to k."""
    n = len(z)
    length = min((struct.unpack_from("<I", z, 8)[0] ^ k) & 31, n) & 0x18 if n >= 16 else 8
    at = (struct.unpack_from("<Q", z)[0] ^ k) % n & ~7
    return (at if at + length <= n else 0), length


def checksum(z, table):
    if len(z) < 8:
        raise Error("a piece of %d bytes" % len(z))
    k = table[len(z) & 31]
    at, length = spot(z, k)
    return (k + sum(struct.unpack_from("<%dQ" % (length // 8), z, at))) & M64


def possible(z, want):
    """Every k that gives z the checksum want."""
    out = set()
    words = struct.unpack_from("<%dQ" % (len(z) // 8), z)
    for length in (0, 8, 16, 24):
        for i in range(len(words) - length // 8 + 1 if length else 1):
            k = (want - sum(words[i:i + length // 8])) & M64
            at, got = spot(z, k)
            if got == length and (at == 8 * i or not length):
                out.add(k)
    return out


def find_table(samples):
    """The checksum's table, worked out from pieces of the game:
    samples[length & 31] is a list of (packed data, checksum)."""
    table = []
    for r in range(32):
        left = None
        for z, want in samples[r]:
            ks = possible(z, want)
            left = ks if left is None else left & ks
            if len(left) < 2:
                break
        if left is not None and not left:
            raise Error("the checksum of the game's archives is not the known one")
        if left is None or len(left) != 1:
            raise Error("too few pieces to work out the checksum of the game's archives")
        table.append(left.pop())
    for r in range(32):
        if any(checksum(z, table) != want for z, want in samples[r]):
            raise Error("the checksum of the game's archives is not the known one")
    return table


# --- Pieces and shaders --------------------------------------------------------

def pieces(d, a, b):
    """The pieces of the entry data d[a:b]: [(packed data, checksum)]."""
    out = []
    while a + 2 <= b:
        n = struct.unpack_from("<H", d, a)[0]
        if not n:
            return out
        if a + 10 + n > b:
            raise Error("a piece runs past its entry")
        out.append((d[a + 10:a + 10 + n], struct.unpack_from("<Q", d, a + 2)[0]))
        a += 10 + n
    raise Error("an entry without an end")


def fnv64(b):
    h = 0xCBF29CE484222325
    for c in b:
        h = (h ^ c) * 0x100000001B3 & M64
    return h


def code_areas(d):
    """The shaders in the GLSLC outputs of d: {(code offset, length): [(control
    section's hashed bytes, offset of the constants, key)]}."""
    out = collections.defaultdict(list)
    for m in re.finditer(re.escape(shx.GLSLC_MAGIC), d):
        for co, cn, ko, kn in shx.glslc_places(d, m.start()) or ():
            ctl = bytes(d[co:co + cn])
            code = bytes(d[ko:ko + kn])
            if shx.nvn2_ok(ctl, code):
                head = ctl[:0x30] + bytes(4) + ctl[0x34:shx.KEY_CTL]
                out[ko, kn].append((head, struct.unpack_from("<I", ctl, 0x40)[0],
                                    shx.shader_key(ctl, code)))
    return out


class Gather(shx.Found):
    """The shaders o2n_shextract.py finds in some bytes: their code and rows
    as code_areas gives them."""

    def __init__(self):
        super().__init__(None)
        self.codes = collections.defaultdict(dict)

    def add(self, where, ctl, code):
        if shx.nvn2_ok(ctl, code) and code:
            ctl, code = bytes(ctl), bytes(code)
            head = ctl[:0x30] + bytes(4) + ctl[0x34:shx.KEY_CTL]
            self.codes[code][head] = (head, struct.unpack_from("<I", ctl, 0x40)[0],
                                      shx.shader_key(ctl, code))


def found_areas(d, found=None):
    """code_areas for any data the extractor reads: each shader's code is
    looked for in d. found: a Gather that was filled already."""
    d = bytes(d)
    if found is None:
        found = Gather()
        shx.scan_blob(d, "", found)
    # One pass for each way the code areas start.
    starts = collections.defaultdict(lambda: collections.defaultdict(list))
    for code in found.codes:
        starts[code[:START]][code[:8 * START]].append(code)
    out = {}
    for start, codes in starts.items():
        at = d.find(start)
        while at >= 0:
            for code in codes.get(d[at:at + 8 * START], ()):
                if d.startswith(code, at):
                    out[at, len(code)] = list(found.codes[code].values())
            at = d.find(start, at + 16)
    return out


def take_out(d, keys, areas=None):
    """Puts placeholders into d (a bytearray) for the shaders in keys: the
    ranges that changed, [(start, end)]. areas: code_areas' or found_areas'."""
    areas = sorted((code_areas(d) if areas is None else areas).items())
    out, end = [], 0
    for i, ((at, n), rows) in enumerate(areas):
        alone = at >= end and (i + 1 == len(areas) or at + n <= areas[i + 1][0][0])
        end = max(end, at + n)
        room = min([c1 for _, c1, _ in rows] + [n])
        rows = {fnv64(head): key for head, _, key in rows}
        if not alone or not all(k in keys for k in rows.values()) or room < 16 + 16 * len(rows):
            continue
        new = MAGIC + struct.pack("<II", len(rows), 0)
        for h, k in sorted(rows.items()):
            new += struct.pack("<QQ", h, int(k, 16))
        d[at:at + room] = new.ljust(room, b"\0")
        out.append((at, at + room))
    return out


def new_entry(d, a, b, keys, table):
    """The entry data d[a:b] with placeholders: (bytes, placeholders); None
    when it has no shader of keys or would not become HOLE_MIN shorter."""
    if b - a < HOLE_MIN:
        return None
    if shx.idrk_data(d, a, b, PIECES, 4) not in CONTAINERS:
        return None
    old = pieces(d, a, b)
    data = bytearray()
    for i, (z, want) in enumerate(old):
        if checksum(z, table) != want:
            raise Error("a piece with a wrong checksum")
        data += zlib.decompress(z)
        if len(data) != PIECE * (i + 1) and i + 1 != len(old):
            raise Error("a piece of another size")
    changed = take_out(data, keys)
    if not changed:
        return None
    touched = {i for s, e in changed for i in range(s // PIECE, (e - 1) // PIECE + 1)}
    out = bytearray()
    for i, (z, want) in enumerate(old):
        if i in touched:
            z = zlib.compress(bytes(data[i * PIECE:(i + 1) * PIECE]), 6)
            want = checksum(z, table)
        out += struct.pack("<HQ", len(z), want) + z
    out += b"\0\0"
    return (bytes(out), len(changed)) if b - a - len(out) >= HOLE_MIN else None


# --- The other kinds of files ----------------------------------------------------

def with_shaders(d):
    """Whether d can hold shaders the extractor reads."""
    return d[:4] in (b"NDSR", b"BAHS") or d.find(b"BNSH") >= 0 or \
        d.find(shx.GLSLC_MAGIC) >= 0 or d.find(b"NDSR") >= 0


def replaced(d, keys):
    """(d with placeholders, how many), or (None, 0)."""
    if not with_shaders(d):
        return None, 0
    new = bytearray(d)
    changed = take_out(new, keys, found_areas(d))
    return (bytes(new), len(changed)) if changed else (None, 0)


def shn_file(d, keys):
    """A SHN! file with placeholders: (its new bytes, how many), or (None, 0).
    Its last block is the GPU code (o2n_shextract.py shn_blocks)."""
    found = Gather()
    shx.shn_shaders(d, "", found)
    if not found.codes:
        return None, 0
    gpu = shx.shn_blocks(d)[2]
    new = bytearray(gpu)
    changed = take_out(new, keys, found_areas(gpu, found))
    off, stored = struct.unpack_from("<II", d, 4 + 4 * 8)
    if not changed or off + stored + 16 < len(d):
        return None, 0
    z = shx.lz4_pack(bytes(new))
    if shx.lz4_block(z, len(new)) != new or len(z) >= stored:
        return None, 0
    out = bytearray(d[:off] + z)
    struct.pack_into("<I", out, 4 + 4 * 9, len(z))
    return bytes(out) + bytes(-len(out) % 16), len(changed)


def whole_file(rel, kind, d, keys):
    """The rows of work for a file read whole."""
    if kind == "plain":
        new, n = replaced(d, keys)
        if not new:
            return []
        rows, at = [], 0
        for m in re.finditer(rb"\0{%d,}" % SMALL_MIN, new):  # what is a hole, and what is not
            a, b = m.start() + 15 & ~15, m.end() & ~15
            if new[at:a] != d[at:a]:
                rows.append([rel, at, b - at, new[at:a], 0, None])
            elif new[a:b] != d[a:b]:
                rows.append([rel, a, b - a, b"", 0, None])
            at = b
        if new[at:] != d[at:]:
            rows.append([rel, at, len(d) - at, new[at:], 0, None])
        if rows:
            rows[0][4] = n
        return rows
    if kind == "shn":
        new, n = shn_file(d, keys)
    else:
        try:
            dictionary = shx.zstd_dictionary(d)
        except RuntimeError:  # a DLC's file with a dictionary of the game: as it is
            return []
        new, n = replaced(o2n_pictures.unpack(d, dictionary), keys)
        new = o2n_pictures.pack(new, dictionary) if new else None
    return [[rel, 0, len(d), new, n, len(new)]] if new and len(new) < len(d) else []


def cra_member(m, keys):
    """A member of a CRA file with placeholders, packed: (bytes, how many)."""
    d = o2n_cra.undo(m, o2n_pictures.unpack)
    if d[:4] == b"NARC":
        return None, 0
    new, n = replaced(d, keys)
    if not new:
        return None, 0
    z = o2n_cra.pack_member(new, o2n_pictures.pack, chunks=m[:4] == b"MMMM")
    if o2n_cra.undo(z, o2n_pictures.unpack) != new:
        raise Error("a packed member does not unpack to itself")
    return z, n


def cra_file(f, path, rel, entry, keys, base):
    """The rows of work for a file of a CRA archive. base: its bytes from the
    pictures' pack, if it is there."""
    _i, name, size, off, _want = entry
    if base is None:
        if o2n_cra.head(f, entry)[:4] != b"NARC":
            return []
        d = o2n_cra.read(f, entry)
    else:
        d = o2n_cra.unscramble(name, base)[0]
        d = d[:struct.unpack_from("<I", d, 8)[0]]
    new, count, changes = {}, 0, []
    for i, (row, a, b) in enumerate(o2n_cra.narc_places(d)):
        z, n = cra_member(d[a:b], keys)
        end = min(b + 15 & ~15, size & ~15)
        if not z or a % 16 or base is None and end - a - len(z) < SMALL_MIN + 16:
            continue
        new[i], count = z, count + n
        changes.append((row, a, end, z))
    if not new:
        return []
    if base is not None:
        body = o2n_cra.shorter(entry, o2n_cra.narc_put(d, new), path)
        return [[rel, off, size & ~15, body, count, None]] if body else []
    # The table's blocks that name the members' ends, then the members.
    heads, table = set(), bytearray(d[:min(a for _, a, _, _ in changes)])
    for row, _, _, z in changes:
        start, = struct.unpack_from("<I", table, row)
        struct.pack_into("<I", table, row + 4, start + len(z))
        heads.add((row + 4) // 16 * 16)
    todo = [(h, h + 16, bytes(table[h:h + 16])) for h in sorted(heads)]
    todo += [(a, end, z) for _, a, end, z in changes]
    stored = o2n_cra.places(entry, d, todo)
    rows = [[rel, off + a, end - a, z, 0, None] for (a, end, _), z in zip(todo, stored)]
    rows[0][4] = count
    return rows


# --- The RomFS -----------------------------------------------------------------

def kind_of(name, head):
    if name.endswith(".fdata"):
        return "fdata" if head[:8] == b"PDRK0000" else None
    if head[:4] == o2n_cra.MAGIC:
        return "cra"
    if head[:4] == ZSTD_MAGIC:
        return "zstd"
    if head[:4] == shx.SHN_MAGIC:
        return "shn" if name.endswith(".shdr") else None
    return "plain" if head[:4] in PLAIN else None


def archives(src):
    """The files of src that can hold shaders: [[path relative to src, size,
    date, kind]]."""
    out = []
    for dirpath, dirs, names in os.walk(src):
        dirs.sort()
        for n in sorted(names):
            path = os.path.join(dirpath, n)
            if os.path.getsize(path) < 0x40:
                continue
            with open(path, "rb") as f:
                kind = kind_of(n, f.read(16))
            if kind:
                st = os.stat(path)
                out.append([os.path.relpath(path, src).replace(os.sep, "/"),
                            st.st_size, st.st_mtime_ns, kind])
    return out


def pack_keys(packs):
    """The keys of every shader in the packs (0000000000000000 form)."""
    out = set()
    for p in packs:
        with o2n_shpack.PackFile(p) as f:
            out.update("%016x" % row[0] for row in f.index)
    return out


def add_samples(samples, d, entries):
    """Pieces for find_table, up to SAMPLES of each length & 31."""
    for a, b, flags in entries:
        if all(len(s) == SAMPLES for s in samples):
            return
        if flags & PIECES_MASK == PIECES:
            for z, want in pieces(d, a, b):
                if len(z) >= 16 and len(samples[len(z) & 31]) < SAMPLES:
                    samples[len(z) & 31].append((z, want))


def read_record(out):
    try:
        with open(out + ".json") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def fdata_rows(rel, path, entries, table):
    out = []
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for a, b, flags in entries:
            if flags & PIECES_MASK != PIECES:
                continue
            try:
                r = new_entry(d, a, b, KEYS, table)
            except (Error, zlib.error, struct.error) as e:
                raise Error("%s at 0x%x: %s" % (path, a, e))
            if r:
                out.append([rel, a, b - a, *r, None])
    return out


def work(job):
    """One job: [[path in the RomFS, offset, old length, new bytes,
    placeholders, the whole file's new length or None]]. After the new bytes
    come zeros, up to the old length."""
    kind, src, pictures, todo, table = job
    out = []
    try:
        for rel, what, base in todo:
            path = os.path.join(src, *rel.split("/"))
            if kind == "fdata":
                out += fdata_rows(rel, path, what, table)
            elif kind == "cra":
                with open(path, "rb") as f:
                    for entry, place in zip(what, base):
                        out += cra_file(f, path, rel, entry, KEYS, taken(pictures, place))
            else:
                with open(path, "rb") as f:
                    d = f.read()
                out += whole_file(rel, kind, taken(pictures, base) or d, KEYS)
    except (o2n_cra.Error, o2n_pictures.Error, struct.error, ValueError, IndexError) as e:
        raise Error("%s: %s" % (rel, e))
    return out


def taken(pictures, place):
    """The bytes at place, (offset, length), of the pictures' pack; None
    without a place."""
    if not place:
        return None
    with open(pictures, "rb") as f:
        f.seek(place[0])
        return f.read(place[1])


KEYS = set()  # of the shader packs, in each worker


def start_worker(packs, src):
    KEYS.update(pack_keys(packs))
    shx.load_zstd_dictionaries(src)


def fdata_jobs(src, files):
    """The jobs for the .fdata files, and the table of their checksums."""
    jobs, samples = [], [[] for _ in range(32)]
    for rel, _, _, _ in files:
        path = os.path.join(src, *rel.split("/"))
        with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
            entries = list(shx.idrk_entries(d))
            try:
                add_samples(samples, d, entries)
            except (Error, struct.error) as e:
                raise Error("%s: %s" % (path, e))
        part, weight = [], 0
        for i, e in enumerate(entries, 1):
            part.append(e)
            weight += e[1] - e[0]
            if weight >= 32 << 20 or i == len(entries):
                jobs.append(("fdata", src, None, [(rel, part, None)], None))
                part, weight = [], 0
    table = find_table(samples) if files else None
    return [j[:4] + (table,) for j in jobs]


def all_jobs(src, files, pictures):
    """What work does, in the order of the output."""
    whole, places = {}, {}
    if pictures:
        whole = {rel: (at, new) for rel, _, new, at in o2n_pictures.read_pack(pictures)}
        for rel, _, off, _, new, at in o2n_pictures.read_places(pictures, src):
            places[rel, off] = at, new
    jobs = fdata_jobs(src, [f for f in files if f[3] == "fdata"])
    for kind in ("cra", "zstd", "shn", "plain"):
        todo, weight = [], 0

        def add(item, size):
            nonlocal todo, weight
            todo.append(item)
            weight += size
            if weight >= 16 << 20 or len(todo) >= 200:
                jobs.append((kind, src, pictures, todo, None))
                todo, weight = [], 0

        for rel, size, _, k in files:
            if k != kind:
                continue
            if kind == "cra":
                for e in o2n_pictures.cra_index(src, rel):
                    add((rel, [e], [places.get((rel, e[3]))]), e[2])
            else:
                add((rel, None, whole.get(rel)), size)
        if todo:
            jobs.append((kind, src, pictures, todo, None))
    return jobs


def date_of(path):
    if not path:
        return None
    st = os.stat(path)
    return [st.st_size, st.st_mtime_ns]


def make(src, out, packs, log=print, pictures=None):
    """Writes out and its record for the RomFS folder src and the shader
    packs, unless they are there already. False when src has no file for
    placeholders (nothing is written then)."""
    files = archives(src)
    if not files:
        return False
    keys = hashlib.sha256("".join(sorted(pack_keys(packs))).encode()).hexdigest()
    want = {"format": FORMAT, "source": os.path.abspath(src), "keys": keys, "archives": files,
            "pictures": date_of(pictures)}
    rec = read_record(out)
    if (all(rec.get(k) == v for k, v in want.items()) and os.path.isfile(out) and
            os.path.getsize(out) == rec.get("size")):
        return bool(rec["changed"] or rec["files"])
    log("placeholders: reading the shaders of %d files" % len(files))
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    if os.path.isfile(out + ".json"):
        os.remove(out + ".json")
    try:
        jobs = all_jobs(src, files, pictures)
    except (o2n_pictures.Error, o2n_cra.Error) as e:
        raise Error(str(e))
    changed, new_files, at, count, saved, whole = {}, {}, 0, 0, 0, hashlib.sha256()
    workers = max(1, min(8, (os.cpu_count() or 2) * 3 // 4))
    with open(out + ".o2n-part", "wb") as f, concurrent.futures.ProcessPoolExecutor(
            workers, initializer=start_worker, initargs=(packs, src)) as pool:
        for rows in pool.map(work, jobs):
            for rel, a, old, new, n, length in rows:
                if length is None:
                    changed.setdefault(rel, []).append([a, old, at, len(new)])
                else:
                    new_files[rel] = [at, length]
                f.write(new)
                whole.update(new)
                at += len(new)
                count += n
                saved += old - len(new)
    os.replace(out + ".o2n-part", out)
    want.update(size=at, sha256=whole.hexdigest(), changed=changed, files=new_files,
                shaders=count)
    with open(out + ".json", "w") as f:
        json.dump(want, f)
    log("placeholders: %d shaders, %.2f GiB less" % (count, saved / (1 << 30)))
    return bool(changed or new_files)


def read(src, out):
    """The record of out, checked against src: {path: (size, [[offset, length,
    offset in out, new length]])}, {path: [offset in out, the whole file's new
    length]} and the output's checksum."""
    rec = read_record(out)
    if rec.get("format") != FORMAT or not os.path.isfile(out) or os.path.getsize(
            out) != rec.get("size"):
        raise Error("%s is not complete: make it again" % out)
    if rec["archives"] != archives(src):
        raise Error("%s was made from other game files: make it again" % out)
    sizes = {rel: size for rel, size, _, _ in rec["archives"]}
    return ({rel: (sizes[rel], rows) for rel, rows in rec["changed"].items()}, rec["files"],
            rec["sha256"])


def main(argv):
    pictures = None
    if argv[:1] == ["--pictures"] and len(argv) > 1:
        pictures, argv = argv[1], argv[2:]
    if len(argv) < 3 or argv[0].startswith("--"):
        print(__doc__, file=sys.stderr)
        return 2
    try:
        if not make(argv[0], argv[1], argv[2:], log=lambda m: print(m, flush=True),
                    pictures=pictures):
            print("placeholders: no archive they are known for in %s" % argv[0])
    except (Error, OSError, ValueError) as e:
        print("o2n_placeholders: error: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
