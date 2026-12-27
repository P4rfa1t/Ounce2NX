#!/usr/bin/env python3
"""Shin'en's .tex files (a SHN! container with a texture, all its levels) at
the console's picture size, for tools/host/o2n_pictures.py.

A picture wider than the screen loses its largest levels while the next one is
still as wide as the screen: the levels it keeps are the file's own bytes. An
RGBA8 picture of the screen's shape that is still larger then is drawn again at
the screen's size, with all its levels.

The texture's record in the file is the game's texture object: +0xc width,
+0x10 height, +0x14 depth, +0x18 the last level, +0x20 format, +0x30 where its
data starts, +0x38 where its size and its layout are, whose first byte is the
block height."""
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))
import o2n_shextract as shx  # noqa: E402

TEX = b"TEX OUNC"
# The game's format numbers: a block's width and height, and its bytes.
BLOCKS = {0x0d: (4, 1, 16), 0x0e: (4, 1, 16), 0x1d: (4, 4, 8), 0x28: (4, 4, 16), 0x29: (4, 4, 16)}
RGBA8 = {0x0d: 0, 0x0e: 1}  # and whether they are sRGB
EXACT = 99.0                # dB of a picture whose levels are the file's own


def levels(w, h, count, fmt, top):
    """[(width, height, log2 of the block height, bytes)] of a texture's
    levels. top: the first level's block height; a smaller level gets half
    of it as long as it fits."""
    bx, by, size = BLOCKS[fmt]
    out = []
    for i in range(count):
        a, b = max(1, w >> i), max(1, h >> i)
        rows = (b + by - 1) // by
        while top and rows <= 4 << top:
            top -= 1
        tall = 8 << top
        out.append((a, b, top, ((a + bx - 1) // bx * size + 63) // 64 * 64 *
                    ((rows + tall - 1) // tall * tall)))
    return out


def drawn(o, gpu, first, want, srgb):
    """The levels of want drawn from the level first: (bytes, dB of the largest)."""
    w, h, top, size = first
    job = b"".join(struct.pack("<10I", 4, 1, w, h, top, a, b, bh, srgb | 2 | 16 | 4 << 8 | 1 << 16,
                               size) + gpu[:size] for a, b, bh, _ in want)
    r = subprocess.run([o.astc], input=struct.pack("<I", len(want)) + job, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE)
    if r.returncode:
        raise ValueError(r.stderr.decode("utf-8", "replace").strip() or "o2n-astc stopped")
    out, at, best = b"", 0, None
    for _, _, _, size in want:
        n, db = struct.unpack_from("<If", r.stdout, at)
        if n != size:
            raise ValueError("o2n-astc gave a level the wrong size")
        out += r.stdout[at + 8:at + 8 + n]
        at += 8 + n
        best = db if best is None else best
    return out, best


def smaller(d, o):
    """The file d with a smaller picture: (its new bytes, the bytes it takes in
    memory less, (from, to, dB)), or None when it stays as it is. o: width of the
    screen, height, and astc, o2n-astc's path."""
    data, table, gpu = shx.shn_blocks(d)
    if data[:8] != TEX or data.count(TEX) != 1:
        return None
    w, h, depth, last = struct.unpack_from("<4I", data, 0xc)
    fmt, = struct.unpack_from("<I", data, 0x20)
    at, info = struct.unpack_from("<2Q", data, 0x30)
    size, layout = struct.unpack_from("<2Q", data, info)
    if fmt not in BLOCKS or depth != 1 or at or size != len(gpu):
        return None
    old = levels(w, h, last + 1, fmt, layout & 0xff)
    if old[0][2] != layout & 0xff or sum(x[3] for x in old) != size:
        return None
    cut = 0
    while cut < last and w >> cut + 1 >= o.width:
        cut += 1
    new, body, db = old[cut:], gpu[sum(x[3] for x in old[:cut]):], EXACT
    a, b = new[0][:2]
    if fmt in RGBA8 and a * 9 > o.width * 10 and a * o.height == b * o.width:
        count = min(len(new), max(o.width, o.height).bit_length())
        new = levels(o.width, o.height, count, fmt, layout & 0xff)
        body, db = drawn(o, gpu, old[0], new, RGBA8[fmt])
    if len(body) == size:
        return None
    rec = bytearray(data)
    struct.pack_into("<2I", rec, 0xc, *new[0][:2])
    struct.pack_into("<I", rec, 0x18, len(new) - 1)
    struct.pack_into("<2Q", rec, info, len(body), layout & ~0xff | new[0][2])
    out = put(d, bytes(rec), table, body)
    if shx.shn_blocks(out) != [bytes(rec), table, body]:
        raise ValueError("the new file does not read back")
    return out, size - len(body), ((w, h), new[0][:2], db)


def put(d, *blocks):
    """The container d with other blocks: data, pointer table, GPU data."""
    out = bytearray(d[:struct.unpack_from("<I", d, 4)[0]])
    for i, b in zip((0, 5, 8), blocks):
        z = shx.lz4_pack(b)
        z = z if len(z) < len(b) else b
        out += bytes(-len(out) % 16)
        struct.pack_into("<3I", out, 4 + 4 * i, len(out), len(z), len(b))
        out += z
    return bytes(out) + bytes(-len(out) % 16)
