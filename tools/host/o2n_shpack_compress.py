"""Compress one translated v1 pack part for deployment. Requires python-lz4."""
import argparse
import hashlib
from pathlib import Path
import struct
import tempfile

HEADER = struct.Struct('<8sII')
INDEX = struct.Struct('<QII')
SIZE = struct.Struct('<I')
MAX_ENTRY = 64 << 20


def entries(stream, magic):
    end = stream.seek(0, 2)
    stream.seek(0)
    version, count, scratch = HEADER.unpack(stream.read(HEADER.size))
    if version != magic or not 0 < count <= 1 << 20:
        raise ValueError('invalid shader pack header')
    start = HEADER.size + INDEX.size * count
    data = stream.read(count * INDEX.size)
    if len(data) != start - HEADER.size:
        raise ValueError('short shader index')
    rows = list(INDEX.iter_unpack(data))
    last = -1
    for key, off, size in rows:
        if key <= last or off < start or off % 8 or off + size > end or not 0 < size <= MAX_ENTRY:
            raise ValueError('invalid shader index')
        last = key
    return scratch, rows


def payload(stream, row):
    _, off, size = row
    stream.seek(off)
    data = stream.read(size)
    if len(data) != size:
        raise ValueError('short shader read')
    return data


def compress(source, output):
    import lz4.block
    if output.exists() or source.resolve() == output.resolve():
        raise FileExistsError(output)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        path = Path(temp) / 'compressed'
        with source.open('rb') as src, path.open('w+b') as dst:
            scratch, rows = entries(src, b'O2NSHPK1')
            dst.write(HEADER.pack(b'O2NSHPK2', len(rows), scratch))
            dst.seek(INDEX.size * len(rows), 1)
            seen = {}
            index = bytearray()
            for row in rows:
                data = payload(src, row)
                if len(data) < 32:
                    raise ValueError('short module')
                digest = hashlib.sha256(data).digest()
                if digest not in seen:
                    block = lz4.block.compress(data, mode='high_compression', compression=9,
                                               store_size=True)
                    if len(block) > MAX_ENTRY:
                        raise ValueError('oversized compressed entry')
                    dst.write(bytes(-dst.tell() % 8))
                    seen[digest] = dst.tell(), len(block)
                    dst.write(block)
                index.extend(INDEX.pack(row[0], *seen[digest]))
            dst.seek(HEADER.size)
            dst.write(index)
            meta, packed = entries(dst, b'O2NSHPK2')
            if meta != scratch or len(rows) != len(packed):
                raise ValueError('metadata mismatch')
            for a, b in zip(rows, packed):
                block = payload(dst, b)
                if (a[0] != b[0] or SIZE.unpack_from(block)[0] != a[2] or
                        lz4.block.decompress(block) != payload(src, a)):
                    raise ValueError('shader round trip failed')
        path.rename(output)
    return len(rows), len(seen)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    total, unique = compress(args.source, args.output)
    print(f'{total} shaders verified, {unique} distinct blocks, {args.output.stat().st_size} bytes')
