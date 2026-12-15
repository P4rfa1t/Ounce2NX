#!/usr/bin/env python3
"""Build a split Horizon RomFS image or an indexed SD card pack (--pack)."""

import argparse
from contextlib import contextmanager
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import stat
import struct
import sys
import tempfile
import time

if __name__ == "__main__":
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from o2n_zbic import file_lock


IMAGE_DIR = "romfs.o2n-img"
MANIFEST = "manifest.ini"
FORMAT = "o2n-romfs-img-v1"
MAX_MANIFEST = 4096
DEFAULT_CHUNK = 0x7FFF0000
MAX_CHUNKS = 64
MAX_CHUNK_SIZE = 0xFFFFFFFF
CACHE = ".pack_cache.json"
PARTITION = 0x200
NONE = 0xFFFFFFFF
BLOCK = 4 << 20


@dataclass(frozen=True)
class Manifest:
    id: str
    total_size: int
    chunk_size: int
    sizes: tuple

    def chunks(self):
        return ((f"{self.id}.{i:03d}", size) for i, size in enumerate(self.sizes))

    def encode(self):
        lines = [f"format = {FORMAT}", f"id = {self.id}", f"total_size = {self.total_size}",
                 f"chunk_size = {self.chunk_size}", f"chunks = {len(self.sizes)}"]
        lines.extend(f"chunk_{i} = {size}" for i, size in enumerate(self.sizes))
        return ("\n".join(lines) + "\n").encode("ascii")


def parse_manifest(data):
    """Parse the same ASCII manifest as o2n_romfs_img_manifest_parse."""
    if len(data) > MAX_MANIFEST:
        raise ValueError("RomFS image manifest is too large")
    values = {}
    for line in data.decode("ascii").split("\n"):
        if not line.strip(" \t\r"):
            continue
        key, eq, value = line.partition("=")
        key = key.strip(" \t\r")
        if not eq or key in values:
            raise ValueError("invalid or duplicate RomFS image manifest key")
        values[key] = value.strip(" \t\r")

    def number(key, limit):
        value = values.pop(key, "")
        if not re.fullmatch(r"[0-9]+", value) or not 0 < int(value) <= limit:
            raise ValueError(f"invalid RomFS image manifest {key}")
        return int(value)

    if values.pop("format", "") != FORMAT:
        raise ValueError("unknown RomFS image manifest format")
    image_id = values.pop("id", "")
    if not re.fullmatch(r"[0-9a-f]{16}", image_id):
        raise ValueError("invalid RomFS image ID")
    total = number("total_size", (1 << 64) - 1)
    chunk_size = number("chunk_size", MAX_CHUNK_SIZE)
    sizes = tuple(number(f"chunk_{i}", chunk_size) for i in range(number("chunks", MAX_CHUNKS)))
    if values or sum(sizes) != total:
        raise ValueError("RomFS image manifest keys or total size do not match the chunks")
    return Manifest(image_id, total, chunk_size, sizes)


def _align(n, alignment):
    return (n + alignment - 1) & -alignment


def _buckets(n):
    if n < 19:
        return max(3, n | 1)
    while any(n % p == 0 for p in (2, 3, 5, 7, 11, 13, 17)):
        n += 1
    return n


def _hash(parent, name):
    h = parent ^ 123456789
    for byte in name:
        h = ((h >> 5) | ((h << 27) & NONE)) ^ byte
    return h


def _file_stamp(info):
    # Windows scandir and fstat can report different meanings for st_ctime.
    change = getattr(info, "st_birthtime_ns", 0) if os.name == "nt" else info.st_ctime_ns
    return info.st_size, info.st_mtime_ns, change


def exceeds_file_count(root, limit):
    """Stop the auto-mode probe as soon as the loose tree exceeds the limit."""
    count, pending = 0, [root]
    while pending:
        with os.scandir(pending.pop()) as entries:
            for entry in entries:
                if entry.is_dir(follow_symlinks=False):
                    pending.append(entry.path)
                else:
                    count += 1
                    if count > limit:
                        return True
    return False


def _scan(root, hidden, report):
    files, dirs = {}, {b""}
    pending = [(root, b"")]
    while pending:
        folder, prefix = pending.pop()
        empty = True
        with os.scandir(folder) as entries:
            for entry in entries:
                empty = False
                name = entry.name.encode("utf-8")
                rel = prefix + name
                if rel in hidden:
                    continue
                if len(rel) >= 0x300:
                    raise ValueError(f"RomFS path is too long: {os.fsdecode(rel)}")
                info = entry.stat(follow_symlinks=False)
                if getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                    raise ValueError(f"RomFS image needs a real file or directory: {entry.path}")
                if stat.S_ISDIR(info.st_mode):
                    pending.append((entry.path, rel + b"/"))
                elif stat.S_ISREG(info.st_mode):
                    files[rel] = (entry.path, _file_stamp(info))
                else:
                    raise ValueError(f"RomFS image needs a real file or directory: {entry.path}")
                report(f"Scanning RomFS ({len(files):,} files)")
        if empty and prefix:
            dirs.add(prefix[:-1])
    # The loose runtime only passes files and physically empty directories
    # to the builder. Directories emptied by a hide rule are inferred from
    # whatever entries survive underneath them.
    for path in list(dirs) + list(files):
        while b"/" in path:
            path = path.rpartition(b"/")[0]
            if path in dirs:
                break
            dirs.add(path)
    return sorted(dirs), dict(sorted(files.items()))


def _fingerprint(dirs, files, hidden, chunk_size, replaced):
    digest = hashlib.sha256(f"{FORMAT}\0{chunk_size}\0".encode("ascii"))
    for kind, paths in ((b"H", sorted(hidden)), (b"D", dirs)):
        for path in paths:
            digest.update(kind + path + b"\0")
    for path, (source, stamp) in files.items():
        digest.update(b"F" + path + b"\0" + struct.pack("<Qqq", *stamp))
        if path in replaced:
            digest.update(b"O" + os.fsencode(source) + b"\0")
    return digest.hexdigest()


def _table(paths, fixed):
    size = 0
    entries = {}
    for path in paths:
        parent, _, name = path.rpartition(b"/")
        entries[path] = (size, parent, name)
        size += fixed + _align(len(name), 4)
    if size > NONE:
        raise ValueError("RomFS image entry table is too large")
    return entries, bytearray(size)


def _siblings(entries):
    first, siblings = {}, {}
    for path in reversed(entries):
        off, parent, _ = entries[path]
        siblings[path] = first.get(parent, NONE)
        if path:
            first[parent] = off
    return first, siblings


def _layout(dirs, files):
    dir_entries, dir_meta = _table(dirs, 0x18)
    file_entries, file_meta = _table(files, 0x20)
    dir_heads = [NONE] * _buckets(len(dirs))
    file_heads = [NONE] * _buckets(len(files))
    first_dir, dir_sibling = _siblings(dir_entries)
    first_file, file_sibling = _siblings(file_entries)
    for path, (off, parent, name) in dir_entries.items():
        parent_off = dir_entries[parent][0]
        bucket = _hash(parent_off, name) % len(dir_heads)
        struct.pack_into("<6I", dir_meta, off, parent_off, dir_sibling[path] if path else NONE,
                         first_dir.get(path, NONE), first_file.get(path, NONE),
                         dir_heads[bucket], len(name))
        dir_meta[off + 0x18:off + 0x18 + len(name)] = name
        dir_heads[bucket] = off

    data_end = 0
    for path, (off, parent, name) in file_entries.items():
        parent_off = dir_entries[parent][0]
        bucket = _hash(parent_off, name) % len(file_heads)
        size = files[path][1][0]
        data_end = _align(data_end, 16)
        struct.pack_into("<IIQQII", file_meta, off, parent_off, file_sibling[path], data_end,
                         size, file_heads[bucket], len(name))
        file_meta[off + 0x20:off + 0x20 + len(name)] = name
        file_heads[bucket] = off
        data_end += size

    tables = (struct.pack(f"<{len(dir_heads)}I", *dir_heads), dir_meta,
              struct.pack(f"<{len(file_heads)}I", *file_heads), file_meta)
    if sum(map(len, tables)) > NONE:
        raise ValueError("RomFS image metadata is too large")
    meta_start = offset = _align(PARTITION + data_end, 4)
    fields = [0x50]
    for table in tables:
        fields.extend((offset, len(table)))
        offset += len(table)
    header = struct.pack("<10Q", *fields, PARTITION)
    return header.ljust(PARTITION, b"\0"), tables, meta_start, offset


class _ChunkWriter:
    def __init__(self, out, image_id, chunk_size):
        self.out, self.id, self.chunk_size = out, image_id, chunk_size
        self.stream, self.offset, self.paths = None, 0, []

    def write(self, data):
        data = memoryview(data)
        while data:
            inner = self.offset % self.chunk_size
            if not inner:
                self.close()
                path = self.out / f"{self.id}.{len(self.paths):03d}"
                self.stream = path.open("xb")
                self.paths.append(path)
            size = min(len(data), self.chunk_size - inner)
            self.stream.write(data[:size])
            self.offset += size
            data = data[size:]

    def close(self):
        if self.stream is not None:
            stream, self.stream = self.stream, None
            stream.close()


def _atomic_write(path, data):
    temp = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=f".{path.name}.",
                                         delete=False) as out:
            temp = Path(out.name)
            out.write(data)
        temp.replace(path)
    finally:
        if temp is not None:
            temp.unlink(missing_ok=True)


def _read_manifest(path):
    try:
        with path.open("rb") as f:
            return parse_manifest(f.read(MAX_MANIFEST + 1))
    except (OSError, ValueError):
        return None


def _matches_cache(out, manifest, fingerprint):
    try:
        cache = json.loads((out / CACHE).read_bytes())
        return cache == {"id": manifest.id, "fingerprint": fingerprint} and all(
            (out / name).is_file() and (out / name).stat().st_size == size
            for name, size in manifest.chunks())
    except (OSError, ValueError):
        return False


def _build(files, out, chunk_size, layout, fingerprint, report):
    header, tables, meta_start, total = layout
    count = (total + chunk_size - 1) // chunk_size
    if count > MAX_CHUNKS:
        raise ValueError(f"RomFS image needs {count} chunks, maximum is {MAX_CHUNKS}")
    image_id = secrets.token_hex(8)
    sizes = (chunk_size,) * (count - 1) + (total - (count - 1) * chunk_size,)
    manifest = Manifest(image_id, total, chunk_size, sizes)
    writer = _ChunkWriter(out, image_id, chunk_size)
    published = False
    try:
        try:
            writer.write(header)
            for path, stamp in files.values():
                writer.write(bytes(-writer.offset % 16))
                with open(path, "rb") as f:
                    if _file_stamp(os.fstat(f.fileno())) != stamp:
                        raise ValueError(f"RomFS file changed during packing: {path}")
                    left = stamp[0]
                    while left:
                        data = f.read(min(left, BLOCK))
                        if not data:
                            raise ValueError(f"RomFS file ended during packing: {path}")
                        writer.write(data)
                        left -= len(data)
                        report(f"Packing RomFS ({writer.offset:,} / {total:,} bytes)")
                    if _file_stamp(os.fstat(f.fileno())) != stamp:
                        raise ValueError(f"RomFS file changed during packing: {path}")
            writer.write(bytes(meta_start - writer.offset))
            for table in tables:
                writer.write(table)
        finally:
            writer.close()
        _atomic_write(out / CACHE, json.dumps({"id": image_id, "fingerprint": fingerprint}).encode())
        _atomic_write(out / MANIFEST, manifest.encode())
        published = True
    finally:
        if not published and _read_manifest(out / MANIFEST) != manifest:
            for path in writer.paths:
                path.unlink(missing_ok=True)
    return manifest


@contextmanager
def packed_image(root, out_dir, *, hide=(), overrides=(), chunk_size=DEFAULT_CHUNK,
                 progress=print):
    """Build or reuse an image and hold its cache lock while the caller uses it."""
    if not 1 <= chunk_size <= MAX_CHUNK_SIZE:
        raise ValueError("RomFS chunk size must be between 1 and 0xFFFFFFFF bytes")
    root, out = Path(root).resolve(), Path(out_dir).resolve()
    overrides = tuple(Path(folder).resolve() for folder in overrides)
    for source in (root, *overrides):
        if out == source or source in out.parents or out in source.parents:
            raise ValueError("RomFS input and output must be separate directories")
    hidden = {path.encode("utf-8") for path in hide}
    last = 0.0

    def report(message, force=False):
        nonlocal last
        now = time.monotonic()
        if progress is not None and (force or now - last >= 0.5):
            progress(message)
            last = now

    out.mkdir(parents=True, exist_ok=True)
    with file_lock(out / ".pack.lock"):
        report("Scanning RomFS", force=True)
        dirs, files = _scan(root, hidden, report)
        replaced = set()
        for folder in overrides:
            _, candidates = _scan(folder, hidden, report)
            for path in files.keys() & candidates.keys():
                files[path] = candidates[path]
                replaced.add(path)
        fingerprint = _fingerprint(dirs, files, hidden, chunk_size, replaced)
        previous = _read_manifest(out / MANIFEST)
        if previous and _matches_cache(out, previous, fingerprint):
            report(f"Reusing packed RomFS image {previous.id}", force=True)
            yield previous
            return
        layout = _layout(dirs, files)
        report(f"Packing RomFS ({len(files):,} files, {layout[-1]:,} bytes)", force=True)
        manifest = _build(files, out, chunk_size, layout, fingerprint, report)
        if previous:
            for name, _ in previous.chunks():
                (out / name).unlink(missing_ok=True)
        report(f"Packed RomFS image {manifest.id} ({len(manifest.sizes)} chunks)", force=True)
        yield manifest


MAGIC = b"O2NRPAK1"       # O2N_ROMFS_PACK_MAGIC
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


def tree(src):
    """The files and empty folders of src in the runtime's order: [(path
    relative to src, size, date in ns, is a folder)]."""
    out = []
    for dirpath, dirs, names in os.walk(src):
        dirs.sort()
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


def digest(entries):
    h = hashlib.sha256()
    for rel, size, mtime, is_dir in entries:
        h.update(("%s\0%d\0%d\0%d\n" % (rel, size, mtime, is_dir)).encode("utf-8"))
    return h.hexdigest()


def layout(entries):
    """(offset of each entry in the data, the data's size, the parts' sizes)."""
    offs, at = [], 0
    for _, size, _, is_dir in entries:
        if is_dir:
            offs.append(0)
            continue
        at = (at + ALIGN - 1) // ALIGN * ALIGN
        offs.append(at)
        at += size
    total = max(at, ALIGN)  # at least one part, and parts are never empty
    sizes = [min(PART_SIZE, total - k) for k in range(0, total, PART_SIZE)]
    if len(sizes) > PART_MAX:
        raise Error("%d parts of data, the runtime reads at most %d" % (len(sizes), PART_MAX))
    return offs, total, sizes


def index_bytes(entries, offs, total, sizes):
    out = bytearray(MAGIC + struct.pack("<IIQ", len(entries), len(sizes), total))
    for s in sizes:
        out += struct.pack("<Q", s)
    for (rel, size, _, is_dir), off in zip(entries, offs):
        out += bytes(-len(out) % 8)
        p = rel.encode("utf-8")
        out += struct.pack("<QQHH", off, 0 if is_dir else size, DIR_FLAG if is_dir else 0, len(p))
        out += p
    return bytes(out)


def up_to_date(out, entries, sizes):
    try:
        with open(os.path.join(out, RECORD)) as f:
            rec = json.load(f)
    except (OSError, ValueError):
        return False
    if rec.get("tree") != digest(entries) or rec.get("parts") != sizes:
        return False
    if not os.path.isfile(os.path.join(out, INDEX)):
        return False
    return all(os.path.getsize(os.path.join(out, str(k))) == s if os.path.isfile(
        os.path.join(out, str(k))) else False for k, s in enumerate(sizes))


def build(src, out, log=print):
    """Packs src into out unless out holds a pack of the same tree. Returns
    (part sizes, written: whether anything was written)."""
    if not os.path.isdir(src):
        raise Error("%s is not a folder" % src)
    entries = tree(src)
    offs, total, sizes = layout(entries)
    if up_to_date(out, entries, sizes):
        return sizes, False
    os.makedirs(out, exist_ok=True)
    # The index goes first, so no stale index stays beside new parts.
    for n in (INDEX, RECORD):
        try:
            os.unlink(os.path.join(out, n))
        except FileNotFoundError:
            pass
    files = [(os.path.join(src, rel), size, off)
             for (rel, size, _, is_dir), off in zip(entries, offs) if not is_dir]
    log("romfs pack: %d files, %.2f GiB -> %s (%d part%s)" %
        (len(files), total / (1 << 30), out, len(sizes), "" if len(sizes) == 1 else "s"))
    fi = 0           # the next file to copy
    left = 0         # bytes of file fi still to copy
    src_f = None
    pos = 0          # offset in the data
    for k, part_size in enumerate(sizes):
        tmp = os.path.join(out, "%d.o2n-part" % k)
        end = pos + part_size
        with open(tmp, "wb") as dst:
            while pos < end:
                if src_f is None and fi < len(files) and files[fi][2] <= pos:
                    src_f = open(files[fi][0], "rb")
                    left = files[fi][1]
                if src_f is not None:
                    n = min(left, end - pos, CHUNK)
                    buf = src_f.read(n)
                    if len(buf) != n:
                        raise Error("%s changed while it was packed" % files[fi][0])
                    dst.write(buf)
                    pos += n
                    left -= n
                    if left == 0:
                        src_f.close()
                        src_f = None
                        fi += 1
                    continue
                gap = (files[fi][2] if fi < len(files) else total) - pos
                n = min(gap, end - pos)
                dst.write(bytes(n))
                pos += n
        os.replace(tmp, os.path.join(out, str(k)))
        log("romfs pack: part %d done (%d of %d)" % (k, k + 1, len(sizes)))
    for name in os.listdir(out):
        if name.isdigit() and int(name) >= len(sizes):
            os.unlink(os.path.join(out, name))  # a part of an earlier, larger pack
    tmp = os.path.join(out, INDEX + ".o2n-part")
    with open(tmp, "wb") as f:
        f.write(index_bytes(entries, offs, total, sizes))
    os.replace(tmp, os.path.join(out, INDEX))
    with open(os.path.join(out, RECORD), "w") as f:
        json.dump({"source": os.path.abspath(src), "tree": digest(entries), "parts": sizes}, f)
    return sizes, True


def read_index(path):
    """(part sizes, [(path, offset, size, is a folder)]) of an index; Error
    for a damaged one. The same checks as the runtime's parser."""
    with open(path, "rb") as f:
        d = f.read()
    if len(d) < 0x18 or d[:8] != MAGIC:
        raise Error("%s: not a packed RomFS index" % path)
    count, nparts, total = struct.unpack_from("<IIQ", d, 8)
    if not 0 < nparts <= PART_MAX or len(d) < 0x18 + 8 * nparts or count > MAX_ENTRIES:
        raise Error("%s: bad counts" % path)
    sizes = list(struct.unpack_from("<%dQ" % nparts, d, 0x18))
    if sum(sizes) != total or any(not 0 < s < 1 << 32 for s in sizes):
        raise Error("%s: the part sizes do not add up" % path)
    at, out = 0x18 + 8 * nparts, []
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
    return sizes, out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("romfs", help="source RomFS folder")
    parser.add_argument("out_dir", help="directory for chunks and manifest.ini")
    parser.add_argument("--hide", action="append", default=[], help="exclude an exact relative path")
    parser.add_argument("--override", action="append", default=[], metavar="DIR",
                        help="replace matching source files, with the last directory taking precedence")
    parser.add_argument("--chunk-size", type=lambda n: int(n, 0), default=DEFAULT_CHUNK)
    parser.add_argument("--pack", action="store_true", help="write an index and numbered parts")
    args = parser.parse_args(argv)
    if args.pack:
        if args.hide or args.override or args.chunk_size != DEFAULT_CHUNK:
            parser.error("--hide, --override and --chunk-size require the Horizon image format")
        try:
            sizes, written = build(args.romfs, args.out_dir)
        except (Error, OSError) as e:
            parser.exit(1, f"o2n-romfs-pack: {e}\n")
        if not written:
            print(f"romfs pack: {args.out_dir} is up to date ({len(sizes)} parts)")
        return
    try:
        with packed_image(args.romfs, args.out_dir, hide=args.hide, overrides=args.override,
                          chunk_size=args.chunk_size,
                          progress=lambda line: print(line, flush=True)):
            pass
    except (OSError, ValueError) as e:
        parser.exit(1, f"o2n-romfs-pack: {e}\n")


if __name__ == "__main__":
    main()
