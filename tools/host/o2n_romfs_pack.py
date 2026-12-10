"""Build a Horizon RomFS image directly into SD-card-sized chunks."""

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


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("romfs", help="source RomFS folder")
    parser.add_argument("out_dir", help="directory for chunks and manifest.ini")
    parser.add_argument("--hide", action="append", default=[], help="exclude an exact relative path")
    parser.add_argument("--override", action="append", default=[], metavar="DIR",
                        help="replace matching source files, with the last directory taking precedence")
    parser.add_argument("--chunk-size", type=lambda n: int(n, 0), default=DEFAULT_CHUNK)
    args = parser.parse_args(argv)
    try:
        with packed_image(args.romfs, args.out_dir, hide=args.hide, overrides=args.override,
                          chunk_size=args.chunk_size,
                          progress=lambda line: print(line, flush=True)):
            pass
    except (OSError, ValueError) as e:
        parser.exit(1, f"o2n-romfs-pack: {e}\n")


if __name__ == "__main__":
    main()
