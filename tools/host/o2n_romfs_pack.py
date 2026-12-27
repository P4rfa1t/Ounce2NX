#!/usr/bin/env python3
"""Packs a dump's RomFS folder for the SD card: an index and the file data in
a few parts (include/o2n/romfs.h, "A packed RomFS"). A RomFS of tens of
thousands of files goes to the card as a few big files, which copies far
faster than the files one by one (over USB each file costs several
requests), and the runtime reads its index at boot instead of walking every
folder on the card. scripts/sdftp.py push-romfs packs on its own when a
RomFS has more files than a RomFS folder on the card can hold, or with
--pack.

  o2n_romfs_pack.py [--movies movies.pack] [--pictures pictures.pack]
                    [--placeholders <file>] <romfs folder> <out folder>

<out folder> gets the index ("index") and the parts ("0", "1", ...), each
below 4 GiB (FAT32), the files' data one after the other at 16-byte aligned
offsets, a file crossing from one part into the next where it falls; and
.o2n-pack.json, the record of the folder it was made from (each file's path,
size and date): a run over an unchanged folder writes nothing. Every part is
written as <name>.o2n-part and renamed when complete, the index last, so a
pack that stopped part way has no index and is never taken for a whole one.

--movies (o2n_movies.py) and --pictures (o2n_pictures.py) name packs made
from this RomFS: their files take the originals' place, which are left out. A
picture file gets its new size. A movie keeps the length of the old one, and
what the new one leaves of it is a hole: zero, and not stored. --placeholders
(o2n_placeholders.py) takes the game's own shaders out of its archives, which
leaves holes too. The replaced files' data comes last, so that other packs
change the last parts only.

The pack is a copy of the dump: game data, keep it outside the tree.
Exits 0 when done, 1 on an error, 2 on wrong usage."""

import functools
import hashlib
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "..", "scripts")]
from o2n_card import mac_file  # noqa: E402

MAGIC = b"O2NRPAK1"       # O2N_ROMFS_PACK_MAGIC
MAGIC_HOLES = b"O2NRPAK2"  # O2N_ROMFS_PACK_MAGIC_HOLES
HOLES_MAX = 16384         # O2N_ROMFS_PACK_HOLES_MAX
HOLE_MIN = 0x1000         # fewer zeros than this are stored: a read costs more than they do
DIR_FLAG = 1              # O2N_ROMFS_PACK_DIR
MAX_ENTRIES = 1 << 20     # O2N_ROMFS_PACK_MAX_ENTRIES
PART_MAX = 64             # O2N_ROMFS_PART_MAX
PART_SIZE = 0xFFFF0000    # the parts' size (as sdftp.py's parts of big files), the last shorter
PATH_MAX = 0x300          # O2N_ROMFS_PATH_MAX: a path is shorter
ALIGN = 16
INDEX = "index"           # O2N_ROMFS_PACK_INDEX
RECORD = ".o2n-pack.json"
CHUNK = 8 << 20


class Error(Exception):
    pass


def tree(src, skip=()):
    """The files and empty folders of src in the runtime's order: [(path
    relative to src, size, date in ns, is a folder)]; files named in skip
    and macOS' own left out (a folder with nothing else counts as empty)."""
    out = []
    for dirpath, dirs, names in os.walk(src):
        dirs.sort()
        names = [n for n in names if n not in skip and not mac_file(dirpath, n)]
        rel_dir = os.path.relpath(dirpath, src).replace(os.sep, "/")
        if not dirs and not names and rel_dir != ".":
            st = os.stat(dirpath)
            out.append((rel_dir, 0, st.st_mtime_ns, True))
        for n in sorted(names):
            path = os.path.join(dirpath, n)
            st = os.stat(path)
            rel = os.path.relpath(path, src).replace(os.sep, "/")
            out.append((rel, st.st_size, st.st_mtime_ns, False))
    out.sort(key=lambda e: e[0])
    for rel, _, _, _ in out:
        if len(rel.encode("utf-8")) >= PATH_MAX:
            raise Error("%s: the path is %d bytes, a RomFS path at most %d" %
                        (rel, len(rel.encode("utf-8")), PATH_MAX - 1))
    if len(out) > MAX_ENTRIES:
        raise Error("%d files and folders, a packed RomFS holds at most %d" %
                    (len(out), MAX_ENTRIES))
    return out


def movie_end(o2n_movies, d, length):
    """How much of the old movie there was, from the start d of the new one
    (length bytes in the pack): its Segment runs to the old one's end
    (o2n_movies.py fill_to). None for one in a scrambled archive
    (archive_movies)."""
    try:
        _, _, data, size, unknown = o2n_movies.segment(d)
    except (o2n_movies.Error, IndexError):
        return None
    return None if unknown or data + size < length else data + size


def archive_movies(o2n_movies, src, log):
    """{(file, offset): the archive's entry} of the movies inside src's
    scrambled archives (tools/shaders/o2n_cra.py). {} without the game's
    modules, which hold the file table: those movies keep their old length
    in the data then."""
    try:
        found = o2n_movies.find_movies(src, o2n_movies.saved_modules(src, []))
    except (o2n_movies.Error, o2n_movies.o2n_cra.Error) as e:
        log("romfs pack: the old movies' rest is kept: %s" % e)
        return {}
    return {(m.romfs_file, m.offset): m.entry for m in found if m.entry}


def check_block(o2n_movies, pack, r, path, entry):
    """The last block of the range r of pack for the case that zeros follow
    it, up to the last whole block of the archive's file entry: the range
    ends with a block of o2n_movies.py cra_range that keeps the file's
    checksum, made for the old movie's rest there. path: the archive."""
    cra = o2n_movies.o2n_cra
    _i, name, size, off, _want = entry
    with open(pack, "rb") as f:
        f.seek(r["at"])
        plain, total = cra.unscramble(name, f.read(r["length"]))
    w = cra.sum_word(name)
    word = struct.unpack_from("<Q", plain, len(plain) - 16 + 8 * w)[0]
    other = struct.unpack_from("<Q", plain, len(plain) - 8 - 8 * w)[0]
    if movie_end(o2n_movies, plain[:0x1000], len(plain)) != size or other:
        raise Error("%s: the movie at 0x%x of %s does not end with a checksum block" %
                    (pack, off, r["path"]))
    return cra.last_block(entry, total - word, size // 16 - len(plain) // 16, path)


def replacements(src, movies=None, pictures=None, placeholders=None, log=print):
    """What the packs put in place of src's files: {path: (new size, pieces,
    what tells one pack from another)}, pieces a list of (file, a function
    that gives the bytes, or None for zeros, offset in it, length) that make
    up the new file. Error for a pack made from another RomFS."""
    out, edits = {}, {}  # edits: {path: [size, [(start, end, pieces)], [stamps]]}
    if movies or pictures:
        import o2n_movies
        import o2n_pictures
        try:
            converted_files(o2n_movies, o2n_pictures, src, movies, pictures, log, out, edits)
        except (o2n_movies.Error, o2n_pictures.Error) as e:
            raise Error(str(e))
    if placeholders:
        import o2n_placeholders
        try:
            changed, files, stamp = o2n_placeholders.read(src, placeholders)
        except o2n_placeholders.Error as e:
            raise Error(str(e))
        for rel, (size, rows) in changed.items():
            e = edits.setdefault(rel, [size, [], []])
            # A file of an archive that has new pictures too: in one change.
            mine = {(off, off + old) for off, old, _, _ in rows}
            e[1] = [c for c in e[1] if c[:2] not in mine]
            e[1] += [(off, off + old, [(placeholders, at, new), (None, 0, old - new)])
                     for off, old, at, new in rows]
            e[2].append(stamp)
        for rel, (at, new) in files.items():
            was = out.get(rel)
            out[rel] = (new, [(placeholders, at, new)], [was[2], stamp] if was else stamp)
    for rel, (size, changes, stamps) in edits.items():
        if rel in out:
            raise Error("%s is in two packs" % rel)
        path = os.path.join(src, *rel.split("/"))
        pieces, at = [], 0
        for off, end, new in sorted(changes, key=lambda c: c[0]):
            if off < at or end > size:
                raise Error("%s: the packs change the same place (0x%x)" % (rel, off))
            pieces += [(path, at, off - at)] + new
            at = end
        pieces.append((path, at, size - at))
        out[rel] = (size, [p for p in pieces if p[2]], stamps[0] if len(stamps) == 1 else stamps)
    return out


def converted_files(o2n_movies, o2n_pictures, src, movies, pictures, log, out, edits):
    """replacements for the packs of converted files."""

    def stamp(pack):
        st = os.stat(pack)
        return st.st_size, st.st_mtime_ns

    def original(rel, size, pack):
        path = os.path.join(src, *rel.split("/"))
        if not os.path.isfile(path) or os.path.getsize(path) != size:
            raise Error("%s was made from other game files (%s): make it again" % (pack, rel))
        return path

    if pictures:
        for rel, old, new, at in o2n_pictures.read_pack(pictures):
            original(rel, old, pictures)
            out[rel] = (new, [(pictures, at, new)], stamp(pictures))
        for rel, size, off, old, new, at in o2n_pictures.read_places(pictures, src):
            e = edits.setdefault(rel, [size, [], []])
            e[1].append((off, off + old, [(pictures, at, new), (None, 0, old - new)]))
            if stamp(pictures) not in e[2]:
                e[2].append(stamp(pictures))
    if movies:
        ranges, inside = {}, None
        for r in o2n_movies.read_pack(movies):
            ranges.setdefault(r["path"], []).append(r)
        for rel, rs in ranges.items():
            size = rs[0]["file_size"]
            path = original(rel, size, movies)
            changes, at = [], 0
            for r in rs:
                off, n = r["offset"], r["length"]
                with open(path, "rb") as f:
                    f.seek(off)
                    head = f.read(min(n, o2n_movies.CHECK))
                if off < at or off + n > size or o2n_movies.fnv64(head) != r["check"]:
                    raise Error("%s was made from other game files (%s): make it again" %
                                (movies, rel))
                with open(movies, "rb") as f:
                    f.seek(r["at"])
                    whole = movie_end(o2n_movies, f.read(min(n, 0x1000)), n)
                new = [(movies, r["at"], n)]
                if whole is None:
                    if inside is None:
                        inside = archive_movies(o2n_movies, src, log)
                    entry, whole = inside.get((rel, off)), n
                    end = entry[2] // 16 * 16 if entry else 0
                    if n % 16 == 0 and end - n >= HOLE_MIN:
                        whole = end
                        new = [(movies, r["at"], n - 16), (functools.partial(
                            check_block, o2n_movies, movies, r, path, entry), 0, 16)]
                if off + whole > size:
                    raise Error("%s: a movie runs past the end of %s" % (movies, rel))
                changes.append((off, off + whole, new + [(None, 0, whole - n)]))
                at = off + whole
            e = edits.setdefault(rel, [size, [], []])
            e[1] += changes
            e[2].append(stamp(movies))


def digest(entries, replace=None):
    h = hashlib.sha256()
    for rel, size, mtime, is_dir in entries:
        h.update(("%s\0%d\0%d\0%d\n" % (rel, size, mtime, is_dir)).encode("utf-8"))
    for rel, (size, pieces, stamp) in sorted((replace or {}).items()):
        h.update(("%s\0%d\0%r\0%r\n" % (rel, size, [p[1:] for p in pieces], stamp)).encode("utf-8"))
    return h.hexdigest()


def layout(entries, replace=None):
    """(offset of each entry in the data, the data's size, the parts' sizes,
    the holes: [(offset in the data, length)], at most HOLES_MAX, the largest
    ones). Replaced files come last."""
    replace = replace or {}
    offs, at, holes = [0] * len(entries), 0, []
    files = [i for i, e in enumerate(entries) if not e[3]]
    for i in sorted(files, key=lambda i: entries[i][0] in replace):
        at = (at + ALIGN - 1) // ALIGN * ALIGN
        offs[i] = at
        rel, size = entries[i][:2]
        if rel in replace:
            size, p = replace[rel][0], at
            for path, _, n in replace[rel][1]:
                if path is None and n >= HOLE_MIN:
                    holes.append((p, n))
                p += n
        at += size
    total = max(at, ALIGN)  # at least one part, and parts are never empty
    if len(holes) > HOLES_MAX:
        holes = sorted(sorted(holes, key=lambda h: -h[1])[:HOLES_MAX])
    stored = total - sum(n for _, n in holes)
    sizes = [min(PART_SIZE, stored - k) for k in range(0, stored, PART_SIZE)]
    if len(sizes) > PART_MAX:
        raise Error("%d parts of data, the runtime reads at most %d" % (len(sizes), PART_MAX))
    return offs, total, sizes, holes


def index_bytes(entries, offs, total, sizes, holes=()):
    out = bytearray(MAGIC_HOLES if holes else MAGIC)
    out += struct.pack("<IIQ", len(entries), len(sizes), total)
    for s in sizes:
        out += struct.pack("<Q", s)
    if holes:
        out += struct.pack("<II", len(holes), 0)
        for h in holes:
            out += struct.pack("<QQ", *h)
    for (rel, size, _, is_dir), off in zip(entries, offs):
        out += bytes(-len(out) % 8)
        p = rel.encode("utf-8")
        out += struct.pack("<QQHH", off, 0 if is_dir else size, DIR_FLAG if is_dir else 0, len(p))
        out += p
    return bytes(out)


def up_to_date(out, src, tree_digest, sizes):
    try:
        with open(os.path.join(out, RECORD)) as f:
            rec = json.load(f)
    except (OSError, ValueError):
        return False
    if (rec.get("source") != os.path.abspath(src) or rec.get("tree") != tree_digest or
            rec.get("parts") != sizes):
        return False
    if not os.path.isfile(os.path.join(out, INDEX)):
        return False
    return all(os.path.getsize(os.path.join(out, str(k))) == s if os.path.isfile(
        os.path.join(out, str(k))) else False for k, s in enumerate(sizes))


class Parts:
    """The data written to the part files of out, sizes long."""

    def __init__(self, out, sizes, log, hear=None):
        self.out, self.sizes, self.log, self.hear = out, sizes, log, hear
        self.k, self.left, self.f = -1, 0, None

    def write(self, buf):
        view = memoryview(buf)
        while len(view):
            if self.f is None:
                self.k += 1
                self.left = self.sizes[self.k]
                self.f = open(os.path.join(self.out, "%d.o2n-part" % self.k), "wb")
            n = min(self.left, len(view))
            self.f.write(view[:n])
            if self.hear:
                self.hear(n)
            view = view[n:]
            self.left -= n
            if not self.left:
                self.f.close()
                self.f = None
                os.replace(os.path.join(self.out, "%d.o2n-part" % self.k),
                           os.path.join(self.out, str(self.k)))
                self.log("romfs pack: part %d done (%d of %d)" %
                         (self.k, self.k + 1, len(self.sizes)))

    def zeros(self, n):
        while n:
            self.write(bytes(min(n, CHUNK)))
            n -= min(n, CHUNK)

    def copy(self, path, at, n):
        with open(path, "rb") as f:
            f.seek(at)
            while n:
                buf = f.read(min(n, CHUNK))
                if not buf:
                    raise Error("%s changed while it was packed" % path)
                self.write(buf)
                n -= len(buf)

    def close(self):
        if self.f:
            self.f.close()


def build(src, out, log=print, skip=(), movies=None, pictures=None, placeholders=None,
          hear=None):
    """Packs src (without the files named in skip) into out, with the files
    of the packs movies and pictures in place of its own and without the
    shaders placeholders takes out, unless out holds that pack already.
    hear(n), when given, is told each n bytes written.
    Returns (part sizes, written: whether anything was written)."""
    if not os.path.isdir(src):
        raise Error("%s is not a folder" % src)
    entries = tree(src, skip)
    replace = replacements(src, movies, pictures, placeholders, log)
    offs, total, sizes, holes = layout(entries, replace)
    tree_digest = digest(entries, replace)
    if up_to_date(out, src, tree_digest, sizes):
        return sizes, False
    entries = [(rel, replace[rel][0] if rel in replace else size, date, is_dir)
               for rel, size, date, is_dir in entries]
    os.makedirs(out, exist_ok=True)
    # The index goes first, so no stale index stays beside new parts.
    for n in (INDEX, RECORD):
        try:
            os.unlink(os.path.join(out, n))
        except FileNotFoundError:
            pass
    files = sorted((off, rel, size) for (rel, size, _, is_dir), off in zip(entries, offs)
                   if not is_dir)
    log("romfs pack: %d files%s, %.2f GiB -> %s (%d part%s)" %
        (len(files), ", %d of them changed" % len(replace) if replace else "",
         sum(sizes) / (1 << 30), out, len(sizes), "" if len(sizes) == 1 else "s"))
    w, pos = Parts(out, sizes, log, hear), 0  # pos: the offset in the data
    left_out = {off for off, _ in holes}
    try:
        for off, rel, size in files:
            w.zeros(off - pos)
            pos = off
            whole = [(os.path.join(src, *rel.split("/")), 0, size)]
            for path, at, n in replace[rel][1] if rel in replace else whole:
                if callable(path):
                    w.write(path())
                elif path is not None:
                    w.copy(path, at, n)
                elif pos not in left_out:
                    w.zeros(n)
                pos += n
        w.zeros(total - pos)
    finally:
        w.close()
    for name in os.listdir(out):
        if name.isdigit() and int(name) >= len(sizes):
            os.unlink(os.path.join(out, name))  # a part of an earlier, larger pack
    tmp = os.path.join(out, INDEX + ".o2n-part")
    with open(tmp, "wb") as f:
        f.write(index_bytes(entries, offs, total, sizes, holes))
    os.replace(tmp, os.path.join(out, INDEX))
    with open(os.path.join(out, RECORD), "w") as f:
        json.dump({"source": os.path.abspath(src), "tree": tree_digest, "parts": sizes}, f)
    return sizes, True


def read_index(path):
    """read_whole_index without the holes."""
    return read_whole_index(path)[:2]


def read_whole_index(path):
    """(part sizes, [(path, offset, size, is a folder)], [(offset, length)
    of each hole]) of an index; Error for a damaged one. The same checks as
    the runtime's parser."""
    with open(path, "rb") as f:
        d = f.read()
    if len(d) < 0x18 or d[:8] not in (MAGIC, MAGIC_HOLES):
        raise Error("%s: not a packed RomFS index" % path)
    count, nparts, total = struct.unpack_from("<IIQ", d, 8)
    if not 0 < nparts <= PART_MAX or len(d) < 0x18 + 8 * nparts or count > MAX_ENTRIES:
        raise Error("%s: bad counts" % path)
    sizes = list(struct.unpack_from("<%dQ" % nparts, d, 0x18))
    at, holes, end = 0x18 + 8 * nparts, [], -1
    if d[:8] == MAGIC_HOLES:
        n = struct.unpack_from("<I", d, at)[0] if len(d) >= at + 8 else 0
        at += 8
        if not 0 < n <= HOLES_MAX or len(d) < at + 16 * n:
            raise Error("%s: bad hole list" % path)
        for _ in range(n):
            off, length = struct.unpack_from("<QQ", d, at)
            if off <= end or not length or off + length > total:
                raise Error("%s: a hole out of place" % path)
            holes.append((off, length))
            end = off + length
            at += 16
    if (sum(sizes) + sum(n for _, n in holes) != total or
            any(not 0 < s < 1 << 32 for s in sizes)):
        raise Error("%s: the part sizes do not add up" % path)
    out = []
    for i in range(count):
        at += -at % 8
        if at + 20 > len(d):
            raise Error("%s: entry %d is cut short" % (path, i))
        off, size, flags, n = struct.unpack_from("<QQHH", d, at)
        rel = d[at + 20:at + 20 + n].decode("utf-8")
        is_dir = bool(flags & DIR_FLAG)
        if (flags & ~DIR_FLAG or not rel or len(rel.encode("utf-8")) != n or
                (is_dir and (off or size)) or (not is_dir and off + size > total)):
            raise Error("%s: entry %d is damaged" % (path, i))
        out.append((rel, off, size, is_dir))
        at += 20 + n
    if at != len(d):
        raise Error("%s: bytes after the last entry" % path)
    return sizes, out, holes


def main(argv):
    packs = {}
    while len(argv) > 2 and argv[0] in ("--movies", "--pictures", "--placeholders"):
        packs[argv[0][2:]] = argv[1]
        argv = argv[2:]
    if len(argv) != 2 or argv[0].startswith("--"):
        print(__doc__, file=sys.stderr)
        return 2
    try:
        sizes, written = build(argv[0], argv[1], **packs)
    except (Error, OSError) as e:
        print("o2n_romfs_pack: error: %s" % e, file=sys.stderr)
        return 1
    if not written:
        print("romfs pack: %s is up to date (%d part%s)" %
              (argv[1], len(sizes), "" if len(sizes) == 1 else "s"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
