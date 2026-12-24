#!/usr/bin/env python3
"""The whole pictures in Koei Tecmo's archives (.fdata) at the console's picture
size, for tools/host/o2n_pictures.py: help pictures, photo frames and
backgrounds, each a G1T file with one texture of one level in BC3 or BC7, its
longest side at least LEAST. Files with more textures hold sheets of small
pictures and stay.

A picture gets two thirds of its width, in whole tiles, and a height whose tiles
its new rows fill, so that its data lies as the graphics driver expects it. The
texture's header keeps the old size (as powers of two)
and its extended header names the new one, which none of the game's own files
has: by that the game's patch knows such a picture and tells the menus the old
size.

The entry keeps its place and its length in the archive, and the file in it
its length: zeros follow the smaller data."""
import mmap
import os
import struct
import subprocess
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, "tools", "shaders"), os.path.join(ROOT, "tools", "host")]
import o2n_placeholders as ph  # noqa: E402
import o2n_shextract as shx  # noqa: E402

MAGIC = b"GT1G0600"
BC3, BC7 = 0x62, 0x66
LEAST = 1024
START = 0x34       # where the data of a file with one texture starts
SRGB, COVERAGE, KEEP = 1, 2, 1 << 24  # o2n-astc's flags, and what the data is
KIND = {BC7: 4, BC3: 8}
BATCH = 8          # pictures for one run of o2n-astc


def block_height(rows):
    """log2 of the block height NVN gives a level of this many rows of blocks."""
    r = rows + rows // 2
    return 4 if r >= 128 else 3 if r >= 64 else 2 if r >= 32 else 1 if r >= 16 else 0


def picture(d):
    """(width, height, format) of a G1T file this module changes, else None. d:
    its start or more."""
    if len(d) < START or d[:8] != MAGIC:
        return None
    table, count = struct.unpack_from("<2I", d, 0xc)
    if table != 0x1c or count != 1 or struct.unpack_from("<I", d, table)[0] != 4:
        return None
    levels, fmt, dims, _, _, _, _, ext = d[0x20:0x28]
    if levels != 0x10 or fmt not in (BC3, BC7) or ext >> 4 != 1 or \
            struct.unpack_from("<I", d, 0x28)[0] != 0xc:
        return None
    w, h = 1 << (dims & 15), 1 << (dims >> 4)
    return (w, h, fmt) if max(w, h) >= LEAST and min(w, h) >= 64 else None


def new_size(w, h, screen):
    """The new size of a picture made for 1920 units across the screen."""
    top = 32 << block_height(h // 4)
    nw, nh = -(-w * screen // 1920 // 16) * 16, -(-h * screen // 1920 // top) * top
    return min(w, nw), min(h, nh)


def smaller(d, body, w, h):
    """The G1T file d with other data and a w x h texture, as long as d."""
    out = bytearray(d[:START])
    struct.pack_into("<I", out, 0x28, 0x14)
    out += struct.pack("<2I", w, h) + body
    if len(out) > len(d):
        raise ph.Error("the new picture is larger")
    return bytes(out) + bytes(len(d) - len(out))


def jobs(romfs, paths):
    """[(archive, [(start, end) of an entry with a picture], checksum table)]."""
    out, samples, found = [], [[] for _ in range(32)], []
    for rel in paths:
        with open(os.path.join(romfs, rel), "rb") as f:
            if os.fstat(f.fileno()).st_size < 0x40:
                continue
            with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
                entries = list(shx.idrk_entries(d))
                ph.add_samples(samples, d, entries)
                mine = [(a, b) for a, b, flags in entries if flags & ph.PIECES_MASK == ph.PIECES and
                        b - a > 0x40 and picture(shx.idrk_data(d, a, b, flags, START) or b"")]
        found += [(rel, mine[i:i + BATCH]) for i in range(0, len(mine), BATCH)]
    table = ph.find_table(samples) if found else None
    for rel, mine in found:
        out.append((rel, mine, table))
    return out


def work(args):
    """[(archive, start, length, the entry's new bytes, (name, from, to, bytes
    less, dB))] of a job."""
    (rel, entries, table), o = args
    todo, blob, out = [], b"", []
    with open(os.path.join(o.romfs, rel), "rb") as f, \
            mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
        for a, b in entries:
            parts = ph.pieces(m, a, b)
            if any(ph.checksum(z, table) != want for z, want in parts):
                raise ph.Error("%s at 0x%x: a piece with a wrong checksum" % (rel, a))
            d = b"".join(zlib.decompress(z) for z, _ in parts)
            w, h, fmt = picture(d)
            nw, nh = new_size(w, h, o.width)
            if len(d) != START + w * h or (nw, nh) == (w, h):
                continue
            todo.append((a, b, d, (w, h), (nw, nh)))
            blob += struct.pack("<10I", 4, 4, w, h, block_height(h // 4), nw, nh,
                                block_height(nh // 4), SRGB | COVERAGE | KEEP | KIND[fmt],
                                w * h) + d[START:]
    if not todo:
        return out
    r = subprocess.run([o.astc], input=struct.pack("<I", len(todo)) + blob,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode:
        raise ph.Error(r.stderr.decode("utf-8", "replace").strip() or "o2n-astc stopped")
    at = 0
    for a, b, d, old, new in todo:
        n, db = struct.unpack_from("<If", r.stdout, at)
        body = r.stdout[at + 8:at + 8 + n]
        at += 8 + n
        if n != new[0] * new[1] or len(body) != n:
            raise ph.Error("o2n-astc gave a picture the wrong size")
        whole = smaller(d, body, *new)
        z = bytearray()
        for i in range(0, len(whole), ph.PIECE):
            p = zlib.compress(whole[i:i + ph.PIECE], 9)
            z += struct.pack("<HQ", len(p), ph.checksum(p, table)) + p
        z += b"\0\0"
        if b"".join(zlib.decompress(p) for p, _ in ph.pieces(z, 0, len(z))) != whole:
            raise ph.Error("the new entry does not read back")
        if len(z) < b - a:
            out.append((rel, a, b - a, bytes(z), ("0x%x" % a, old, new, len(d) - START - n, db)))
    return out
