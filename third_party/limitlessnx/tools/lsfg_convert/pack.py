# SPDX-License-Identifier: MIT
"""The network pack: limitlessNX's 46 network shaders (DKSH, compiled by uam)
made from the user's own Lossless.dll. src/fg.cpp reads the same layout
(little endian):

  0   char magic[8]       "LNXNPACK"
  8   u32  format         1
  12  u32  header_size    128
  16  u32  entry_size     80
  20  u32  count          modules
  24  u32  table_offset   header_size
  28  u32  total_size     bytes in the file
  32  u8   abi[32]        abi.abi(): the converter that made it
  64  u8   source[32]     sha256 of the DLL's shader set
  96  u8   reserved[32]   zero
  table: count x { char name[64] (NUL-padded); u32 offset; u32 size;
                   u32 crc32 (zlib's, of the module's bytes); u8 zero[4] }
  data: each DKSH file at a 256-byte aligned offset."""
import struct
import zlib

MAGIC = b'LNXNPACK'
FORMAT = 1
HEADER_SIZE = 128
ENTRY_SIZE = 80
NAME_SIZE = 64
ALIGN = 256


class PackError(Exception):
    pass


def write(modules, abi, source):
    """modules: {name: DKSH bytes}. Returns the pack's bytes."""
    names = sorted(modules)
    table = HEADER_SIZE
    pos = table + ENTRY_SIZE * len(names)
    entries, blobs = [], []
    for n in names:
        raw = n.encode('ascii')
        if len(raw) >= NAME_SIZE:
            raise PackError('module name too long: ' + n)
        pos = (pos + ALIGN - 1) // ALIGN * ALIGN
        entries.append(struct.pack('<64sIII4x', raw, pos, len(modules[n]),
                                   zlib.crc32(modules[n]) & 0xFFFFFFFF))
        blobs.append((pos, modules[n]))
        pos += len(modules[n])
    total = pos
    out = bytearray(total)
    struct.pack_into('<8sIIIIII32s32s32x', out, 0, MAGIC, FORMAT, HEADER_SIZE, ENTRY_SIZE,
                     len(names), table, total, abi, source)
    for i, e in enumerate(entries):
        out[table + ENTRY_SIZE * i:table + ENTRY_SIZE * (i + 1)] = e
    for p, b in blobs:
        out[p:p + len(b)] = b
    return bytes(out)


def read(data):
    """Returns (abi, source, {name: DKSH bytes}); raises PackError."""
    if len(data) < HEADER_SIZE or data[:8] != MAGIC:
        raise PackError('not a limitlessNX network pack')
    fmt, hsz, esz, count, table, total, abi, source = struct.unpack_from('<IIIIII32s32s', data, 8)
    if fmt != FORMAT or hsz != HEADER_SIZE or esz != ENTRY_SIZE:
        raise PackError('pack format %u, this tool reads %u' % (fmt, FORMAT))
    if total != len(data) or table + count * esz > total:
        raise PackError('truncated pack')
    mods = {}
    for i in range(count):
        raw, o, n, crc = struct.unpack_from('<64sIII', data, table + esz * i)
        name = raw.split(b'\0', 1)[0].decode('ascii', 'replace')
        if o % ALIGN or o + n > total:
            raise PackError('bad table entry ' + name)
        if zlib.crc32(data[o:o + n]) & 0xFFFFFFFF != crc:
            raise PackError('damaged module ' + name)
        mods[name] = bytes(data[o:o + n])
    return abi, source, mods
