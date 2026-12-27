# SPDX-License-Identifier: MIT
"""Reads RT_RCDATA resources (by numeric id) from a Windows PE file. Only the
headers and the resource directory are parsed; the file is never run."""
import struct

RT_RCDATA = 10


class PeError(Exception):
    pass


def _u16(b, o):
    return struct.unpack_from('<H', b, o)[0]


def _u32(b, o):
    return struct.unpack_from('<I', b, o)[0]


def rcdata(data, ids):
    """Returns {resource id: bytes} for the numeric RT_RCDATA resources in ids
    (the first language of each). Only RT_RCDATA is walked, each directory
    once, and only the wanted data is copied, so a damaged or hostile file
    fails fast with PeError."""
    ids = set(ids)
    try:
        if data[:2] != b'MZ':
            raise PeError('not a Windows DLL (no MZ header)')
        pe = _u32(data, 0x3C)
        if data[pe:pe + 4] != b'PE\0\0':
            raise PeError('not a Windows DLL (no PE header)')
        nsec = _u16(data, pe + 6)
        optsz = _u16(data, pe + 20)
        opt = pe + 24
        magic = _u16(data, opt)
        if magic == 0x20B:
            dirs = opt + 112
        elif magic == 0x10B:
            dirs = opt + 96
        else:
            raise PeError('unknown PE optional header 0x%x' % magic)
        if dirs + 3 * 8 > opt + optsz:
            raise PeError('the DLL has no resource directory')
        res_rva, res_size = struct.unpack_from('<II', data, dirs + 2 * 8)
        if not res_rva or not res_size:
            raise PeError('the DLL has no resources')
        secs = []
        sec = opt + optsz
        for i in range(nsec):
            vsize, va, rawsize, rawptr = struct.unpack_from('<IIII', data, sec + 40 * i + 8)
            secs.append((va, max(vsize, rawsize), rawptr))

        def off(rva, size=0):
            for va, sz, ptr in secs:
                if va <= rva and rva + size <= va + sz:
                    o = ptr + (rva - va)
                    if o + size > len(data):
                        break
                    return o
            raise PeError('resource data outside the file')

        base = off(res_rva)
        limit = min(res_size, len(data) - base)
        seen = set()

        def entries(d):
            # Each directory once (no loops), its entry count capped by the
            # resource section's size.
            if d in seen or d + 16 > limit:
                raise PeError('damaged resource directory')
            seen.add(d)
            count = _u16(data, base + d + 12) + _u16(data, base + d + 14)
            if d + 16 + 8 * count > limit:
                raise PeError('damaged resource directory')
            return [struct.unpack_from('<II', data, base + d + 16 + 8 * i) for i in range(count)]

        rc = [t for n, t in entries(0) if n == RT_RCDATA]
        if not rc or not rc[0] & 0x80000000:
            return {}
        out = {}
        for rname, rtarget in entries(rc[0] & 0x7FFFFFFF):
            if rname not in ids or rname in out or not rtarget & 0x80000000:
                continue
            langs = entries(rtarget & 0x7FFFFFFF)
            if not langs or langs[0][1] & 0x80000000 or langs[0][1] + 8 > limit:
                continue
            rva, size = struct.unpack_from('<II', data, base + langs[0][1])
            o = off(rva, size)
            out[rname] = bytes(data[o:o + size])
        return out
    except struct.error:
        raise PeError('the DLL is truncated') from None
