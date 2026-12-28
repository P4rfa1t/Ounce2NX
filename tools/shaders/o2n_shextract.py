"""Finds every NVN2 shader in a Switch 2 dump: the first step of a shader pack.

usage: o2n_shextract.py [-j N] [--nro <file>]... [--romfs <label>=<dir>]...
                       <exefs dir> <romfs dir> <out dir>

Every <build ID>.nro in the modules folder next to <exefs dir> (where
scripts/sdftp.py pull-modules puts the modules the runtime saved on the
console) is read as if given with --nro. --romfs adds another RomFS read
like <romfs dir>, a DLC's: its files are named <label>:/<path> (a label of
letters, digits, _ and -); files a dump tool adds (.listing) are left out.

Writes into <out dir>:
  parts/<n>.bin  the shaders found in one file, a batch of small ones or a
                 range of an archive (none for one without any):
                 each a control section followed by its code area
  shaders.tsv    key, stage, part, offset in it, control length, code length,
                 where the shader was first found
  programs.tsv   the graphics programs the containers hold (a BNSH
                 variation, a GLSLC output compiled from several stages):
                 the keys of their vertex, hull, domain, geometry and pixel
                 shaders, '-' for a stage they do not have; one line per
                 program of two or more stages, each once
  summary.txt    shaders per stage and per source, and what was skipped

The key is the runtime's (src/runtime/nvn.c shader_key): the first 16 hex
digits of SHA-256 over the control section's first 0x48 bytes, with +0x30..
+0x34 (the section's own length) as zeros, followed by the code area.

Where the shaders are looked for:
  - ExeFS main (NSO): GLSLC outputs (magic 0x19866891) and BNSH files;
  - every RomFS file: GLSLC outputs and BNSH files in the file, after zstd
    decompression (magic 28 b5 2f fd, with the game's own dictionaries from
    romfs/Pack/ZsDic.pack.zs when its frames name one) or Koei Tecmo's chunked zlib; SARC
    archives store members uncompressed, so their BNSH files are found too;
  - agl's shader archives (.sharcb, magic BAHS: the agl and gsys resource
    packs of Nintendo's engine) and agl's NDSR pack (its dynamic
    super-resolution upscaler), loose or as SARC members; sead's primitive
    drawer (primitive_drawer_nvn2_shader.bin): four offsets, then the two
    control sections and code areas;
  - Koei Tecmo RDB data (.fdata / .rdb files: PDRK and IDRK entries): the
    G2S containers and system resources in the entries;
  - LINKDATA archives (LD_*.BIN beside LI_*.IDX, DATA1.bin beside DATA0.bin,
    LINKDATA.BIN beside LINKDATA.IDX): each entry, read as above;
  - each module the game loads with nn::ro (--nro, or the modules folder
    next to the ExeFS): GLSLC outputs and BNSH files in it;
  - Shin'en's SHN! files (.shdr): LZ4 blocks of data, a pointer table and
    GPU code; each control section in the data paired with its code through
    the shader records the table names;
  - Camelot's CRA archives (o2n_cra.py): each file, unscrambled and unpacked,
    and the members of its NARC containers, read as above. Their file table
    is in the game's NRO, so one of the modules must hold it;
  - Capcom RE Engine archives (KPKA v4.x .pak): each entry, decompressed
    (raw, deflate or zstd), scanning SDF shader definitions (NVN2 control
    and code sections) as well as embedded GLSLC outputs and BNSH files;
  - Unreal Engine .pak archives (versions 10 and 11): uncompressed v2
    .ushaderbytecode shader archives, decompressing LZ4 entries and reading
    LSLGS* NVN2, GLSLC and BNSH shaders.
  - UnityFS bundles (magic "UnityFS\\0") and loose Unity SerializedFiles
    (versions 17..22): Shader (class 48) LZ4 subprograms and ComputeShader
    (class 72) blobs, scanning embedded GLSLC/BNSH and bare NVN2 shaders.
An archive of these two engines whose file table cannot be read (encrypted,
or another version) is read as plain data, like any other file; the summary
says why.
Shaders of other stages than vertex, hull, domain, geometry, pixel and
compute (task, mesh, ray tracing), GLSLC outputs of the Switch 1's format
and files in containers not listed here are not taken; the summary counts
what was skipped. Containers of other engines need a reader of their own.

The readers are ported from nxnative's shader extractor
(dm/gfx/tools/shader_split.py), which documents each format with the games it
was found in. MIT, Copyright (c) 2026 seedds: see LICENSE-nxnative.txt here.
Reads only the dump you point it at; the output is game data, keep it
outside the tree. Run it with external/shader-venv/bin/python3 (make
shader-tools): without the lz4 module, LZ4 data is decoded in Python, slowly.
"""
import collections
import concurrent.futures as cf
import hashlib
import lzma
import mmap
import os
import re
import struct
import sys
import zlib
from typing import NamedTuple

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import o2n_cra  # noqa: E402

CTL_MAGIC = bytes.fromhex("34127698")
GLSLC_MAGIC = b"\x91\x68\x86\x19"
BNSH_MAGIC = b"BNSH\0\0\0\0"
ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"
IDRK, PDRK = b"IDRK0000", b"PDRK0000"
KPKA_MAGIC = b"KPKA"
SDF_MAGIC = b"SDF\0"
UE_PAK_MAGIC = b"\xe1\x12\x6f\x5a"
UE_SHADER_ENTRY = struct.Struct("<QIIB")
SHN_MAGIC = b"SHN!"
IDRK_SPLIT_MIN_BYTES = 64 << 20
KPKA_SPLIT_MIN_BYTES = 16 << 20
UE_PAK_SPLIT_MIN_BYTES = 16 << 20
SMALL = "small"  # a job's third field: a file that goes into a batch
SMALL_BYTES = 2 << 20  # larger files may be archives to split
BATCH_FILES, BATCH_BYTES = 256, 16 << 20
NVN2_VERSION = 0xC9
NVN2_CTL_MAGIC = CTL_MAGIC + struct.pack("<I", NVN2_VERSION)
KEY_CTL = 0x48
STAGES = ("vs", "hs", "ds", "gs", "ps", "cs")  # BNSH program stage order
SPH_STAGE = {1: "vs", 2: "hs", 3: "ds", 4: "gs", 5: "ps"}
TAKEN = set(STAGES)


# --- decompressors -------------------------------------------------------------

def _lz4_py(src, size):
    """LZ4 block decoder in Python, for when the lz4 module is missing (slow)."""
    out = bytearray()
    i, n = 0, len(src)
    while i < n:
        tok = src[i]
        i += 1
        lit = tok >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        out += src[i:i + lit]
        i += lit
        if i >= n:
            break
        off = src[i] | src[i + 1] << 8
        i += 2
        ml = tok & 15
        if ml == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        ml += 4
        start = len(out) - off
        if off >= ml:
            out += out[start:start + ml]
        else:
            for k in range(ml):
                out.append(out[start + k])
        if len(out) > size:
            break
    return bytes(out[:size])


try:
    import lz4.block as _lz4

    def lz4_block(src, size):
        return _lz4.decompress(bytes(src), uncompressed_size=size)
except ImportError:
    lz4_block = _lz4_py


def lz4_pack(d, tries=48):
    """An LZ4 block of d. Its own packer, so that every computer gives the
    same bytes. tries: how many earlier places it compares at each point."""
    out, n = bytearray(), len(d)
    last, before = {}, [-1] * 0x10000  # where four bytes were last, and before that

    def long(v):
        out.extend(b"\xff" * ((v - 15) // 255) + bytes([(v - 15) % 255]) if v >= 15 else b"")

    def put(lit, dist, ln):
        m = ln - 4 if dist else 0
        out.append(min(len(lit), 15) << 4 | min(m, 15))
        long(len(lit))
        out.extend(lit)
        if dist:
            out.extend(struct.pack("<H", dist))
            long(m)

    def same(a, b, ln):
        while b + ln < n - 5:  # the format ends with 5 literals or more
            step = min(256, n - 5 - b - ln)
            x, y = d[a + ln:a + ln + step], d[b + ln:b + ln + step]
            if x != y:
                return ln + next(k for k in range(step) if x[k] != y[k])
            ln += step
        return ln

    i = start = 0
    clean = 1 << 20
    while i < n - 12:
        if i > clean:  # forget what is out of reach
            last = {k: v for k, v in last.items() if i - v <= 0xffff}
            clean = i + (1 << 20)
        word = d[i:i + 4]
        at = last.get(word, -1)
        last[word], before[i & 0xffff] = i, at
        best = src = 0
        for _ in range(tries):
            if at < 0 or i - at > 0xffff:
                break
            if not best or d[at:at + best + 1] == d[i:i + best + 1]:
                ln = same(at, i, 4)
                if ln > best:
                    best, src = ln, at
                if best > 512:
                    break
            at = before[at & 0xffff]
        if not best:
            i += 1
            continue
        put(d[start:i], i - src, best)
        for j in range(i + 1, min(i + best, i + 65, n - 12)):
            word = d[j:j + 4]
            before[j & 0xffff], last[word] = last.get(word, -1), j
        i += best
        start = i
    put(d[start:], 0, 0)
    return bytes(out)


try:
    from compression import zstd as _zstd  # Python 3.14
except ImportError:
    try:
        from backports import zstd as _zstd
    except ImportError:
        _zstd = None


# Some games (Nintendo's engine titles among them) compress their RomFS files
# with Zstandard dictionaries. The dictionaries are in one SARC archive,
# romfs/Pack/ZsDic.pack.zs, and each frame's header names the one it needs by
# ID. Without it, such a frame does not decompress at all.
_ZSTD_DICTS = {}


def set_zstd_dictionaries(contents):
    """Worker initializer: dictionary objects cannot be sent through a process pool."""
    global _ZSTD_DICTS
    _ZSTD_DICTS = {}
    if _zstd is not None:
        for raw in contents:
            dictionary = _zstd.ZstdDict(raw)
            previous = _ZSTD_DICTS.get(dictionary.dict_id)
            if previous is not None and previous.dict_content != raw:
                raise ValueError("conflicting Zstandard dictionary ID %d" % dictionary.dict_id)
            _ZSTD_DICTS[dictionary.dict_id] = dictionary


def load_zstd_dictionaries(romfs, *more):
    """The game's own dictionaries (romfs/Pack/ZsDic.pack.zs, then the same
    archive in each of the RomFS folders `more`, a DLC's), set for this
    process; [] when the game has none. No outside dictionary and no
    game-specific ID is used."""
    contents = []
    if _zstd is not None:  # else every zstd file is skipped, and the summary says so
        for d in (romfs,) + more:
            path = os.path.join(d, "Pack", "ZsDic.pack.zs")
            if os.path.isfile(path):
                contents += [raw for raw in read_zstd_dictionaries(path) if raw not in contents]
    set_zstd_dictionaries(contents)
    return contents


def read_zstd_dictionaries(path):
    """The Zstandard dictionaries in one ZsDic.pack.zs archive."""
    with open(path, "rb") as f:
        data = _zstd.decompress(f.read())  # the dictionary archive needs no dictionary
    if len(data) < 0x20 or data[:4] != b"SARC":
        raise ValueError("%s is not a SARC dictionary archive" % path)
    endian = {b"\xff\xfe": "<", b"\xfe\xff": ">"}.get(data[6:8])
    if endian is None:
        raise ValueError("%s has an invalid SARC byte order" % path)
    header_size = struct.unpack_from(endian + "H", data, 4)[0]
    start = struct.unpack_from(endian + "I", data, 12)[0]
    if header_size + 12 > len(data) or data[header_size:header_size + 4] != b"SFAT":
        raise ValueError("%s has no valid SFAT" % path)
    fat_size, count = struct.unpack_from(endian + "HH", data, header_size + 4)
    table = header_size + fat_size
    if fat_size < 12 or table + count * 16 > start or start > len(data):
        raise ValueError("%s has an invalid SARC file table" % path)
    contents = []
    for i in range(count):
        a, b = struct.unpack_from(endian + "II", data, table + i * 16 + 8)
        if a > b or start + b > len(data):
            raise ValueError("%s has a dictionary outside its archive" % path)
        raw = data[start + a:start + b]
        if raw[:4] == b"\x37\xa4\x30\xec":  # Zstandard dictionary magic
            contents.append(raw)
    return contents


def zstd_decompress(d):
    if _zstd is None:
        return None
    d = bytes(d)
    dictionary_id = _zstd.get_frame_info(d).dictionary_id
    dictionary = _ZSTD_DICTS.get(dictionary_id)
    if dictionary_id and dictionary is None:
        raise RuntimeError("Zstandard dictionary %d is missing; keep Pack/ZsDic.pack.zs "
                           "in the dump's romfs folder (and a DLC's in its own)" % dictionary_id)
    return _zstd.decompress(d, zstd_dict=dictionary)


# --- control sections and keys ------------------------------------------------

def nvn2_ctl(ctl):
    """An NVN2 control section: magic, version 0xc9 at +4, at least 0x48 bytes."""
    return len(ctl) >= KEY_CTL and ctl[:4] == CTL_MAGIC and ctl[4:8] == b"\xc9\0\0\0"


def shader_key(ctl, code):
    head = bytes(ctl[:0x30]) + bytes(4) + bytes(ctl[0x34:KEY_CTL])
    return hashlib.sha256(head + bytes(code)).hexdigest()[:16]


def sph_stage(code):
    """A graphics code area's stage: SPH word 0 (code +0), shader type in bits
    10..13; a type of 0 with SPH type 1 is a vertex shader (older GLSLC)."""
    if len(code) < 4:
        return None
    w = struct.unpack_from("<I", code, 0)[0]
    if (w >> 10) & 0xF == 0 and w & 0x1F == 1:
        return "vs"
    return SPH_STAGE.get((w >> 10) & 0xF)


def nvn2_stage(ctl, code):
    """Compute, task, mesh and ray tracing name their stage in the control
    section (+0x56: 5..8); graphics stages come from the SPH."""
    if len(ctl) > 0x56 and ctl[0x56] in (5, 6, 7, 8):
        return {5: "cs", 6: "ts", 7: "ms", 8: "rt"}[ctl[0x56]]
    return sph_stage(code)


def nvn2_ok(ctl, code):
    """The control section names the code area's length at +0x44."""
    return nvn2_ctl(ctl) and struct.unpack_from("<I", ctl, 0x44)[0] == len(code)


class Found:
    """The shaders found in one file, written to its part file as they are
    found (each key once), and what was passed over."""

    def __init__(self, part_path):
        self.part_path = part_path
        self.part = None
        self.index = {}  # key -> (stage, offset, control length, code length, source)
        self.programs = set()  # (vs, hs, ds, gs, ps) keys, "-" for none
        self.skipped = collections.Counter()

    def close(self):
        if self.part:
            self.part.close()

    def add(self, where, ctl, code):
        """(stage, key) of a shader taken, else None."""
        if not nvn2_ctl(ctl):
            self.skipped["GLSLC output or BNSH stage not in the NVN2 format"] += 1
            return None
        if not nvn2_ok(ctl, code):
            self.skipped["NVN2 control section and code area disagree"] += 1
            return None
        st = nvn2_stage(ctl, code)
        if st not in TAKEN:
            self.skipped["stage %s (no translation)" % (st or "unknown")] += 1
            return None
        k = shader_key(ctl, code)
        if k in self.index:
            return st, k
        if self.part is None:
            self.part = open(self.part_path, "wb")
        off = self.part.tell()
        self.part.write(ctl)
        self.part.write(code)
        self.index[k] = (st, off, len(ctl), len(code), where)
        return st, k

    def program(self, taken):
        """One container's program from the add() results of its stages."""
        stages = dict(t for t in taken if t and t[0] != "cs")
        if len(stages) >= 2:
            self.programs.add(tuple(stages.get(st, "-") for st in STAGES[:5]))


# --- GLSLC outputs -------------------------------------------------------------

def glslc_places(d, h):
    """Where the GPU code sections of the NVN2 GLSLC output at h are, [(control
    offset, length, code offset, length)]: output +0x30 GPU
    code version 0xc9 (+0x44 zero), +0x5c the output's length, +0x64 section
    count, section headers from +0xa8, 0x98 apart: {u32 size, u32 data offset,
    u32 type (0: GPU code)}, then +0x30 control offset, +0x34 code offset
    (from the section's data), +0x38 code length, +0x3c control length.
    None when the output is not NVN2 or a header does not fit."""
    if h + 0x68 > len(d):
        return None
    w = lambda o: struct.unpack_from("<I", d, h + o)[0]  # noqa: E731
    if w(0x30) != NVN2_VERSION or w(0x44):
        return None
    size, n = w(0x5C), w(0x64)
    if not 0 < size <= len(d) - h or not 0 < n <= 16 or h + 0xA8 + 0x98 * n > len(d):
        return None
    secs = []
    for i in range(n):
        s = h + 0xA8 + 0x98 * i
        ssz, soff, typ = struct.unpack_from("<3I", d, s)
        if typ:
            continue
        co, ko, kn, cn = struct.unpack_from("<4I", d, s + 0x30)
        if soff + ssz > size or co + cn > ssz or ko + kn > ssz:
            return None
        base = h + soff
        secs.append((base + co, cn, base + ko, kn))
    return secs


def glslc_sections(d, h):
    """glslc_places' (control section, code area) of each, or None."""
    places = glslc_places(d, h)
    return places and [(d[c:c + cn], d[k:k + kn]) for c, cn, k, kn in places]


def glslc_shaders(d, label, found):
    """Every NVN2 GLSLC output in d (one stage, or several compiled together).
    The magic is only 4 bytes: a section must pass the length check to count.
    Outputs in the Switch 1's format are counted as skipped."""
    for m in re.finditer(re.escape(GLSLC_MAGIC), d):
        h = m.start()
        secs = glslc_sections(d, h)
        if secs is None:
            continue
        found.program([found.add("%s#GLSLC@%#x" % (label, h), ctl, code)
                       for ctl, code in secs if nvn2_ok(ctl, code)])


# --- BNSH ----------------------------------------------------------------------

def bnsh_shaders(d, base, label, found):
    """A BNSH file at base: +0x60 'grsc', +0x7c variation count, +0x80
    variation table (0x40 bytes each, +0x10 program). A program has six stage
    pointers from +0x08 (vertex, hull, domain, geometry, pixel, compute); a
    stage record has +0x08 control pointer, +0x10 code pointer, +0x18 code
    length, +0x1c control length. Pointers are relative to the BNSH start."""
    def q(at):
        return struct.unpack_from("<Q", d, at)[0] if 0 <= at <= len(d) - 8 else None

    if d[base + 0x60:base + 0x64] != b"grsc" or base + 0x88 > len(d):
        found.skipped["BNSH magic without a grsc block"] += 1
        return
    nvar = struct.unpack_from("<I", d, base + 0x7C)[0]
    pvar = q(base + 0x80)
    if pvar is None or nvar > 1 << 20:
        found.skipped["BNSH with a damaged variation table"] += 1
        return
    for v in range(nvar):
        prog = q(base + pvar + 0x40 * v + 0x10)
        if not prog:
            continue
        taken = []
        for si in range(len(STAGES)):
            sc = q(base + prog + 8 + 8 * si)
            if not sc or base + sc + 0x20 > len(d):
                continue
            pctl, pcode, ncode, nctl = struct.unpack_from("<QQII", d, base + sc + 8)
            a, b = base + pctl, base + pcode
            if a + nctl > len(d) or b + ncode > len(d):
                found.skipped["BNSH stage outside the file"] += 1
                continue
            taken.append(found.add("%s#BNSH@%#x#var%d" % (label, base, v), d[a:a + nctl],
                                   d[b:b + ncode]))
        found.program(taken)


# --- agl and sead (Nintendo's engine) -------------------------------------------

def sarc_members(d):
    """(name, data) of each member of a SARC archive: the header (+6 byte-order
    mark, +0xc data start), SFAT (+6 count, 16-byte entries: hash, name
    attribute, start, end), SFNT (the names), then the data. [] when a part
    does not fit."""
    if len(d) < 0x14 or d[:4] != b"SARC":
        return []
    order = {b"\xff\xfe": "<", b"\xfe\xff": ">"}.get(bytes(d[6:8]))
    if order is None:
        return []
    hl, _, _, doff = struct.unpack_from(order + "HHII", d, 4)
    if hl + 12 > len(d):
        return []
    n = struct.unpack_from(order + "H", d, hl + 6)[0]
    names = hl + 12 + 16 * n + 8
    if not names <= doff <= len(d):
        return []
    out = []
    for i in range(n):
        _, attr, a, b = struct.unpack_from(order + "IIII", d, hl + 12 + 16 * i)
        if not a <= b <= len(d) - doff:
            return []
        if attr >> 24:
            o = names + (attr & 0xFFFFFF) * 4
            z = d.find(b"\0", o)
            nm = bytes(d[o:z if z >= 0 else len(d)]).decode("utf-8", "replace")
        else:
            nm = "#%d" % i
        out.append((nm, d[doff + a:doff + b]))
    return out


def bahs_records(d, region, entries):
    """The binary array of a BAHS file, as [(entry offset, kind)], or None
    when it does not read back. It ends right before the first entry's record:
    u32 byte size, u32 count, then per binary {u32 record size, u32 kind
    (0 vertex, 1 fragment, 3 compute), two u32, the 16-byte entry}. A stray
    scan match or two (1 % in large arrays) may be no record."""
    if not entries:
        return None
    arr = min(entries) - 0x18
    if arr < 0x20:
        return None
    asz, acnt = struct.unpack_from("<II", d, arr)
    end = arr + asz
    strays = max(1, len(entries) // 100)
    if not acnt or end > region or acnt < len(entries) - strays:
        return None
    o, recs = arr + 8, []
    for _ in range(acnt):
        if o + 0x20 > end:
            return None
        rs, kind = struct.unpack_from("<II", d, o)
        if rs < 0x20:
            return None
        recs.append((o + 0x10, kind))
        o += rs
    if o != end or len(entries - {a for a, _ in recs}) > strays:
        return None
    return recs, end


def bahs_programs(d, recs, o):
    """The programs after a BAHS binary array: u32 byte size, u32 count, then
    per program {u32 record size, u32 name length, u32 stage mask, u32 index
    of its first binary, ...}. [(first, end)] binary ranges, or [] when the
    array does not read back."""
    if o + 8 > len(d):
        return []
    psz, pcnt = struct.unpack_from("<II", d, o)
    if o + psz > len(d) or not pcnt:
        return []
    q, bases = o + 8, []
    for _ in range(pcnt):
        if q + 16 > o + psz:
            return []
        rs, _nl, _mask, base = struct.unpack_from("<IIII", d, q)
        if rs < 16 or base > len(recs) or (bases and base < bases[-1]):
            return []
        bases.append(base)
        q += rs
    if q != o + psz:
        return []
    bases.append(len(recs))
    return list(zip(bases, bases[1:]))


def bahs_shaders(d, label, found):
    """agl's shader archive (.sharcb, magic BAHS): +0x18 code region length,
    +0x1c its start. Each binary has a 16-byte entry in the table area: {u32
    code offset in the code region (0x100-aligned), u32 0, u32 control length,
    s32 control offset from the entry}. Control sections are shared between
    programs, so a shader is its entry, never a control section with the code
    near it. An NVN2 control section's +0x38..+0x47 can read as an entry, so an
    entry inside a control section's first 0x48 bytes does not count. A
    program's n-th vertex and n-th fragment binary are one program for the
    translator. Ported from nxnative's shader extractor (bahs_shaders)."""
    if len(d) < 0x20:
        return
    rsz, region = struct.unpack_from("<II", d, 0x18)
    if region < 0x20 or region + rsz > len(d):
        found.skipped["agl shader archive with its code region outside the file"] += 1
        return
    cand = {}
    for a in range(0, region - 16, 4):
        off, z, csz, rel = struct.unpack_from("<IIIi", d, a)
        c = a + rel
        if z or off % 0x100 or not KEY_CTL <= csz < 0x10000 or c < 0 or c + csz > region:
            continue
        ctl = d[c:c + csz]
        if not nvn2_ctl(ctl):
            continue
        n = struct.unpack_from("<I", ctl, 0x44)[0]
        if off + n > rsz:
            continue
        code = d[region + off:region + off + n]
        if nvn2_stage(ctl, code) is None:
            continue
        cand[a] = (c, ctl, code)
    spans = [(c, c + KEY_CTL) for c, _, _ in cand.values()]
    entries = {a for a in cand if not any(lo <= a < hi for lo, hi in spans)}
    array = bahs_records(d, region, entries)
    progs = []
    if array is not None:
        recs, end = array
        entries &= {a for a, _ in recs}
        progs = [(recs, r) for r in bahs_programs(d, recs, end)]
    taken = {a: found.add("%s#BAHS@%#x" % (label, a), cand[a][1], cand[a][2])
             for a in sorted(entries)}
    for recs, (first, last) in progs:
        var = collections.defaultdict(list)
        seen = [0, 0]
        for a, kind in recs[first:last]:
            if kind > 1:
                continue
            if taken.get(a):
                var[seen[kind]].append(taken[a])
            seen[kind] += 1
        for stages in var.values():
            found.program(stages)


def ndsr_shaders(d, label, found):
    """agl's NDSR pack (agl_ndsr.pck: the dynamic super-resolution upscaler
    that writes the frame's output): 'NDSR', then 16-byte records up to a zero
    one: u32 control section offset, u32 control length << 4 | type, u32 code
    area offset, u32 code length / 16 << 8 | type. A record whose first word
    points at an NVN2 control section is a shader (a vertex record is followed
    by its pixel record); the others hold constant data and are 8 bytes. The
    records start at +0x10 or +0x14: where the first ones point at control
    sections. Ported from nxnative's shader extractor (ndsr_shaders)."""
    if d[:4] != b"NDSR" or len(d) < 0x20:
        return

    def ctl_at(c):
        return c + KEY_CTL <= len(d) and nvn2_ctl(d[c:c + KEY_CTL])

    def hits(o):
        count = min(16, (len(d) - o) // 16)
        return sum(1 for i in range(count) if ctl_at(struct.unpack_from("<I", d, o + 16 * i)[0]))

    o = max((0x10, 0x14), key=hits)
    vs = None
    while o + 16 <= len(d):
        c, cl, k, t = struct.unpack_from("<4I", d, o)
        if not (c or cl or k or t):
            break
        if not ctl_at(c):
            o += 8
            continue
        o += 16
        ctl = d[c:c + max(cl >> 4, KEY_CTL)]
        n = struct.unpack_from("<I", ctl, 0x44)[0]
        code = d[k:k + n]
        st = nvn2_stage(ctl, code) if len(code) == n else None
        if st is None:
            found.skipped["NDSR record with a code area outside the pack"] += 1
            continue
        got = found.add("%s#NDSR@%#x" % (label, c), ctl, code)
        if st == "vs":
            vs = got
        elif st == "ps" and vs:
            found.program([vs, got])
            vs = None


def sead_prim_shaders(d, label, found):
    """sead's primitive drawer for NVN2 (primitive_drawer_nvn2_shader.bin):
    four u32 offsets (vertex control section, pixel control section, vertex
    code area, pixel code area); each control section names its own length
    (+0x30) and its code area's (+0x44). True when d is one; then both
    shaders are taken, as one program. Ported from nxnative's shader
    extractor (sead_prim_shaders)."""
    if len(d) < 0x10:
        return False
    offs = struct.unpack_from("<4I", d, 0)
    shaders = []
    for st, c, k in (("vs", offs[0], offs[2]), ("ps", offs[1], offs[3])):
        if not (0x10 <= c and c + KEY_CTL <= len(d) and nvn2_ctl(d[c:c + KEY_CTL])):
            return False
        own = struct.unpack_from("<I", d, c + 0x30)[0]
        ctl = d[c:c + max(own, KEY_CTL)]
        n = struct.unpack_from("<I", ctl, 0x44)[0]
        code = d[k:k + n]
        if len(code) != n or nvn2_stage(ctl, code) != st:
            return False
        shaders.append(("%s#SEADPRIM@%#x" % (label, c), ctl, code))
    found.program([found.add(*sh) for sh in shaders])
    return True


def scan_blob(d, label, found):
    """GLSLC outputs and BNSH files anywhere in d; agl's and sead's
    containers as the file or as SARC members."""
    if d[:4] == b"BAHS":
        bahs_shaders(d, label, found)
        return
    if d[:4] == b"NDSR":
        ndsr_shaders(d, label, found)
        return
    if d[:4] == b"SARC":
        for nm, m in sarc_members(d):
            if m[:4] == b"BAHS":
                bahs_shaders(m, "%s/%s" % (label, nm), found)
            elif m[:4] == b"NDSR":
                ndsr_shaders(m, "%s/%s" % (label, nm), found)
    elif sead_prim_shaders(d, label, found):
        return
    # find, not "in": on a file mapped with mmap, "in" compares single bytes
    # and never matches the 4-byte magic.
    if d.find(GLSLC_MAGIC) >= 0:
        glslc_shaders(d, label, found)
    at = d.find(BNSH_MAGIC)
    while at >= 0:
        bnsh_shaders(d, at, label, found)
        at = d.find(BNSH_MAGIC, at + 8)


# --- Koei Tecmo containers --------------------------------------------------------

def idrk_entries(d):
    """RDB data: a run of IDRK entries, 'IDRK0000', u64 entry length, u64
    stored length, u64 length, u32, u32 file KTID, u32 type KTID, u32 flags
    (+0x2c), parameters, then the stored data at the end of the entry. .fdata
    files start with 'PDRK0000' and u64 0x10. -> (data start, end, flags)."""
    o = 0
    while o + 0x30 <= len(d):
        if d[o:o + 8] != IDRK:
            o = d.find(IDRK, o)
            if o < 0:
                return
        esz, csz = struct.unpack_from("<QQ", d, o + 8)
        if not esz:
            return
        yield o + esz - csz, o + esz, struct.unpack_from("<I", d, o + 0x2C)[0]
        o += esz


def idrk_data(d, a, b, flags, head=0):
    """An entry's data. Flags 0x100000 alone: chunks of u32 stored length and a
    zlib stream. 0x400000: chunks of u16 stored length, 8 bytes, the stream;
    LZ4 blocks when 0x100000 is set too (each at most 0x4000 inflated). A zero
    length ends. Anything else is stored. head: only the first bytes."""
    if not flags & 0x500000:
        return d[a:min(b, a + head) if head else b]
    new, lz4b = flags & 0x400000, flags & 0x500000 == 0x500000
    out = []
    while a + 4 <= b:
        if new:
            cs = struct.unpack_from("<H", d, a)[0]
            a += 10
        else:
            cs = struct.unpack_from("<I", d, a)[0]
            a += 4
        if not cs:
            break
        if lz4b:
            r = lz4_block(d[a:a + cs], 0x4000)
        elif head:
            return zlib.decompressobj().decompress(d[a:a + min(cs, 1024)], head)
        else:
            r = zlib.decompress(d[a:a + cs])
        if head:
            return r[:head]
        out.append(r)
        a += cs
    return b"".join(out)


def idrk_jobs(path, label, parts=12):
    """Split a large RDB data file's entries into ranges of about equal stored
    length; None for one that is read in one piece."""
    if parts < 2 or os.path.getsize(path) < IDRK_SPLIT_MIN_BYTES:
        return None
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        entries = list(idrk_entries(d))
    target = sum(b - a for a, b, _ in entries) // parts + 1
    jobs, cur, weight = [], [], 0
    for i, (a, b, flags) in enumerate(entries, 1):
        cur.append((a, b, flags))
        weight += b - a
        if weight >= target or i == len(entries):
            jobs.append((path, "%s[%d]" % (label, len(jobs)), ("idrk", tuple(cur)), weight))
            cur, weight = [], 0
    return jobs if len(jobs) > 1 else None


def idrk_shaders(path, label, found, entries=None):
    """KTGL keeps its shaders in G2S containers ('_S2G') and system resources
    ('_DOK') of GLSLC outputs; only those entries are inflated. entries: a
    range of them (idrk_jobs), else all."""
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for a, b, flags in idrk_entries(d) if entries is None else entries:
            if idrk_data(d, a, b, flags, 4) in (b"_S2G", b"_DOK"):
                glslc_shaders(idrk_data(d, a, b, flags), "%s#IDRK@%#x" % (label, a), found)


def kt_gz(d):
    """Koei Tecmo's chunked zlib: u32 chunk size (a power of two, at least
    0x10000), u32 chunk count, u32 inflated length, u32 stored length of each
    chunk, the chunks at 0x80 alignment, each a u32 length + one zlib stream,
    or plain when the stored length is the chunk's inflated length. None when
    d is not in this form."""
    if len(d) < 16:
        return None
    cs, n, tot = struct.unpack_from("<III", d)
    if cs < 0x10000 or cs & (cs - 1) or not n or n != (tot + cs - 1) // cs or 12 + 4 * n > len(d):
        return None
    sizes = struct.unpack_from("<%dI" % n, d, 12)
    o = (12 + 4 * n + 0x7F) & ~0x7F
    out = []
    for i, s in enumerate(sizes):
        if o + s > len(d):
            return None
        if s == min(cs, tot - i * cs):
            out.append(bytes(d[o:o + s]))
        else:
            ln = struct.unpack_from("<I", d, o)[0]
            try:
                out.append(zlib.decompress(d[o + 4:o + 4 + ln]))
            except zlib.error:
                return None
        o = (o + s + 0x7F) & ~0x7F
    return b"".join(out)


def linkdata_index(path):
    name = os.path.basename(path)
    if name == "DATA1.bin":
        idx = "DATA0.bin"
    elif name == "LINKDATA.BIN":
        idx = "LINKDATA.IDX"
    elif name.startswith("LD_") and name.endswith(".BIN"):
        idx = "LI_" + name[3:-4] + ".IDX"
    else:
        return None
    idx = os.path.join(os.path.dirname(path), idx)
    return idx if os.path.exists(idx) else None


def linkdata_shaders(path, label, found):
    """A LINKDATA archive: its index has 32-byte entries {u64 offset, u64
    inflated length, u64 stored length, u64 compressed}; each entry is read
    like a loose file (Koei Tecmo's chunked zlib when compressed)."""
    with open(linkdata_index(path), "rb") as f:
        idx = f.read()
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for i in range(len(idx) // 32):
            off, n, stored, comp = struct.unpack_from("<QQQQ", idx, i * 32)
            if not n:
                continue
            e = d[off:off + (stored if comp else n)]
            z = kt_gz(e)
            scan_blob(z if z is not None else e, "%s#%d" % (label, i), found)


# --- files ---------------------------------------------------------------------------

def nso_image(path):
    """An NSO's memory image: text, rodata and data at their memory offsets,
    each LZ4-compressed when its flag (bits 0..2 of +0x0c) is set, and
    checked against the SHA-256 in the header when bits 3..5 say so. A file
    cut short or damaged is a ValueError that says so."""
    with open(path, "rb") as f:
        d = f.read()
    if len(d) < 0x100 or d[:4] != b"NSO0":
        raise ValueError("%s is not an NSO" % path)
    flags = struct.unpack_from("<I", d, 0x0C)[0]
    heads = [struct.unpack_from("<III", d, 0x10 + 0x10 * i) +
             struct.unpack_from("<I", d, 0x60 + 4 * i) for i in range(3)]
    need = max(foff + csize for foff, _, _, csize in heads)
    if len(d) < need:
        raise ValueError("%s is cut short: %d of %d bytes. Copy the dump again." %
                         (path, len(d), need))
    segs = []
    for i, (name, (foff, moff, size, csize)) in enumerate(zip(("text", "rodata", "data"), heads)):
        raw = d[foff:foff + csize]
        if flags & (1 << i):
            try:
                seg = lz4_block(raw, size)
            except Exception as e:
                raise ValueError("%s is damaged: its %s does not decompress (%s). Copy the dump "
                                 "again." % (path, name, e)) from None
        else:
            seg = raw[:size]
        if flags & (8 << i) and hashlib.sha256(seg).digest() != d[0xA0 + 0x20 * i:0xC0 + 0x20 * i]:
            raise ValueError("%s is damaged: its %s does not match the hash in its header. Copy "
                             "the dump again." % (path, name))
        segs.append((moff, seg))
    img = bytearray(max(m + len(s) for m, s in segs))
    for m, s in segs:
        img[m:m + len(s)] = s
    return bytes(img)


def scan_files(n, jobs, out, nros=()):
    """([(label, part file name, {key: (stage, offset, ...)}, skipped) of each
    job], programs) for a batch of files, or for one range of an archive's
    files; their shaders are in <out>/parts/<part>."""
    part = "%d.bin" % n
    found = Found(os.path.join(out, "parts", part))
    results = []
    try:
        for path, label, extra, _size in jobs:
            found.index, found.skipped = {}, collections.Counter()
            scan_job(path, label, extra, found, nros)
            results.append((label, part, found.index, found.skipped))
    finally:
        found.close()
    return results, found.programs


def scan_job(path, label, extra, found, nros=()):
    """The shaders of one file, or of a range of an archive's files."""
    try:
        if extra == SMALL:
            with open(path, "rb") as f:
                cra = f.read(4) == o2n_cra.MAGIC
            ranges = cra_jobs(path, label, nros) if cra else ()
            if ranges is None:
                no_cra_table(label, found.skipped)
            for _path, _label, entries, _size in ranges or ():
                cra_shaders(path, label, entries, found)
            if not cra:
                scan_one(path, label, found)
        elif isinstance(extra, tuple) and len(extra) == 2 and extra[0] == "idrk":
            idrk_shaders(path, label.split("[", 1)[0], found, extra[1])
        elif isinstance(extra, tuple) and len(extra) == 2 and extra[0] == "kpka":
            with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
                kpka_shaders(d, label.split("[", 1)[0], found, extra[1])
        elif isinstance(extra, tuple) and len(extra) == 3 and extra[0] == "ue":
            with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
                ue_pak_shaders(d, label.split("[", 1)[0], found, extra[1], extra[2])
        elif extra is not None:
            cra_shaders(path, label.split("[", 1)[0], extra, found)
        else:
            scan_one(path, label, found)
    except Exception as e:
        # The pool hands a worker's exception back pickled. Some cannot be
        # (lz4's LZ4BlockError: its module "_block" does not import), and a
        # PicklingError would take the real error's place.
        raise RuntimeError("%s: %s" % (label, e)) from None


# --- Shin'en's SHN! shader files ---------------------------------------------------

def shn_blocks(d):
    """A SHN! file's blocks: 'SHN!', then {u32 offset, stored length, length,
    alignment, flags} of its data, {offset, stored length, length} of its
    pointer table and {offset, stored length, length, alignment, flags} of
    its GPU code. A block stored at its length is as it is, else one LZ4
    block. Raises ValueError when they do not fit the file."""
    if len(d) < 0x38:
        raise ValueError("header cut short")
    w = struct.unpack_from("<13I", d, 4)
    out = []
    for off, stored, size in ((w[0], w[1], w[2]), (w[5], w[6], w[7]), (w[8], w[9], w[10])):
        if off + stored > len(d):
            raise ValueError("a block outside the file")
        raw = d[off:off + stored]
        b = bytes(raw) if stored == size else lz4_block(raw, size)
        if len(b) != size:
            raise ValueError("a block shorter than its header says")
        out.append(b)
    return out


def shn_shaders(d, label, found):
    """The shaders of a SHN! file (.shdr). Its data block holds the NVN2
    control sections and the NVNshaderData records that name them ({u64 code
    offset, u64 control offset}). The pointer table names the data block's
    words that are offsets: u32 group count, then per group u32 target (-1:
    the data block, 1: the code block), u32 count and the words' offsets. A
    record is a code-block offset followed by a data-block offset of a
    control section; the control section names its own length (+0x30) and
    the code's (+0x44)."""
    try:
        data, table, gpu = shn_blocks(d)
        to, at = {}, 4
        for _ in range(struct.unpack_from("<I", table, 0)[0]):
            target, count = struct.unpack_from("<iI", table, at)
            to.setdefault(target, set()).update(struct.unpack_from("<%dI" % count, table, at + 8))
            at += 8 + 4 * count
    except Exception as e:  # the LZ4 decoders' errors, a cut table
        found.skipped["SHN! file not read: %s" % str(e).split(": ", 1)[-1]] += 1
        return
    for w in sorted(to.get(1, ())):
        if w + 8 not in to.get(-1, ()) or w + 16 > len(data):
            continue
        code_at, ctl_at = struct.unpack_from("<QQ", data, w)
        ctl = data[ctl_at:ctl_at + KEY_CTL]
        if not nvn2_ctl(ctl):
            continue
        nctl, ncode = struct.unpack_from("<I", data, ctl_at + 0x30)[0], \
            struct.unpack_from("<I", data, ctl_at + 0x44)[0]
        if ctl_at + nctl > len(data) or code_at + ncode > len(gpu):
            found.skipped["SHN! shader outside its block"] += 1
            continue
        found.add("%s#SHN@%#x" % (label, ctl_at), data[ctl_at:ctl_at + nctl],
                  gpu[code_at:code_at + ncode])


# --- Camelot's CRA archive -----------------------------------------------------

def cra_blob(d, label, found):
    """A CRA file or NARC member: unpacked by its first byte; a NARC's members
    each read the same way, anything else scanned."""
    try:
        d = o2n_cra.undo(d, zstd_decompress)
        if d[:4] == b"NARC":
            for i, m in enumerate(o2n_cra.narc_members(d, label)):
                cra_blob(m, "%s/%d" % (label, i), found)
            return
    except o2n_cra.Error as e:
        found.skipped["CRA member not read: %s" % str(e).split(": ", 1)[-1]] += 1
        print("o2n_shextract: %s: %s" % (label, e), file=sys.stderr)
        return
    scan_blob(d, label, found)


def cra_shaders(path, label, entries, found):
    """A range of a CRA archive's files. Sound streams and movies are left out
    by their first block, as unscrambling is the slow part."""
    with open(path, "rb") as f:
        for e in entries:
            if o2n_cra.head(f, e)[:4] in o2n_cra.SKIP_HEADS:
                continue
            where = "%s#%s" % (label, e[1])
            try:
                d = o2n_cra.read(f, e)
            except o2n_cra.Error as err:
                found.skipped["CRA file not read: %s" % str(err).split(": ", 1)[-1]] += 1
                print("o2n_shextract: %s: %s" % (where, err), file=sys.stderr)
                continue
            cra_blob(d, where, found)


def cra_jobs(path, label, nros, parts=64):
    """A CRA archive's files in ranges of about equal length, with the file
    table from the first NRO that holds one; None when none does."""
    idx = None
    for n in nros:
        try:
            with open(n, "rb") as f:
                idx = o2n_cra.Index(f.read())
            break
        except o2n_cra.Error:
            continue
    if idx is None:
        return None
    es = idx.files()
    step = sum(e[2] for e in es) / parts
    jobs, cur, size = [], [], 0
    for e in es:
        cur.append(e)
        size += e[2]
        if size >= step:
            jobs.append((path, "%s[%d-%d]" % (label, cur[0][0], cur[-1][0]), tuple(cur), size))
            cur, size = [], 0
    if cur:
        jobs.append((path, "%s[%d-%d]" % (label, cur[0][0], cur[-1][0]), tuple(cur), size))
    return jobs


def no_cra_table(label, skipped):
    skipped["CRA archive with no module that holds its file table"] += 1
    print("o2n_shextract: %s: a CRA archive, and no module holds its file table: "
          "start the game once on the console, then copy the modules it saved "
          "with scripts/sdftp.py pull-modules <profile>" % label, file=sys.stderr)


def kpka_entries(d):
    """(offset, compressed_size, uncompressed_size, flags) of each entry of a
    KPKA v4.x archive large enough to hold a shader. ValueError when its file
    table cannot be read."""
    if len(d) < 16:
        raise ValueError("KPKA archive cut short")
    _, major, minor, feature, total_files, _ = struct.unpack_from("<4sBBHII", d, 0)
    if major != 4:
        raise ValueError("KPKA archive of version %d.%d" % (major, minor))
    if feature & 0x08:
        raise ValueError("KPKA archive with an encrypted file table")
    if 16 + total_files * 48 > len(d):
        raise ValueError("KPKA archive with its file table cut short")
    entries = []
    for i in range(total_files):
        _, _, off, zsz, rsz, flags, _ = struct.unpack_from("<IIQQQQQ", d, 16 + i * 48)
        if rsz >= KEY_CTL:
            entries.append((off, zsz, rsz, flags))
    return entries


def kpka_data(d, file_size, data_start, off, zsz, flags, found):
    """Decompress one KPKA entry, recording skips on errors or missing codecs."""
    if off < data_start or off + zsz > file_size:
        found.skipped["KPKA entry outside the data area"] += 1
        return None
    comp = flags & 0xF
    raw = d[off:off + zsz]
    try:
        if comp == 0:
            return raw
        if comp == 1:
            return zlib.decompress(raw, -15)
        if comp == 2:
            dec = zstd_decompress(raw)
            if dec is None:
                found.skipped["zstd file (no zstd module)"] += 1
            return dec
    except Exception:  # zlib.error, zstd's ZstdError
        found.skipped["KPKA entry (decompression failed)"] += 1
        return None
    found.skipped["KPKA entry (unsupported compression %d)" % comp] += 1
    return None


def sdf_shaders(d, label, found):
    """Extract NVN2 control + code shader pairs from a Capcom RE Engine SDF blob."""
    pos = 0
    n = len(d)
    while True:
        pos = d.find(NVN2_CTL_MAGIC, pos)
        if pos < 0 or pos + KEY_CTL > n:
            break
        ctl_len = struct.unpack_from("<I", d, pos + 0x30)[0]
        code_len = struct.unpack_from("<I", d, pos + 0x44)[0]
        end = pos + ctl_len + code_len
        if ctl_len < KEY_CTL or end > n:
            pos += 8
            continue
        found.add(label, d[pos:pos + ctl_len], d[pos + ctl_len:end])
        pos = end


def kpka_shaders(d, label, found, entries):
    """Scan the given entries of a Capcom RE Engine KPKA archive (d, read by
    kpka_entries) for SDF shaders and GLSLC/BNSH blobs."""
    data_start = 16 + struct.unpack_from("<I", d, 8)[0] * 48
    for off, zsz, _, flags in entries:
        dec = kpka_data(d, len(d), data_start, off, zsz, flags, found)
        if not dec:
            continue
        where = "%s#KPKA@%#x" % (label, off)
        if dec[:4] == SDF_MAGIC:
            sdf_shaders(dec, where, found)
        if GLSLC_MAGIC in dec or BNSH_MAGIC in dec:
            scan_blob(dec, where, found)


def kpka_jobs(path, label, parts=12):
    """Split a large KPKA archive's entries into ranges weighted by compressed size."""
    size = os.path.getsize(path)
    if parts < 2 or size < KPKA_SPLIT_MIN_BYTES:
        return None
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        try:
            entries = kpka_entries(d)
        except ValueError:
            return None  # read as plain data, in one piece
    if not entries:
        return None
    total = sum(max(1, zsz) for _, zsz, _, _ in entries)
    target = max(1, (total + parts - 1) // parts)
    jobs, cur, weight, idx = [], [], 0, 0
    for e in entries:
        cur.append(e)
        weight += max(1, e[1])
        if weight >= target:
            jobs.append((path, "%s[%d]" % (label, idx), ("kpka", tuple(cur)), weight))
            cur, weight, idx = [], 0, idx + 1
    if cur:
        jobs.append((path, "%s[%d]" % (label, idx), ("kpka", tuple(cur)), weight))
    return jobs if len(jobs) > 1 else None


class UeReader:
    """Read an Unreal table without copying it out of the pak mapping."""

    def __init__(self, data, start, end):
        self.data, self.pos, self.end = data, start, end
        if not 0 <= start <= end <= len(data):
            raise ValueError("Unreal table outside the file")

    def skip(self, size):
        start = self.pos
        if start + size > self.end:
            raise ValueError("truncated Unreal table")
        self.pos += size
        return start

    def unpack(self, fmt):
        return struct.unpack_from(fmt, self.data, self.skip(struct.calcsize(fmt)))

    def fstring(self):
        (size,) = self.unpack("<i")
        encoding = "utf-16-le" if size < 0 else "utf-8"
        start = self.skip(-2 * size if size < 0 else size)
        return self.data[start:self.pos].decode(encoding).removesuffix("\0")


class UeShaderArchive(NamedTuple):
    name: str
    table: int
    count: int
    payload: int
    end: int


def ue_pak_magic(d):
    """Where the magic of an Unreal pak's footer is, in the file's last 256
    bytes (the footer ends the file; its length depends on the version), or -1."""
    return d.rfind(UE_PAK_MAGIC, max(1, len(d) - 256), max(1, len(d) - 4))


def ue_shader_archive(d, start, end, name):
    """Where a version 2 shader archive (.ushaderbytecode, at d[start:end])
    keeps its shader table and its code. ValueError when it is not one."""
    r = UeReader(d, start, end)
    (version,) = r.unpack("<I")
    if version != 2:
        raise ValueError("unsupported Unreal shader archive version %d" % version)
    for width in (20, 20, 16):  # shader map hashes, shader hashes, shader map entries
        (count,) = r.unpack("<I")
        r.skip(count * width)
    (count,) = r.unpack("<I")
    table = r.skip(count * UE_SHADER_ENTRY.size)
    for width in (16, 4):  # preload entries, shader indices
        (n,) = r.unpack("<I")
        r.skip(n * width)
    return UeShaderArchive(name, table, count, r.pos, end)


def ue_pak_archives(d, magic):
    """Yield shader archive locations or skip reasons in directory order."""
    footer = UeReader(d, magic + 4, len(d))
    (version,) = footer.unpack("<I")
    if version not in (10, 11):  # 8 and 9 have another index
        raise ValueError("Unreal pak of version %d (only 10 and 11 are read)" % version)
    if d[magic - 1]:
        raise ValueError("encrypted Unreal pak index")
    idx_off, idx_size, _ = footer.unpack("<QQ20s")
    if idx_off + idx_size > magic - 1:
        raise ValueError("Unreal pak primary index outside the file")
    index = UeReader(d, idx_off, idx_off + idx_size)
    index.fstring()  # mount point
    _, _, has_hash = index.unpack("<IQI")
    if has_hash:
        index.skip(36)
    (has_directory,) = index.unpack("<I")
    if not has_directory:
        raise ValueError("Unreal pak has no directory index")
    di_off, di_size, _ = index.unpack("<QQ20s")
    (encoded_size,) = index.unpack("<I")
    encoded = index.skip(encoded_size)
    if di_off + di_size > magic - 1:
        raise ValueError("Unreal pak directory index outside the file")
    directories = UeReader(d, di_off, di_off + di_size)
    (dir_count,) = directories.unpack("<I")
    for _ in range(dir_count):
        directory = directories.fstring()
        (files,) = directories.unpack("<I")
        for _ in range(files):
            name = directories.fstring()
            (eoff,) = directories.unpack("<i")
            if eoff < 0 or not name.lower().endswith(".ushaderbytecode"):
                continue
            try:
                entry = UeReader(d, encoded + eoff, encoded + encoded_size)
                # The encoded entry: flags, then a compression block size
                # when bits 0-5 are all set, the offset (32 bits when bit 31
                # is set), the uncompressed size (bit 30) and, only when
                # compressed, the stored size (bit 29).
                (flags,) = entry.unpack("<I")
                comp = (flags >> 23) & 0x3F
                if flags & 0x3F == 0x3F:
                    entry.skip(4)
                (off,) = entry.unpack("<I" if flags & (1 << 31) else "<Q")
                (size,) = entry.unpack("<I" if flags & (1 << 30) else "<Q")
                if flags & (1 << 22):
                    raise ValueError("encrypted Unreal pak shader archive")
                if comp:
                    raise ValueError("unsupported Unreal pak shader archive compression %d" % comp)
                start = off + 0x35  # inline FPakEntry header for uncompressed data
                if start + size > magic - 1:
                    raise ValueError("Unreal pak shader archive outside the data area")
                yield ue_shader_archive(d, start, start + size, directory + name)
            except ValueError as e:
                yield str(e)


def ue_shader_weights(d, archives):
    """Each shader entry's size, 0 for an archive that is skipped: the order
    and count ue_pak_shaders' entry ranges use."""
    for archive in archives:
        if isinstance(archive, str):
            yield 0
        else:
            end = archive.table + archive.count * UE_SHADER_ENTRY.size
            for at in range(archive.table, end, UE_SHADER_ENTRY.size):
                _, stored, unpacked, _ = UE_SHADER_ENTRY.unpack_from(d, at)
                yield max(stored, unpacked)


def ue_pak_jobs(path, label, parts=12):
    """Split a large Unreal .pak by shader entry across workers."""
    size = os.path.getsize(path)
    if parts < 2 or size < UE_PAK_SPLIT_MIN_BYTES:
        return None
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        magic = ue_pak_magic(d)
        if magic < 0:
            return None
        try:
            archives = tuple(ue_pak_archives(d, magic))
        except ValueError:
            return None
        weights = list(ue_shader_weights(d, archives))
    total = sum(weights)
    if not weights or not total:
        return None
    target = max(1, (total + parts - 1) // parts)
    jobs, start, wsum, idx = [], 0, 0, 0
    for i, w in enumerate(weights, 1):
        wsum += w
        if wsum >= target:
            jobs.append((path, "%s[%d]" % (label, idx), ("ue", archives, range(start, i)), wsum))
            start, wsum, idx = i, 0, idx + 1
    if start < len(weights):
        jobs.append((path, "%s[%d]" % (label, idx), ("ue", archives, range(start, len(weights))), wsum))
    return jobs if len(jobs) > 1 else None


def lslgsc_shader(d, label, found):
    """LSLGS* stores length-prefixed code and control sections in that order."""
    pos = d.find(NVN2_CTL_MAGIC, 4)
    while 0 <= pos <= len(d) - KEY_CTL:
        (ctl_len,) = struct.unpack_from("<I", d, pos + 0x30)
        (code_len,) = struct.unpack_from("<I", d, pos + 0x44)
        code_start = pos - 4 - code_len
        if (KEY_CTL <= ctl_len <= len(d) - pos and code_start >= 4 and
                struct.unpack_from("<I", d, pos - 4)[0] == ctl_len and
                struct.unpack_from("<I", d, code_start - 4)[0] == code_len):
            found.add(label, d[pos:pos + ctl_len], d[code_start:pos - 4])
            return
        pos = d.find(NVN2_CTL_MAGIC, pos + len(NVN2_CTL_MAGIC))
    found.skipped["invalid LSLGS shader bounds"] += 1


def ue_archive_shaders(d, label, found, archive, entries):
    """The given entries of one shader archive: LSLGS* records, GLSLC outputs
    and BNSH files, LZ4 entries decompressed."""
    source = "%s#%s" % (label, ascii(archive.name)[1:-1])
    for i in entries:
        at = archive.table + i * UE_SHADER_ENTRY.size
        off, size, unpacked, _ = UE_SHADER_ENTRY.unpack_from(d, at)
        start = archive.payload + off
        if start + size > archive.end:
            found.skipped["Unreal shader entry outside the archive"] += 1
            continue
        data = d[start:start + size]
        if size != unpacked:
            try:
                data = lz4_block(data, unpacked)
            except Exception:
                found.skipped["Unreal shader entry LZ4 decompression failed"] += 1
                continue
            if len(data) != unpacked:
                found.skipped["Unreal shader entry size mismatch"] += 1
                continue
        where = "%s[%d]" % (source, i)
        if data.startswith(b"LSLGS"):
            lslgsc_shader(data, where, found)
        if GLSLC_MAGIC in data or BNSH_MAGIC in data:
            scan_blob(data, where, found)


def ue_pak_shaders(d, label, found, archives, entries=None):
    """Scan all shader entries or a contiguous range across archive members."""
    start = 0
    for archive in archives:
        is_skip = isinstance(archive, str)
        end = start + (1 if is_skip else archive.count)
        if entries is not None and entries.stop <= start:
            break
        selected = (range(end - start) if entries is None else
                    range(max(0, entries.start - start), min(end, entries.stop) - start))
        if selected:
            if is_skip:
                found.skipped[archive] += 1
            else:
                ue_archive_shaders(d, label, found, archive, selected)
        start = end


def archive_shaders(d, head, label, found):
    """Reads a KPKA archive or an Unreal pak through its file table; False for
    any other file. An archive whose table cannot be read is read as plain
    data, like any other file, and the summary says why."""
    try:
        if head[:4] == KPKA_MAGIC:
            entries = kpka_entries(d)
        else:
            magic = ue_pak_magic(d)
            if magic < 0:
                return False
            archives = tuple(ue_pak_archives(d, magic))
    except ValueError as e:
        found.skipped["%s: read as plain data" % e] += 1
        return False
    if head[:4] == KPKA_MAGIC:
        kpka_shaders(d, label, found, entries)
    else:
        ue_pak_shaders(d, label, found, archives)
    return True


# --- UnityFS (.bundle) & Unity SerializedFile Shader (48) / ComputeShader (72) ---

UNITYFS_MAGIC = b"UnityFS\0"


def _unity_cstr(d, o):
    end = d.find(b"\0", o)
    if end < 0:
        raise ValueError("unterminated c-string")
    return d[o:end].decode("utf-8", "replace"), end + 1


def _unity_decomp(raw, size, comp):
    if comp == 0:
        return bytes(raw[:size])
    if comp in (2, 3):
        return lz4_block(raw, size)
    if comp == 1:
        return lzma.decompress(raw)
    raise ValueError("unsupported UnityFS compression %d" % comp)


def is_unity_serialized(head):
    """Quick header check for a loose Unity SerializedFile (versions 17..22)."""
    return len(head) >= 16 and 17 <= struct.unpack_from(">I", head, 8)[0] <= 22


def _unity_has_shader_type(head):
    """Fast check on the first block of a SerializedFile (v17..22): True if
    class_id 48 (Shader) or 72 (ComputeShader) appears in its type table."""
    if len(head) < 64:
        return True
    _, _, ver, data_off = struct.unpack_from(">IIII", head, 0)
    if not (17 <= ver <= 22):
        return False
    if ver >= 22:
        endian = head[16]
        _, _, data_off = struct.unpack_from(">IQQ", head, 20)
        o = 48
    else:
        endian = head[16]
        o = 20
    if endian != 0 or data_off == 0:
        return False
    try:
        _, o = _unity_cstr(head, o)
        o += 4
        has_tt = head[o] != 0
        o += 1
        tcnt = struct.unpack_from("<I", head, o)[0]
        o += 4
        if tcnt > 100000:
            return False
        for _ in range(tcnt):
            if o + 24 > len(head):
                return True  # header spans beyond first block; decompress to be safe
            cid = struct.unpack_from("<i", head, o)[0]
            if cid in (48, 72):
                return True
            o += 7
            if cid == 114:
                o += 16
            o += 16
            if has_tt:
                if o + 8 > len(head):
                    return True
                o = _unity_skip_typetree(head, o, ver)
                if ver >= 21:
                    if o + 4 > len(head):
                        return True
                    dcnt = struct.unpack_from("<I", head, o)[0]
                    o += 4 + dcnt * 4
        return False
    except Exception:
        return True


def unityfs_nodes(d):
    """Yield (node_name, bytes) from a UnityFS v6/v7/v8 bundle.
    Only decompresses the first block(s) of each CAB to check for Shader (48)
    or ComputeShader (72) before decompressing the rest of the bundle."""
    o = 8
    ver = struct.unpack_from(">I", d, o)[0]
    o += 4
    _, o = _unity_cstr(d, o)  # player version
    _, o = _unity_cstr(d, o)  # engine version
    file_size, comp_bi, uncomp_bi, flags = struct.unpack_from(">QIII", d, o)
    o += 20
    if ver >= 7 or (flags & 0x200):
        o = (o + 15) & ~15
    comp = flags & 0x3F
    if flags & 0x80:
        bi_raw = d[file_size - comp_bi:file_size]
        data_off = o
    else:
        bi_raw = d[o:o + comp_bi]
        data_off = o + comp_bi
    if flags & 0x200:
        data_off = (data_off + 15) & ~15
    bi = _unity_decomp(bi_raw, uncomp_bi, comp)
    bo = 16  # skip 16-byte hash
    nblocks = struct.unpack_from(">I", bi, bo)[0]
    bo += 4
    blocks = []
    uoff = 0
    coff = data_off
    for _ in range(nblocks):
        us, cs, bf = struct.unpack_from(">IIH", bi, bo)
        bo += 10
        blocks.append((uoff, us, coff, cs, bf & 0x3F))
        uoff += us
        coff += cs
    nnodes = struct.unpack_from(">I", bi, bo)[0]
    bo += 4
    nodes = []
    for _ in range(nnodes):
        noff, nsz, nfl = struct.unpack_from(">QQI", bi, bo)
        bo += 20
        nname, bo = _unity_cstr(bi, bo)
        nodes.append((nname, noff, nsz, nfl))

    # Fast pre-check: only inspect CAB nodes (skip .resS / .resource) via their first block
    cache = {}
    def get_block(bi_idx):
        if bi_idx not in cache:
            _uo, us, co, cs, cmp_ = blocks[bi_idx]
            cache[bi_idx] = _unity_decomp(d[co:co + cs], us, cmp_)
        return cache[bi_idx]

    need_nodes = []
    for nname, noff, nsz, _nfl in nodes:
        if nname.lower().endswith((".ress", ".resource")):
            continue
        # Find block containing noff
        b0 = None
        for bi_idx, (uo, us, _co, _cs, _cmp) in enumerate(blocks):
            if uo <= noff < uo + us:
                b0 = bi_idx
                break
        if b0 is None:
            continue
        blk = get_block(b0)
        rel = noff - blocks[b0][0]
        head = blk[rel:rel + min(nsz, 8192)]
        if _unity_has_shader_type(head):
            need_nodes.append((nname, noff, nsz))

    if not need_nodes:
        return

    for nname, noff, nsz in need_nodes:
        out_parts = []
        nend = noff + nsz
        for bi_idx, (uo, us, _co, _cs, _cmp) in enumerate(blocks):
            be = uo + us
            if be <= noff or uo >= nend:
                continue
            blk = get_block(bi_idx)
            s0 = max(0, noff - uo)
            s1 = min(us, nend - uo)
            out_parts.append(blk[s0:s1])
        yield nname, b"".join(out_parts)


def _unity_scan_raw_nvn2(buf, label, found):
    """Fallback for bare NVN2 control+code pairs without a GLSLC wrapper."""
    for m in re.finditer(re.escape(CTL_MAGIC), buf):
        o = m.start()
        if o + 0x48 > len(buf):
            continue
        ctl_len = struct.unpack_from("<I", buf, o + 0x30)[0]
        code_len = struct.unpack_from("<I", buf, o + 0x44)[0]
        if ctl_len < 0x48 or ctl_len > 0x100000 or code_len == 0 or code_len > 0x4000000:
            continue
        if o + ctl_len > len(buf):
            continue
        ctl = buf[o:o + ctl_len]
        if not nvn2_ctl(ctl):
            continue
        # Try code immediately after control (or aligned to 0x100)
        for c_off in (o + ctl_len, (o + ctl_len + 0xFF) & ~0xFF):
            if c_off + code_len <= len(buf):
                code = buf[c_off:c_off + code_len]
                if nvn2_ok(ctl, code):
                    found.add("%s#NVN2@%#x" % (label, o), ctl, code)
                    break


def _unity_scan_shader_obj(obj, label, found):
    """Extract LZ4-compressed shader subprogram blobs from a Unity Shader (48) object."""
    n = len(obj)
    if n < 64:
        return
    # Scan 4-byte aligned positions for (platforms, offsets[][], compLens[][], decompLens[][], blob)
    for p in range(0, n - 48, 4):
        np_ = struct.unpack_from("<I", obj, p)[0]
        if not (1 <= np_ <= 8) or p + 4 + np_ * 4 + 16 > n:
            continue
        plats = struct.unpack_from("<%dI" % np_, obj, p + 4)
        if not all(0 < pl < 64 for pl in plats):
            continue
        q = p + 4 + np_ * 4
        # Read 3 parallel vector<vector<uint32>>: offsets, compLens, decompLens
        vecs = []
        ok = True
        for _ in range(3):
            if q + 4 > n or struct.unpack_from("<I", obj, q)[0] != np_:
                ok = False
                break
            q += 4
            outer = []
            for _j in range(np_):
                if q + 4 > n:
                    ok = False
                    break
                cnt = struct.unpack_from("<I", obj, q)[0]
                q += 4
                if cnt > 65536 or q + cnt * 4 > n:
                    ok = False
                    break
                outer.append(struct.unpack_from("<%dI" % cnt, obj, q))
                q += cnt * 4
            if not ok:
                break
            vecs.append(outer)
        if not ok or q + 4 > n:
            continue
        offs, clens, dlens = vecs
        if any(len(offs[i]) != len(clens[i]) or len(offs[i]) != len(dlens[i]) for i in range(np_)):
            continue
        blob_len = struct.unpack_from("<I", obj, q)[0]
        bstart = q + 4
        if blob_len == 0 or bstart + blob_len > n:
            continue
        # Validate every segment fits inside blob and decomp >= comp > 0
        valid = True
        total_segs = 0
        for i in range(np_):
            for o_, cl, dl in zip(offs[i], clens[i], dlens[i]):
                if cl == 0 or dl < cl or dl > 64 * 1024 * 1024 or o_ + cl > blob_len:
                    valid = False
                    break
                total_segs += 1
            if not valid:
                break
        if not valid or total_segs == 0:
            continue
        blob = obj[bstart:bstart + blob_len]
        for i in range(np_):
            for si, (o_, cl, dl) in enumerate(zip(offs[i], clens[i], dlens[i])):
                try:
                    decomp = blob[o_:o_ + cl] if cl == dl else lz4_block(blob[o_:o_ + cl], dl)
                except Exception:
                    found.skipped["Unity shader subprogram LZ4 decompression failed"] += 1
                    continue
                seg_label = "%s#p%d#s%d" % (label, plats[i], si)
                before = len(found.index)
                scan_blob(decomp, seg_label, found)
                if len(found.index) == before and CTL_MAGIC in decomp:
                    _unity_scan_raw_nvn2(decomp, seg_label, found)
        return


def _unity_skip_typetree(d, o, ver):
    ncnt, ssz = struct.unpack_from("<II", d, o)
    o += 8
    node_sz = 32 if ver >= 19 else 24
    return o + ncnt * node_sz + ssz


def unity_scan_serialized(d, label, found, scan_raw=True):
    """Scan a Unity SerializedFile (v17..v22) for Shader (48) and ComputeShader (72)."""
    if scan_raw:
        scan_blob(d, label, found)
    if len(d) < 48:
        return
    meta_sz, file_sz, ver, data_off = struct.unpack_from(">IIII", d, 0)
    if not (17 <= ver <= 22):
        return
    if ver >= 22:
        if len(d) < 64:
            return
        endian = d[16]
        meta_sz, file_sz, data_off = struct.unpack_from(">IQQ", d, 20)
        o = 48
    else:
        endian = d[16]
        o = 20
    if endian != 0 or data_off >= len(d) or file_sz > len(d) + 16:
        return
    try:
        _, o = _unity_cstr(d, o)  # unity version
        o += 4  # target platform
        has_tt = d[o] != 0
        o += 1
        tcnt = struct.unpack_from("<I", d, o)[0]
        o += 4
        if tcnt > 100000:
            return
        class_ids = []
        for _ in range(tcnt):
            cid = struct.unpack_from("<i", d, o)[0]
            o += 4
            is_stripped = d[o]
            o += 1
            o += 2  # script_type_index
            if cid == 114:
                o += 16  # script_id
            o += 16  # old_type_hash
            if has_tt:
                o = _unity_skip_typetree(d, o, ver)
                if ver >= 21:
                    dcnt = struct.unpack_from("<I", d, o)[0]
                    o += 4 + dcnt * 4
            class_ids.append(cid)
        ocnt = struct.unpack_from("<I", d, o)[0]
        o += 4
        if ocnt > 500000:
            return
        for _ in range(ocnt):
            o = (o + 3) & ~3
            if ver >= 22:
                pid, bstart, bsz, tidx = struct.unpack_from("<qqIi", d, o)
                o += 24
            else:
                pid, bstart, bsz, tidx = struct.unpack_from("<qIIi", d, o)
                o += 20
            if 0 <= tidx < len(class_ids) and class_ids[tidx] in (48, 72):
                a = data_off + bstart
                b = a + bsz
                if 0 <= a < b <= len(d):
                    obj = d[a:b]
                    olabel = "%s#id%d" % (label, pid)
                    if class_ids[tidx] == 48:
                        _unity_scan_shader_obj(obj, olabel, found)
                    else:
                        scan_blob(obj, olabel, found)
                        if CTL_MAGIC in obj:
                            _unity_scan_raw_nvn2(obj, olabel, found)
    except Exception:
        found.skipped["Unity SerializedFile not read"] += 1
        return


def unityfs_shaders(d, label, found):
    """Scan a UnityFS bundle's CAB nodes for Shader and ComputeShader assets."""
    try:
        for nname, ndata in unityfs_nodes(d):
            unity_scan_serialized(ndata, "%s/%s" % (label, nname), found, scan_raw=True)
    except Exception as e:
        found.skipped["UnityFS bundle not read: %s" % str(e).split(": ", 1)[-1]] += 1


def scan_one(path, label, found):
    if label == "main":
        scan_blob(nso_image(path), "main", found)
        return
    if label.startswith("nro:"):
        with open(path, "rb") as f:
            scan_blob(f.read(), label, found)
        return
    with open(path, "rb") as f:
        head = f.read(16)
    if head[:8] in (IDRK, PDRK):
        idrk_shaders(path, label, found)
    elif head[:4] == SHN_MAGIC:
        with open(path, "rb") as f:
            shn_shaders(f.read(), label, found)
    elif linkdata_index(path):
        linkdata_shaders(path, label, found)
    elif os.path.getsize(path):
        with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
            if archive_shaders(d, head, label, found):
                return
            if head[:8] == UNITYFS_MAGIC:
                unityfs_shaders(d, label, found)
            elif head[:4] == ZSTD_MAGIC:
                z = zstd_decompress(d)
                if z is None:
                    found.skipped["zstd file (no zstd module)"] += 1
                else:
                    scan_blob(z, label, found)
            else:
                z = kt_gz(d)
                if z is not None:
                    scan_blob(z, label, found)
                else:
                    scan_blob(d, label, found)
                    if is_unity_serialized(head):
                        unity_scan_serialized(d, label, found, scan_raw=False)


MODULE_DIR = "modules"  # include/o2n/config.h O2N_MODULE_DIR
DUMP_TOOL_FILES = (".listing",)  # no game files (tools/host/o2n_nup.py ARTIFACTS)


def saved_modules(beside, given):
    """The .nro files of the modules folder next to a folder of the dump
    (its exefs or romfs) that are not given already (the same file by path);
    ._<name> is macOS' own beside one.
    tools/host/o2n_movies.py reads them too."""
    d = os.path.join(os.path.dirname(os.path.normpath(beside)), MODULE_DIR)
    if not os.path.isdir(d):
        return []
    have = {os.path.realpath(n) for n in given}
    found = [os.path.join(d, n) for n in sorted(os.listdir(d))
             if n.endswith(".nro") and not n.startswith("._") and os.path.realpath(os.path.join(d, n)) not in have]
    if found:
        print("o2n_shextract: %d module(s) from %s" % (len(found), d), flush=True)
    return found


def folder_files(root, prefix, leave=()):
    """(path, label, size) of every file under root, in path order."""
    files, folders = [], [(root, prefix)]
    while folders:
        d, at = folders.pop()
        with os.scandir(d) as entries:
            for e in entries:
                if e.is_dir():
                    if not e.is_symlink():
                        folders.append((e.path, at + e.name + "/"))
                elif e.name not in leave:
                    files.append((e.path, at + e.name, e.stat().st_size))
    return sorted(files)


def batches(jobs):
    """The jobs in groups of one task each: small files together (a task per
    file costs more than most files), everything else alone."""
    group, size = [], 0
    for job in jobs:
        if job[2] != SMALL:
            yield [job]
            continue
        if group and (len(group) == BATCH_FILES or size + job[3] > BATCH_BYTES):
            yield group
            group, size = [], 0
        group.append(job)
        size += job[3]
    if group:
        yield group


def main():
    args = sys.argv[1:]
    jobs_n = os.cpu_count() or 4
    nros, extra = [], {}
    while len(args) >= 2 and args[0] in ("-j", "--nro", "--romfs"):
        if args[0] == "-j":
            jobs_n = int(args[1])
        elif args[0] == "--nro":
            nros.append(args[1])
        else:
            label, eq, d = args[1].partition("=")
            if not eq or not re.fullmatch(r"[A-Za-z0-9_-]+", label) or label in extra:
                sys.exit("o2n_shextract: --romfs takes <label>=<dir>, each label once")
            if not os.path.isdir(d):
                sys.exit("o2n_shextract: no folder %s" % d)
            extra[label] = d
        args = args[2:]
    if len(args) != 3:
        sys.exit(__doc__)
    exefs, romfs, out = args
    try:
        dictionaries = load_zstd_dictionaries(romfs, *(d for _, d in sorted(extra.items())))
    except (RuntimeError, ValueError) as e:
        sys.exit("o2n_shextract: %s" % e)
    main_nso = os.path.join(exefs, "main")
    if not os.path.isfile(main_nso):
        sys.exit("o2n_shextract: no main in %s" % exefs)
    nros += saved_modules(exefs, nros)
    files = folder_files(romfs, "/")
    for label, d in sorted(extra.items()):
        files += folder_files(d, label + ":/", DUMP_TOOL_FILES)
    # The indexes of LINKDATA archives are read with their archive.
    indexes = {linkdata_index(p) for p, _, _ in files} - {None}
    jobs = [(main_nso, "main", None, 0)]
    jobs += [(n, "nro:" + os.path.basename(n), None, os.path.getsize(n)) for n in nros]
    skipped = collections.Counter()
    for p, r, sz in files:
        if p in indexes:
            continue
        if sz < SMALL_BYTES:
            jobs.append((p, r, SMALL, sz))
            continue
        with open(p, "rb") as f:
            head = f.read(8)
        if head[:4] == o2n_cra.MAGIC:
            cj = cra_jobs(p, r, nros)
            if cj is None:
                no_cra_table(r, skipped)
            else:
                jobs += cj
            continue
        ranges = None
        if head[:4] == KPKA_MAGIC:
            ranges = kpka_jobs(p, r, max(jobs_n, 8))
        elif head in (IDRK, PDRK):
            ranges = idrk_jobs(p, r, max(jobs_n, 8))
        if ranges is None and sz >= UE_PAK_SPLIT_MIN_BYTES:
            ranges = ue_pak_jobs(p, r, max(jobs_n, 8))
        jobs += ranges or [(p, r, None, sz)]
    # Largest first, so one long file does not run alone at the end.
    jobs[1:] = sorted(jobs[1:], key=lambda j: -j[3])
    parts = os.path.join(out, "parts")
    os.makedirs(parts, exist_ok=True)
    for old in os.listdir(parts):
        os.unlink(os.path.join(parts, old))
    keys = {}
    per_src = collections.Counter()
    conflicts = []
    results = {}
    programs = set()
    with cf.ProcessPoolExecutor(jobs_n, initializer=set_zstd_dictionaries,
                                initargs=(dictionaries,)) as ex:
        futures = [ex.submit(scan_files, n, group, out, nros)
                   for n, group in enumerate(batches(jobs))]
        done = 0
        for fu in cf.as_completed(futures):
            try:
                res, progs = fu.result()
            except RuntimeError as e:
                ex.shutdown(wait=False, cancel_futures=True)
                sys.exit("o2n_shextract: %s" % e)
            for label, part, index, sk in res:
                results[label] = (part, index)
                skipped.update(sk)
            programs |= progs
            done += len(res)
            print("o2n_shextract: %d/%d files, %s: %d shader(s)" % (
                done, len(jobs), res[-1][0], sum(len(r[2]) for r in res)), flush=True)
    # Keys in job order (main, then the RomFS by size), the first copy kept.
    for _p, label, _cra, _size in jobs:
        part, index = results[label]
        for k, (st, off, nctl, ncode, where) in index.items():
            if k in keys:
                if keys[k][1] != st:
                    conflicts.append("%s: stage %s at %s, %s at %s" % (
                        k, keys[k][1], keys[k][6], st, where))
                continue
            keys[k] = (k, st, part, off, nctl, ncode, where)
            per_src[label.split("[", 1)[0]] += 1
    with open(os.path.join(out, "shaders.tsv"), "w") as f:
        f.write("key\tstage\tpart\toffset\tcontrol\tcode\tsource\n")
        for k in sorted(keys):
            f.write("%s\t%s\t%s\t%d\t%d\t%d\t%s\n" % keys[k])
    with open(os.path.join(out, "programs.tsv"), "w") as f:
        f.write("\t".join(STAGES[:5]) + "\n")
        for prog in sorted(programs):
            f.write("\t".join(prog) + "\n")
    by_stage = collections.Counter(v[1] for v in keys.values())
    lines = ["shaders: %d (%s)" % (len(keys), ", ".join("%s %d" % (s, by_stage[s])
                                                         for s in STAGES if by_stage[s]))]
    lines.append("graphics programs of two or more stages in the containers: %d" % len(programs))
    lines.append("by source (where each key was first found):")
    for label, n in per_src.most_common():
        lines.append("  %7d %s" % (n, label))
    if skipped:
        lines.append("skipped:")
        for why, n in skipped.most_common():
            lines.append("  %7d %s" % (n, why))
    if conflicts:
        lines.append("one key with two stages (kept the first):")
        lines += ["  " + c for c in conflicts[:50]]
    with open(os.path.join(out, "summary.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
