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

import argparse
from contextlib import contextmanager, ExitStack
from dataclasses import dataclass
import functools
import hashlib
import itertools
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

    block_size: int = 0
    table_offset: int = 0

    def chunks(self):
        return ((f"{self.id}.{i:03d}", size) for i, size in enumerate(self.sizes))

    def encode(self):
        lines = [f"format = {FORMAT}", f"id = {self.id}", f"total_size = {self.total_size}",
                 f"chunk_size = {self.chunk_size}", f"chunks = {len(self.sizes)}"]
        if self.block_size:
            lines[0] = "format = o2n-romfs-img-v2"
            lines.extend(("compression = lz4", f"block_size = {self.block_size}",
                          f"table_offset = {self.table_offset}"))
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

    version = values.pop("format", "")
    if version not in (FORMAT, "o2n-romfs-img-v2"):
        raise ValueError("unknown RomFS image manifest format")
    image_id = values.pop("id", "")
    if not re.fullmatch(r"[0-9a-f]{16}", image_id):
        raise ValueError("invalid RomFS image ID")
    total = number("total_size", (1 << 64) - 1)
    chunk_size = number("chunk_size", MAX_CHUNK_SIZE)
    sizes = tuple(number(f"chunk_{i}", chunk_size) for i in range(number("chunks", MAX_CHUNKS)))
    stored, block, table = total, 0, 0
    if version != FORMAT:
        block = number("block_size", BLOCK)
        table = number("table_offset", (1 << 64) - 1)
        if values.pop("compression", "") != "lz4" or not valid_block(block) or table > total:
            raise ValueError("invalid v2 compression")
        stored = table + ((total + block - 1) // block) * RECORD_V2.size
    if values or sum(sizes) != stored:
        raise ValueError("RomFS image manifest keys or total size do not match the chunks")
    return Manifest(image_id, total, chunk_size, sizes, block, table)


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
                if len(self.paths) >= MAX_CHUNKS:
                    raise ValueError("too many physical RomFS chunks")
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


# v2 concatenates physical chunks, then addresses the logical Horizon image
# in independent blocks. Payloads start at byte zero. At table_offset are
# ceil(total_size/block_size) little-endian <QII> records (physical offset,
# stored length, decoded length). Equal lengths mean raw, otherwise raw LZ4
# block syntax without a size prefix. No padding, frame or per-block header.
RECORD_V2 = struct.Struct("<QII")


def valid_block(size):
    return 4096 <= size <= BLOCK and size & (size - 1) == 0


@functools.lru_cache(maxsize=1)
def _lz4():
    try:
        import lz4.block
        return lz4.block
    except ImportError:
        import ctypes as c
        import ctypes.util
        name = ctypes.util.find_library("lz4") or ctypes.util.find_library("liblz4")
        if not name:
            raise ValueError("install Python lz4 or put liblz4 on PATH") from None
        lib = c.CDLL(name)
        for fn in (lib.LZ4_compress_default, lib.LZ4_decompress_safe):
            fn.argtypes = (c.c_char_p, c.c_char_p, c.c_int, c.c_int)
            fn.restype = c.c_int

        class Native:
            @staticmethod
            def compress(data, store_size=False):
                buf = c.create_string_buffer(lib.LZ4_compressBound(len(data)))
                n = lib.LZ4_compress_default(data, buf, len(data), len(buf))
                return buf[:n] if n else data

            @staticmethod
            def decompress(data, uncompressed_size):
                buf = c.create_string_buffer(uncompressed_size)
                if lib.LZ4_decompress_safe(data, buf, len(data), len(buf)) != len(buf):
                    raise ValueError("invalid LZ4 block")
                return buf.raw

        return Native


class _Compressed:
    def __init__(self, sink, size):
        self.sink, self.size, self.offset = sink, size, 0
        self.pending, self.table = bytearray(), bytearray()

    def flush_block(self):
        raw = bytes(self.pending)
        packed = _lz4().compress(raw, store_size=False)
        if len(packed) >= len(raw) - 64:
            packed = raw
        self.table.extend(RECORD_V2.pack(self.sink.offset, len(packed), len(raw)))
        self.sink.write(packed)
        self.pending.clear()

    def write(self, data):
        self.offset += len(data)
        view = memoryview(data)
        while view:
            n = min(self.size - len(self.pending), len(view))
            self.pending.extend(view[:n])
            view = view[n:]
            if len(self.pending) == self.size:
                self.flush_block()

    def finish(self):
        if self.pending:
            self.flush_block()
        table_offset = self.sink.offset
        self.sink.write(self.table)
        return table_offset


class ImageReader:
    """Random logical byte access and full structural verification of v1/v2."""

    def __init__(self, manifest):
        path = Path(manifest)
        self.manifest = m = parse_manifest(path.read_bytes())
        self.paths = [path.parent / name for name, _ in m.chunks()]
        self.ends = list(itertools.accumulate(m.sizes))
        if any(p.stat().st_size != size for p, size in zip(self.paths, m.sizes)):
            raise ValueError("RomFS chunk size mismatch")
        if m.block_size:
            self.table = self._physical(m.table_offset, self.ends[-1] - m.table_offset)
            pos = 0
            for i, (at, stored, raw) in enumerate(RECORD_V2.iter_unpack(self.table)):
                if (at != pos or raw != min(m.block_size, m.total_size - i * m.block_size)
                        or not 0 < stored <= raw or stored != raw and stored >= raw - 64):
                    raise ValueError("invalid v2 block record")
                pos += stored
            if pos != m.table_offset:
                raise ValueError("invalid v2 payload size")

    def _physical(self, start, size):
        data = bytearray()
        for path, end in zip(self.paths, self.ends):
            if start >= end:
                continue
            n = min(end - start, size)
            with path.open("rb") as src:
                src.seek(start - end, 2)
                data.extend(src.read(n))
            size -= n
            start += n
            if not size:
                break
        return bytes(data)

    def read(self, offset, size):
        m = self.manifest
        if min(offset, size) < 0 or offset + size > m.total_size:
            raise ValueError("invalid image range")
        if not m.block_size or not size:
            return self._physical(offset, size) if size else b""
        # Coalesce a logical request into one contiguous physical read.
        first = offset // m.block_size
        last = (offset + size - 1) // m.block_size
        begin = RECORD_V2.unpack_from(self.table, RECORD_V2.size * first)[0]
        end, final_size, _ = RECORD_V2.unpack_from(self.table, RECORD_V2.size * last)
        payload = self._physical(begin, end + final_size - begin)
        data = bytearray()
        while size:
            i, skip = divmod(offset, m.block_size)
            at, stored, raw = RECORD_V2.unpack_from(self.table, RECORD_V2.size * i)
            block = payload[at - begin:at - begin + stored]
            if stored != raw:
                block = _lz4().decompress(block, uncompressed_size=raw)
            if len(block) != raw:
                raise ValueError("wrong decoded size")
            take = min(size, raw - skip)
            data.extend(block[skip:skip + take])
            size -= take
            offset += take
        return bytes(data)

    def files(self):
        header = struct.unpack("<10Q", self.read(0, 80))
        if header[0] != 80:
            raise ValueError("invalid base RomFS header")
        dirs, files = self.read(*header[3:5]), self.read(*header[7:9])
        parents, result = {}, {}
        for table, fixed in ((dirs, 24), (files, 32)):
            pos = 0
            while pos < len(table):
                if pos + fixed > len(table):
                    raise ValueError("truncated base metadata")
                parent = struct.unpack_from("<I", table, pos)[0]
                n = struct.unpack_from("<I", table, pos + fixed - 4)[0]
                name = table[pos + fixed:pos + fixed + n]
                if len(name) != n or parent and parent not in parents:
                    raise ValueError("invalid base metadata")
                path = parents.get(parent, b"")
                path = path + b"/" + name if path else name
                if fixed == 24:
                    parents[pos] = path
                else:
                    off, size = struct.unpack_from("<QQ", table, pos + 8)
                    result[path] = header[9] + off, size
                pos += fixed + _align(n, 4)
        return result


def _build(files, out, chunk_size, layout, fingerprint, report, block_size=0, reader=None):
    header, tables, meta_start, total = layout
    count = (total + chunk_size - 1) // chunk_size
    if not block_size and count > MAX_CHUNKS:
        raise ValueError(f"RomFS image needs {count} chunks, maximum is {MAX_CHUNKS}")
    image_id = secrets.token_hex(8)
    manifest = None
    sink = _ChunkWriter(out, image_id, chunk_size)
    writer = _Compressed(sink, block_size) if block_size else sink
    published = False
    try:
        try:
            writer.write(header)
            for path, stamp in files.values():
                writer.write(bytes(-writer.offset % 16))
                if isinstance(path, bytes):
                    for data in reader.iter_bytes(path.decode()):
                        writer.write(data)
                        report(f"Packing RomFS ({writer.offset:,} / {total:,} bytes)")
                    continue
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
            table_at = writer.finish() if block_size else 0
        finally:
            sink.close()
        sizes = tuple(path.stat().st_size for path in sink.paths)
        manifest = Manifest(image_id, total, chunk_size, sizes, block_size, table_at)
        _atomic_write(out / CACHE, json.dumps({"id": image_id, "fingerprint": fingerprint}).encode())
        _atomic_write(out / MANIFEST, manifest.encode())
        published = True
    finally:
        if not published and (manifest is None or _read_manifest(out / MANIFEST) != manifest):
            for path in sink.paths:
                path.unlink(missing_ok=True)
    return manifest


def _hot_files(log, files):
    ordered = {}
    with open(log, encoding="utf-8-sig", errors="replace") as stream:
        for line in stream:
            value = line.strip().replace("\\", "/")
            match = re.search(r"(?:first read of |bytes of |opening |romfs:/+|rom:/+)(.+?)(?: at \+|: 0x| \(at |$)", value)
            if match:
                value = match[1]
            name = re.sub(r"^(?:romfs|rom):", "", value.strip('"')).lstrip("/").encode()
            if name in files:
                ordered[name] = files[name]
    ordered.update(files)
    return ordered


def _virtual(reader, hidden):
    dirs, files = {b""}, {}
    stamp = _file_stamp(os.stat(reader.archive.path))
    for path in sorted(reader.dirs):
        name = path.encode()
        if len(name) >= 0x300:
            raise ValueError("RomFS directory path too long")
        if name not in hidden and name.rpartition(b"/")[0] in dirs:
            dirs.add(name)
    for path, size in reader.iter_files():
        name = path.encode()
        if len(name) >= 0x300:
            raise ValueError("RomFS path too long")
        if name not in hidden and name.rpartition(b"/")[0] in dirs:
            files[name] = name, (size, *stamp[1:])
    return sorted(dirs), dict(sorted(files.items()))


def _different(base, entry, path, stamp):
    if not entry or entry[1] != stamp[0]:
        return True
    with open(path, "rb") as f:
        for offset in range(0, stamp[0], BLOCK):
            size = min(BLOCK, stamp[0] - offset)
            if f.read(size) != base.read(entry[0] + offset, size):
                return True
    return False


@contextmanager
def packed_image(root, out_dir, *, hide=(), overrides=(), chunk_size=DEFAULT_CHUNK,
                 progress=print, layout_log=None, compress=None, block_size=65536,
                 nup=None, keys=None, base_manifest=None):
    """Build or reuse an image and hold its cache lock while the caller uses it."""
    if not 1 <= chunk_size <= MAX_CHUNK_SIZE:
        raise ValueError("RomFS chunk size must be between 1 and 0xFFFFFFFF bytes")
    if compress not in (None, "lz4") or compress and not valid_block(block_size):
        raise ValueError("LZ4 block size must be a power of two from 4096 to 4194304")
    block_size = block_size if compress else 0
    root, out = Path(nup or root).resolve(), Path(out_dir).resolve()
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
    with file_lock(out / ".pack.lock"), ExitStack() as stack:
        report("Scanning RomFS", force=True)
        reader = None
        salt = ""
        if nup:
            from o2n_nup import StreamingNupReader
            reader = stack.enter_context(StreamingNupReader(root, keys))
            dirs, files = _virtual(reader, hidden)
            salt = reader.archive.toc_sha
        elif base_manifest:
            dirs, files = [b""], {}
        else:
            dirs, files = _scan(root, hidden, report)
        replaced = set()
        for folder in overrides:
            _, candidates = _scan(folder, hidden, report)
            for path in (candidates if base_manifest else files.keys() & candidates.keys()):
                files[path] = candidates[path]
                replaced.add(path)
        if base_manifest:
            base = ImageReader(base_manifest)
            index = base.files()
            salt = base.manifest.id
            files = {k: v for k, v in sorted(files.items()) if _different(base, index.get(k), *v)}
            parents = {b""}
            for path in files:
                while b"/" in path:
                    path = path.rpartition(b"/")[0]
                    parents.add(path)
            if parents & files.keys():
                raise ValueError("overlay file conflicts with directory")
            dirs = sorted(parents)
        if layout_log:
            files = _hot_files(layout_log, files)
        fingerprint = _fingerprint(dirs, files, hidden, chunk_size, replaced)
        if salt or block_size:
            fingerprint += f":{salt}:{block_size}"
        previous = _read_manifest(out / MANIFEST)
        if previous and _matches_cache(out, previous, fingerprint):
            report(f"Reusing packed RomFS image {previous.id}", force=True)
            yield previous
            return
        layout = _layout(dirs, files)
        report(f"Packing RomFS ({len(files):,} files, {layout[-1]:,} bytes)", force=True)
        manifest = _build(files, out, chunk_size, layout, fingerprint, report, block_size, reader)
        if previous:
            for name, _ in previous.chunks():
                (out / name).unlink(missing_ok=True)
        report(f"Packed RomFS image {manifest.id} ({len(manifest.sizes)} chunks)", force=True)
        yield manifest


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


def walk_romfs(src):
    def fail(error):
        raise error

    return os.walk(src, onerror=fail)


def tree(src, skip=()):
    """The files and empty folders of src in the runtime's order: [(path
    relative to src, size, date in ns, is a folder)]; files named in skip
    and macOS' own left out (a folder with nothing else counts as empty)."""
    out = []
    for dirpath, dirs, names in walk_romfs(src):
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
        with tempfile.TemporaryDirectory() as work:
            found, _ = o2n_movies.scan_movies(src, o2n_movies.saved_modules(src, []), work)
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


def layout(entries, replace=None, *, include_holes=False):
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
    return (offs, total, sizes, holes) if include_holes else (offs, total, sizes)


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
    offs, total, sizes, holes = layout(entries, replace, include_holes=True)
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


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv[:1] == ["pack-overlay"] and "--base-manifest" in argv:
        argv[0] = "--overlay-only"
    parser.add_argument("--nup")
    parser.add_argument("--keys")
    parser.add_argument("--layout-log")
    parser.add_argument("--compress", choices=["lz4"])
    parser.add_argument("--block-size", type=int, default=65536)
    parser.add_argument("--base-manifest")
    parser.add_argument("--overlay-only", action="store_true")
    parser.add_argument("--out")
    parser.add_argument("romfs", nargs="?", help="source RomFS folder")
    parser.add_argument("out_dir", nargs="?", help="directory for chunks and manifest.ini")
    parser.add_argument("--hide", action="append", default=[], help="exclude an exact relative path")
    parser.add_argument("--override", action="append", default=[], metavar="DIR",
                        help="replace matching source files, with the last directory taking precedence")
    parser.add_argument("--chunk-size", type=lambda n: int(n, 0), default=DEFAULT_CHUNK)
    parser.add_argument("--pack", action="store_true", help="write an index and numbered parts")
    args = parser.parse_args(argv)
    if args.nup or args.overlay_only:
        args.out_dir = args.out or args.out_dir or args.romfs
        args.romfs = args.nup or args.base_manifest
    elif args.out:
        args.out_dir = args.out
    if not args.romfs or not args.out_dir:
        parser.error("input and output are required")
    if args.overlay_only and (not args.override or not args.base_manifest or args.nup):
        parser.error("overlay needs --base-manifest and --override")
    if args.base_manifest and not args.overlay_only:
        parser.error("--base-manifest requires --overlay-only")
    if args.pack:
        if args.nup or args.overlay_only or args.compress or args.layout_log:
            parser.error("these options require a Horizon image")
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
        from o2n_nup import Error as ContainerError
        out = Path(args.out_dir)
        image = out / "romfs.overlay.o2n-img" if args.overlay_only else out
        with packed_image(args.romfs, image, hide=args.hide, overrides=args.override,
                          chunk_size=args.chunk_size, layout_log=args.layout_log,
                          compress=args.compress, block_size=args.block_size, nup=args.nup,
                          keys=args.keys, base_manifest=args.base_manifest,
                          progress=lambda line: print(line, flush=True)) as manifest:
            if args.overlay_only:
                base = parse_manifest(Path(args.base_manifest).read_bytes())
                _atomic_write(out / "overlay-manifest.ini",
                              (f"format = o2n-romfs-overlay-v1\nbase_id = {base.id}\n"
                               f"id = {manifest.id}\nimage = {image.name}\n").encode("ascii"))
    except (OSError, ValueError, ContainerError) as e:
        parser.exit(1, f"o2n-romfs-pack: {e}\n")


if __name__ == "__main__":
    main()
