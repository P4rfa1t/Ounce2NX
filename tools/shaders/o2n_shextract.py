"""Finds every NVN2 shader in a Switch 2 dump: the first step of a shader pack.

usage: o2n_shextract.py [-j N] [--nro <file>]... [--romfs <label>=<dir>]... [--ue-aes-key-file FILE]
                       [--ue-local-ini FILE]
                       <exefs dir> <romfs dir> <out dir>
       o2n_shextract.py [-j N] --nup FILE [--keys FILE] [<exefs dir>] <out dir>
       o2n_shextract.py --captures <private log dir> <new out dir>

The last form imports diagnostic shader-<key>.nvn2 files as a separate
extraction for incremental builds. Keep both directories outside the repository.

Every <build ID>.nro in the modules folder next to <exefs dir> (where
scripts/sdftp.py pull-modules puts the modules the runtime saved on the
console) is read as if given with --nro. --romfs adds another RomFS read
like <romfs dir>, a DLC's: its files are named <label>:/<path> (a label of
letters, digits, _ and -); files a dump tool adds (.listing) are left out.

Writes into <out dir>:
  parts/<n>.bin  the shaders found in one file or batch (omitted if empty):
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
    decompression (magic 28 b5 2f fd; a frame that names a dictionary takes
    it from the game's Pack/ZsDic.pack.zs) or Koei Tecmo's chunked zlib;
    SARC archives store members uncompressed, so their BNSH files are found
    too;
  - agl's shader archives (.sharcb, magic BAHS: the agl and gsys resource
    packs of Nintendo's engine) and agl's NDSR pack (its dynamic
    super-resolution upscaler), loose or as SARC members; sead's primitive
    drawer (primitive_drawer_nvn2_shader.bin): four offsets, then the two
    control sections and code areas;
  - Koei Tecmo RDB data (.fdata / .rdb files: PDRK and IDRK entries): the
    G2S containers and system resources in the entries;
  - Capcom RE Engine .pak archives (KPKA v4.x): NVN2 control and code sections
    in SDF\\0 entries, and GLSLC outputs and BNSH files in ordinary
    and block-indexed archive entries;
  - Unreal Engine .pak archives (v10 and v11): v2 .ushaderbytecode and inline shader
    maps in GlobalShaderCache, .uasset and .ushaderbytecode members;
  - Unreal Engine 4.27 IoStore v3: inline shader maps in type-2 export bundles
    and UE5 v7/v8 shader libraries and code groups streamed from .utoc/.ucas
    pairs. Oodle blocks use the optional o2n_ooz helper. Encrypted archives
    use a local AES key file;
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
  - Unity: the Shader and ComputeShader objects in its asset files, loose or
    in UnityFS bundles (a Shader's programs are LZ4 blocks): GLSLC outputs,
    BNSH files and control sections with their code behind them.
Shaders of other stages than vertex, hull, domain, geometry, pixel and
compute (task, mesh, ray tracing), GLSLC outputs of the Switch 1's format
and files in containers not listed here are not taken; the summary counts
what was skipped. Containers of other engines need a reader of their own.

The original readers are ported from nxnative's shader extractor
(dm/gfx/tools/shader_split.py), which documents each format with the games it
was found in. MIT, Copyright (c) 2026 seedds: see LICENSE-nxnative.txt here.
Reads only the dump you point it at; the output is game data, keep it
outside the tree. Run it with external/shader-venv/bin/python3 (make
shader-tools): without the lz4 module, LZ4 data is decoded in Python, slowly.
"""
import bisect
import collections
import concurrent.futures as cf
from contextlib import ExitStack, nullcontext
import io
import functools
import hashlib
import lzma
import mmap
import os
import posixpath
import re
import shutil
import struct
import sys
import time
from typing import NamedTuple
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(os.path.dirname(HERE), "host")]
import o2n_cra  # noqa: E402
from o2n_ue_aes import Aes, UE_AES_ERROR, key_file_from_ini, read_key  # noqa: E402
import o2n_zbic  # noqa: E402

# Bump when extraction changes its output format, keys or bytes.
EXTRACT_FORMAT = 9
IDRK_SPLIT_MIN_BYTES = 64 << 20
KPKA_SPLIT_MIN_BYTES = 64 << 20
UE_PAK_SPLIT_MIN_BYTES = 64 << 20
CRA_SPLIT_MIN_BYTES = 2 << 20
LOOSE_BATCH_MAX_FILES = 512
LOOSE_BATCH_MAX_BYTES = 16 << 20
LOOSE_BATCH_FILE_BYTES = 2 << 20
LOOSE_READ_BYTES = 256 << 10
LARGE_LOOSE_BYTES = 64 << 20
LARGE_LOOSE_IN_FLIGHT = 2
CRA_NO_MODULE = "CRA archive with no module that holds its file table"

CTL_MAGIC = bytes.fromhex("34127698")
GLSLC_MAGIC = b"\x91\x68\x86\x19"
BNSH_MAGIC = b"BNSH\0\0\0\0"
ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"
IDRK, PDRK = b"IDRK0000", b"PDRK0000"
KPKA_MAGIC = b"KPKA"
KPKA_HEADER = struct.Struct("<4sBBHII")
KPKA_ENTRY = struct.Struct("<IIQQQQQ")
UE_PAK_MAGIC = b"\xe1\x12\x6f\x5a"
UE_SHADER_ENTRY = struct.Struct("<QIIB")
IOSTORE_MAGIC = b"-==--==--==--==-"
IOSTORE_HEADER = struct.Struct("<16sB3x9IQ16sB7xQ")
IOSTORE_EXPORT_BUNDLE = 2
SHN_MAGIC = b"SHN!"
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
        if i + lit > n or len(out) + lit > size:
            raise ValueError("invalid LZ4 literal length")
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
        if not 0 < off <= len(out) or len(out) + ml > size:
            raise ValueError("invalid LZ4 match")
        start = len(out) - off
        if off >= ml:
            out += out[start:start + ml]
        else:
            for k in range(ml):
                out.append(out[start + k])
    return bytes(out)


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


def load_zstd_dictionaries(romfs, *more, files=()):
    """Load Pack/ZsDic.pack.zs from each RomFS, including virtual archive members."""
    contents = []
    if _zstd is not None:  # else every zstd file is skipped, and the summary says so
        if files:
            paths = (path for path, label, _size in files
                     if label.split(":", 1)[-1].strip("/").replace("\\", "/") == "Pack/ZsDic.pack.zs")
        else:
            paths = (os.path.join(d, "Pack", "ZsDic.pack.zs") for d in (romfs,) + more)
            paths = [path for path in paths if os.path.isfile(path)]
        for path in paths:
            contents += [raw for raw in read_zstd_dictionaries(path) if raw not in contents]
    set_zstd_dictionaries(contents)
    return contents


def read_zstd_dictionaries(path):
    """The Zstandard dictionaries in one ZsDic.pack.zs archive."""
    with _source(path) as f:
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


def zstd_dictionary(d):
    """The dictionary the zstd frame d names, None when it names none."""
    dictionary_id = _zstd.get_frame_info(d).dictionary_id if _zstd else 0
    if dictionary_id and dictionary_id not in _ZSTD_DICTS:
        raise RuntimeError("Zstandard dictionary %d is missing; keep Pack/ZsDic.pack.zs "
                           "in the dump's romfs folder (and a DLC's in its own)" % dictionary_id)
    return _ZSTD_DICTS.get(dictionary_id)


def zstd_decompress(d):
    if _zstd is None:
        return None
    d = bytes(d)
    return _zstd.decompress(d, zstd_dict=zstd_dictionary(d))


# --- control sections and keys ------------------------------------------------

def nvn2_ctl(ctl):
    """An NVN2 control section: magic, version 0xc9 at +4, at least 0x48 bytes."""
    return len(ctl) >= KEY_CTL and ctl[:8] == NVN2_CTL_MAGIC


def variant_tag(ctl, stage):
    # Exactly the compiler inputs beyond KEY_CTL (o2n_shbuild, nvn_shader_identity.h).
    if stage == "cs" and len(ctl) >= 0xbc:
        fields = b"C" + bytes(ctl[0x58:0x6c]) + bytes(ctl[0xa9:0xab]) + bytes(ctl[0xb1:0xb6]) + bytes(ctl[0xba:0xbc])
    elif stage == "gs" and len(ctl) > 0x5a:
        fields = b"G" + bytes([bool(ctl[0x5a])])
    else:
        return 0
    return int.from_bytes(hashlib.sha256(fields).digest()[:8], "big")


def legacy_key(ctl, code):
    head = bytes(ctl[:0x30]) + bytes(4) + bytes(ctl[0x34:KEY_CTL])
    return hashlib.sha256(head + bytes(code)).hexdigest()[:16]


def shader_key(ctl, code):
    key = int(legacy_key(ctl, code), 16)
    return "%016x" % (key ^ variant_tag(ctl, nvn2_stage(ctl, code)))


def preserve_singletons(keys, parts, programs):
    """Use existing profile keys unless several variants actually share one."""
    groups = collections.defaultdict(list)
    for key, (_, stage, part, off, nctl, _, _) in keys.items():
        if stage in ("cs", "gs"):
            with open(os.path.join(parts, part), "rb") as f:
                f.seek(off)
                tag = variant_tag(f.read(nctl), stage)
            groups["%016x" % (int(key, 16) ^ tag)].append(key)
    rename = {}
    for base, variants in groups.items():
        if len(variants) > 1:
            print("NVN2 control variants for %s: %s" % (base, ", ".join(variants)))
        elif variants[0] != base:
            if base in keys:
                raise ValueError("ambiguous shader key " + base)
            rename[variants[0]] = base
            keys[base] = (base, *keys.pop(variants[0])[1:])
    return {tuple(rename.get(k, k) for k in prog) for prog in programs}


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
    """Write shaders to a part as they are found (each key once per source),
    and keep the programs and skip counts."""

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
    w = lambda o: _unpack("<I", d, h + o)[0]  # noqa: E731
    if w(0x30) != NVN2_VERSION or w(0x44):
        return None
    size, n = w(0x5C), w(0x64)
    if not 0 < size <= len(d) - h or not 0 < n <= 16 or h + 0xA8 + 0x98 * n > len(d):
        return None
    secs = []
    for i in range(n):
        s = h + 0xA8 + 0x98 * i
        ssz, soff, typ = _unpack("<3I", d, s)
        if typ:
            continue
        co, ko, kn, cn = _unpack("<4I", d, s + 0x30)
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
    cursor = 0
    while (h := d.find(GLSLC_MAGIC, cursor)) >= 0:
        cursor = h + len(GLSLC_MAGIC)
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
        return _unpack("<Q", d, at)[0] if 0 <= at <= len(d) - 8 else None

    if d[base + 0x60:base + 0x64] != b"grsc" or base + 0x88 > len(d):
        found.skipped["BNSH magic without a grsc block"] += 1
        return
    nvar = _unpack("<I", d, base + 0x7C)[0]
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
            pctl, pcode, ncode, nctl = _unpack("<QQII", d, base + sc + 8)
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
    hl, _, _, doff = _unpack(order + "HHII", d, 4)
    if hl + 12 > len(d):
        return []
    n = _unpack(order + "H", d, hl + 6)[0]
    names = hl + 12 + 16 * n + 8
    if not names <= doff <= len(d):
        return []
    out = []
    for i in range(n):
        _, attr, a, b = _unpack(order + "IIII", d, hl + 12 + 16 * i)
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
    asz, acnt = _unpack("<II", d, arr)
    end = arr + asz
    strays = max(1, len(entries) // 100)
    if not acnt or end > region or acnt < len(entries) - strays:
        return None
    o, recs = arr + 8, []
    for _ in range(acnt):
        if o + 0x20 > end:
            return None
        rs, kind = _unpack("<II", d, o)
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
    psz, pcnt = _unpack("<II", d, o)
    if o + psz > len(d) or not pcnt:
        return []
    q, bases = o + 8, []
    for _ in range(pcnt):
        if q + 16 > o + psz:
            return []
        rs, _nl, _mask, base = _unpack("<IIII", d, q)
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
    rsz, region = _unpack("<II", d, 0x18)
    if region < 0x20 or region + rsz > len(d):
        found.skipped["agl shader archive with its code region outside the file"] += 1
        return
    cand = {}
    for a in range(0, region - 16, 4):
        off, z, csz, rel = _unpack("<IIIi", d, a)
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
        return sum(1 for i in range(count) if ctl_at(_unpack("<I", d, o + 16 * i)[0]))

    o = max((0x10, 0x14), key=hits)
    vs = None
    while o + 16 <= len(d):
        c, cl, k, t = _unpack("<4I", d, o)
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
    offs = _unpack("<4I", d, 0)
    shaders = []
    for st, c, k in (("vs", offs[0], offs[2]), ("ps", offs[1], offs[3])):
        if not (0x10 <= c and c + KEY_CTL <= len(d) and nvn2_ctl(d[c:c + KEY_CTL])):
            return False
        own = _unpack("<I", d, c + 0x30)[0]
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
    scan_bnsh(d, label, found)


def scan_bnsh(d, label, found):
    at = d.find(BNSH_MAGIC)
    while at >= 0:
        bnsh_shaders(d, at, label, found)
        at = d.find(BNSH_MAGIC, at + 8)


def weighted_ranges(weights, workers):
    """Contiguous entry ranges of roughly equal weight, in archive order."""
    target = max(1, (sum(weights) + workers - 1) // workers)
    start, weight = 0, 0
    ranges = []
    for i, size in enumerate(weights, 1):
        if weight and size >= target:
            ranges.append((range(start, i - 1), weight))
            start, weight = i - 1, 0
        weight += size
        if weight >= target:
            ranges.append((range(start, i), weight))
            start, weight = i, 0
    if start < len(weights):
        ranges.append((range(start, len(weights)), weight))
    return ranges if len(ranges) > 1 else []


# --- Capcom RE Engine archives -------------------------------------------------

def kpka_entry_count(d):
    if len(d) < KPKA_HEADER.size:
        raise ValueError("KPKA header cut short")
    magic, major, _, feature, count, _ = _unpack(KPKA_HEADER.format, d)
    if magic != KPKA_MAGIC or major != 4:
        raise ValueError("unsupported KPKA header")
    if feature & 0x08:
        raise ValueError("encrypted KPKA table")
    if KPKA_HEADER.size + count * KPKA_ENTRY.size > len(d):
        raise ValueError("KPKA table outside the file")
    return count


def kpka_ranges(path, size, workers):
    """Weight TOC ranges by stored size without reading the entry data."""
    if workers < 2 or size < KPKA_SPLIT_MIN_BYTES:
        return []
    with _source(path) as f, _mapped(f) as d:
        try:
            count = kpka_entry_count(d)
        except ValueError:
            return []  # The scan job reports the skip once.
        end = KPKA_HEADER.size + count * KPKA_ENTRY.size
        weights = [entry[3] for entry in KPKA_ENTRY.iter_unpack(d[KPKA_HEADER.size:end])]
    return weighted_ranges(weights, workers)


def sdf_shaders(d, label, found):
    """SDF and OCIO store NVN2 code immediately after each control section."""
    kind = "OCIO" if d[:4] == b"OCIO" else "SDF"
    pos = d.find(NVN2_CTL_MAGIC, 4)
    while pos >= 0:
        if nvn2_ctl(d[pos:pos + KEY_CTL]):
            ctl_len = _unpack("<I", d, pos + 0x30)[0]
            code_len = _unpack("<I", d, pos + 0x44)[0]
            code_at = pos + ctl_len
            end = code_at + code_len
            if ctl_len >= KEY_CTL and end <= len(d):
                found.add("%s#%s@%#x" % (label, kind, pos), d[pos:code_at], d[code_at:end])
                pos = d.find(NVN2_CTL_MAGIC, end)
                continue
        found.skipped["invalid %s shader bounds" % kind] += 1
        pos = d.find(NVN2_CTL_MAGIC, pos + 8)


def kpka_blocks(d, table, index, stored, logical):
    """In a block-indexed entry the TOC offset is a block number."""
    if table + 8 > len(d):
        raise ValueError("KPKA block header truncated")
    block_size, count = _unpack("<II", d, table)
    data_start = table + 8 + 8 * count
    if not 0 < block_size < (1 << 22) or data_start > len(d):
        raise ValueError("invalid KPKA block table")
    blocks = (logical + block_size - 1) // block_size
    if index + blocks > count:
        raise ValueError("KPKA block range outside the table")
    for i in range(index, index + blocks):
        descriptor, = _unpack("<Q", d, table + 8 + 8 * i)
        off, size = descriptor & ((1 << 42) - 1), descriptor >> 42
        if not size or size > stored or off < data_start or off + size > len(d):
            raise ValueError("invalid KPKA block descriptor")
        stored -= size
        data = d[off:off + size]
        if size != block_size and data.startswith(b"\x28\xb5\x2f\xfd"):
            if _zstd is None:
                raise ValueError("KPKA zstd entry (no zstd module)")
            try:
                decoder = _zstd.ZstdDecompressor(zstd_dict=zstd_dictionary(data))
                data = decoder.decompress(data, block_size + 1)
            except Exception as e:
                raise ValueError("KPKA block decompression failed") from e
            if not decoder.eof:
                raise ValueError("incomplete or oversized KPKA block")
        take = min(block_size, logical)
        if not take <= len(data) <= block_size:
            raise ValueError("KPKA block size mismatch")
        yield data[:take]
        logical -= take
    if stored:
        raise ValueError("KPKA block stored size mismatch")


def kpka_block_data(d, table, index, stored, logical):
    # Most block entries are large media files. Only materialize an entry
    # for random access if its logical bytes contain a shader signature.
    tail = b""
    candidate = False
    for block in kpka_blocks(d, table, index, stored, logical):
        if not candidate:
            window = tail + block
            candidate = (b"SDF\0" in window or b"OCIO" in window or
                         GLSLC_MAGIC in window or BNSH_MAGIC in window)
            tail = window[-7:]
    if candidate:
        return b"".join(kpka_blocks(d, table, index, stored, logical))
    return b""


def kpka_shaders(path, label, found, entries=None):
    """Scan a KPKA v4 archive or one range of its 48-byte TOC entries."""
    with _source(path) as f, _mapped(f) as d:
        try:
            count = kpka_entry_count(d)
        except ValueError as e:
            found.skipped[str(e)] += 1
            scan_loose(d, label, found)
            return
        table_end = KPKA_HEADER.size + count * KPKA_ENTRY.size
        for i in range(count) if entries is None else entries:
            at = KPKA_HEADER.size + i * KPKA_ENTRY.size
            _, _, off, zsz, rsz, flags, _ = _unpack(KPKA_ENTRY.format, d, at)
            if rsz < KEY_CTL:
                continue
            compression = flags & 0xf
            if flags & 0x01000000:
                try:
                    data = kpka_block_data(d, table_end, off, zsz, rsz)
                except ValueError as e:
                    found.skipped[str(e)] += 1
                    continue
                if not data:
                    continue
                compression = 0
            else:
                if off < table_end or off + zsz > len(d):
                    found.skipped["KPKA entry outside the data area"] += 1
                    continue
                if compression > 2:
                    found.skipped["unknown KPKA compression %d" % compression] += 1
                    continue
                data = d[off:off + zsz]
            try:
                if compression == 1:
                    data = zlib.decompress(data, -15)
                elif compression == 2:
                    data = zstd_decompress(data)
            except Exception:
                found.skipped["KPKA entry decompression failed"] += 1
                continue
            if data is None:
                found.skipped["KPKA zstd entry (no zstd module)"] += 1
                continue
            if len(data) != rsz:
                found.skipped["KPKA entry size mismatch"] += 1
                continue
            where = "%s#KPKA@%#x" % (label, off)
            if data[:4] in (b"SDF\0", b"OCIO"):
                sdf_shaders(data, where, found)
            if GLSLC_MAGIC in data or BNSH_MAGIC in data:
                scan_blob(data, where, found)


# --- Unreal Engine archives ----------------------------------------------------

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
        return _unpack(fmt, self.data, self.skip(struct.calcsize(fmt)))

    def fstring(self):
        (size,) = self.unpack("<i")
        encoding = "utf-16-le" if size < 0 else "utf-8"
        start = self.skip(-2 * size if size < 0 else size)
        value = self.data[start:self.pos].decode(encoding)
        if size and not value.endswith("\0"):
            raise ValueError("unterminated Unreal string")
        return value.removesuffix("\0")


class UeShaderArchive(NamedTuple):
    name: str
    table: int
    count: int
    payload: int
    end: int


class UePakMember(NamedTuple):
    name: str
    method: str
    encrypted: bool
    size: int
    block_size: int
    blocks: tuple


def ue_pak_magic(d):
    return d.rfind(UE_PAK_MAGIC, max(1, len(d) - 256), len(d) - 4)


def ue_shader_archive(d, start, end, name):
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


def aes_aligned(size):
    return (size + 15) & ~15


def ue_index(d, bounds, limit, kind, encrypted, key_file):
    off, size, digest = bounds
    if off + size > limit:
        raise ValueError("Unreal pak %s index outside the file" % kind)
    data = d[off:off + size]
    if encrypted:
        with Aes(read_key(key_file)) as aes:
            data = aes.crypt(data)
    if hashlib.sha1(data).digest() != digest:
        if encrypted:
            raise ValueError(UE_AES_ERROR + "PAK %s index SHA-1 mismatch. Check the key and dump." % kind)
        raise ValueError("Unreal pak %s index SHA-1 mismatch" % kind)
    return data


def ue_pak_header(r):
    off, stored, size, method, _ = r.unpack("<QQQI20s")
    blocks = ()
    if method:
        (count,) = r.unpack("<I")
        table = r.skip(count * 16)
        blocks = tuple(_unpack("<QQ", r.data, i) for i in range(table, r.pos, 16))
    flags, block_size = r.unpack("<BI")
    return off, stored, size, method, blocks, flags, block_size


def ue_pak_member(d, off, size, method, encrypted, methods, limit, name, key_file):
    if method and (method > len(methods) or methods[method - 1] not in (b"zlib", b"zstd", b"oodle", b"lz4")):
        raise ValueError("unsupported Unreal pak shader archive compression %d" % method)
    if encrypted and not key_file:
        read_key(key_file)
    if off + 0x35 > limit:
        raise ValueError("Unreal pak shader archive outside the data area")
    r = UeReader(d, off, limit)
    _, stored, raw, header_method, blocks, flags, block_size = ue_pak_header(r)
    if raw != size or header_method != method or bool(flags & 1) != encrypted:
        raise ValueError("Unreal pak shader member and index disagree")
    if flags & 2:
        return None
    if method:
        if (not blocks or (len(blocks) > 1 and
                           (not block_size or (size + block_size - 1) // block_size != len(blocks)))):
            raise ValueError("invalid Unreal pak shader compression blocks")
        blocks = tuple((off + start, end - start) for start, end in blocks)
    else:
        if stored != size:
            raise ValueError("Unreal pak uncompressed shader member size mismatch")
        blocks = ((r.pos, size),)
    end = r.pos
    for start, length in blocks:
        if length < 0 or start < end or start + (aes_aligned(length) if encrypted else length) > limit:
            raise ValueError("Unreal pak shader archive outside the data area")
        end = start + (aes_aligned(length) if encrypted else length)
    if not encrypted and not method and name.lower().endswith(".ushaderbytecode"):
        start = r.pos
        try:
            return ue_shader_archive(d, start, start + size, name)
        except ValueError:
            if d.find(b"LSLGS", start, start + size) < 0:
                raise
    return UePakMember(name, methods[method - 1].decode("ascii") if method else "",
                       encrypted, size, size if len(blocks) == 1 else block_size, blocks)


def ue_pak_archives(d, magic, key_file=None):
    """Yield shader archive locations or skip reasons in directory order."""
    footer = UeReader(d, magic + 4, len(d))
    (version,) = footer.unpack("<I")
    if not 8 <= version <= 11:
        raise ValueError("unsupported Unreal pak version %d" % version)
    encrypted = bool(d[magic - 1])
    primary = footer.unpack("<QQ20s")
    if version == 9:
        footer.skip(1)  # frozen-index flag
    methods = tuple(d[i:i + 32].split(b"\0", 1)[0].lower()
                    for i in range(footer.pos, len(d) - 31, 32))
    primary_data = ue_index(d, primary, magic - 1, "primary", encrypted, key_file)
    index = UeReader(primary_data, 0, len(primary_data))
    index.fstring()  # mount point
    file_count, _, has_hash = index.unpack("<IQI")
    limit = primary[0]
    if has_hash:
        path_hash = index.unpack("<QQ20s")
        ue_index(d, path_hash, magic - 1, "path-hash", encrypted, key_file)
        limit = min(limit, path_hash[0])
    (has_directory,) = index.unpack("<I")
    if not has_directory:
        if not file_count:
            return
        raise ValueError("Unreal pak has no directory index")
    directory_index = index.unpack("<QQ20s")
    (encoded_size,) = index.unpack("<I")
    encoded = index.skip(encoded_size)
    non_encoded = []
    if index.end - index.pos >= 4:
        (count,) = index.unpack("<I")
        for _ in range(count):
            non_encoded.append(ue_pak_header(index))
    directory_data = ue_index(d, directory_index, magic - 1, "directory", encrypted, key_file)
    directories = UeReader(directory_data, 0, len(directory_data))
    limit = min(limit, directory_index[0])
    (dir_count,) = directories.unpack("<I")
    for _ in range(dir_count):
        directory = directories.fstring()
        (files,) = directories.unpack("<I")
        for _ in range(files):
            name = directories.fstring()
            (eoff,) = directories.unpack("<i")
            lower = name.lower()
            if not (lower.endswith((".ushaderbytecode", ".uasset")) or "globalshadercache" in lower):
                continue
            try:
                if eoff < 0:
                    if -eoff > len(non_encoded):
                        continue  # deleted or pruned directory entry
                    off, _, size, method, _, flags, _ = non_encoded[-eoff - 1]
                    if flags & 2:
                        continue
                    is_encrypted = bool(flags & 1)
                else:
                    entry = UeReader(primary_data, encoded + eoff, encoded + encoded_size)
                    (flags,) = entry.unpack("<I")
                    if flags & 0x3f == 0x3f:
                        entry.skip(4)  # explicit block size
                    method = (flags >> 23) & 0x3f
                    (off,) = entry.unpack("<I" if flags & (1 << 31) else "<Q")
                    (size,) = entry.unpack("<I" if flags & (1 << 30) else "<Q")
                    is_encrypted = bool(flags & (1 << 22))
                member = ue_pak_member(d, off, size, method, is_encrypted, methods,
                                       limit, directory + name, key_file)
                if member is not None:
                    yield member
            except ValueError as e:
                yield str(e)


def ue_shader_weights(d, archives):
    for archive in archives:
        if isinstance(archive, str):
            yield 0  # One slot keeps this skip in directory order across ranges.
        elif isinstance(archive, UePakMember):
            yield archive.size
        else:
            end = archive.table + archive.count * UE_SHADER_ENTRY.size
            for at in range(archive.table, end, UE_SHADER_ENTRY.size):
                _, stored, unpacked, _ = _unpack(UE_SHADER_ENTRY.format, d, at)
                yield max(stored, unpacked)


def ue_pak_ranges(path, size, workers, key_file=None):
    """Split large paks by shader entry, carrying only table locations to workers."""
    if workers < 2 or size < UE_PAK_SPLIT_MIN_BYTES or not size:
        return (), ()
    with _source(path) as f, _mapped(f) as d:
        magic = ue_pak_magic(d)
        if magic < 0:
            return (), ()
        try:
            archives = tuple(ue_pak_archives(d, magic, key_file))
        except ValueError:
            return (), ()  # The scan job reports the skip once.
        ranges = weighted_ranges(list(ue_shader_weights(d, archives)), workers)
    return (ranges, archives) if ranges else ((), ())


def lslgs_bounds(d):
    """Find the length-prefixed code and control sections in an LSLGS shader."""
    pos = d.find(NVN2_CTL_MAGIC, 4)
    while 0 <= pos <= len(d) - KEY_CTL:
        (ctl_len,) = _unpack("<I", d, pos + 0x30)
        (code_len,) = _unpack("<I", d, pos + 0x44)
        code_start = pos - 4 - code_len
        if (KEY_CTL <= ctl_len <= len(d) - pos and code_start >= 4 and
                _unpack("<I", d, pos - 4)[0] == ctl_len and
                _unpack("<I", d, code_start - 4)[0] == code_len):
            return pos, ctl_len, code_start
        pos = d.find(NVN2_CTL_MAGIC, pos + len(NVN2_CTL_MAGIC))
    return None


def lslgs_shader(d, label, found):
    bounds = lslgs_bounds(d)
    if bounds is None:
        found.skipped["invalid LSLGS shader bounds"] += 1
    else:
        pos, ctl_len, code_start = bounds
        found.add(label, d[pos:pos + ctl_len], d[code_start:pos - 4])


MAX_INLINE_SHADER = 16 << 20
# Long LZ4 literal lengths have one extension byte for every 255 bytes.
INLINE_PREFIX = 4 + 1 + 1 + MAX_INLINE_SHADER // 255
INLINE_WINDOW = 1 << 20
UE_SHADER_FREQUENCIES = ("vertex", "hull", "domain", "pixel", "geometry", "compute",
                         "ray generation", "ray miss", "ray hit group", "ray callable")


def inline_prefixes(d, marker):
    yield marker  # Uncompressed bytecode.
    if marker and 5 <= d[marker - 1] >> 4 < 15:
        yield marker - 1
    if marker >= 2 and d[marker - 1] < 255:
        pos = marker - 2
        while pos >= 4 and d[pos] == 255:
            yield pos
            pos -= 1
        if pos >= 4 and d[pos] >> 4 == 15:
            yield pos


def inline_record(d, marker, final):
    """Identify a shader-map row by its literal LSLGS prefix and paired sizes.

    The same row occurs in counted global maps and in maps embedded in export
    payloads. The 20-byte hash is opaque. Validate each row independently of
    the surrounding export serialization.
    """
    pending = False
    for start in inline_prefixes(d, marker):
        if start < 24:  # 20-byte hash, then the stored byte count.
            continue
        (size,) = _unpack("<I", d, start - 4)
        end = start + size
        if not marker + 5 <= end or size > MAX_INLINE_SHADER:
            continue
        if end + 5 > len(d):
            pending = not final
            continue
        raw_size, frequency = _unpack("<IB", d, end)
        if not 0 <= frequency < len(UE_SHADER_FREQUENCIES):
            continue
        if start == marker:
            if raw_size != size:
                continue
            bytecode = d[start:end]
        else:
            if not size < raw_size <= MAX_INLINE_SHADER:
                continue
            try:
                bytecode = lz4_block(d[start:end], raw_size)
            except Exception:
                # The native and Python LZ4 decoders raise different types.
                continue
            if len(bytecode) != raw_size:
                continue
        if bytecode.startswith(b"LSLGS"):
            bounds = lslgs_bounds(bytecode)
            # Ray records can hold several control sections in one payload.
            # Classify them by frequency even without a single program boundary.
            if bounds is not None or (frequency >= 6 and NVN2_CTL_MAGIC in bytecode):
                return (end + 5, frequency, bytecode, bounds), False
    return None, pending


class InlineShaders:
    """Scan a byte stream without retaining the complete member or export bundle."""

    def __init__(self, source, found):
        self.source, self.found = source, found
        self.data = bytearray()
        self.cursor = self.offset = 0

    def feed(self, data, *, final=False):
        self.data.extend(data)
        if not final and len(self.data) - self.cursor < INLINE_WINDOW:
            return
        while True:
            marker = self.data.find(b"LSLGS", self.cursor)
            if marker < 0:
                self.cursor = max(self.cursor, len(self.data) - 4)
                break
            row, pending = inline_record(self.data, marker, final)
            if pending:
                self.cursor = marker
                break
            self.cursor = marker + 5
            if row is None:
                continue
            self.cursor, frequency, bytecode, bounds = row
            if frequency >= 6:
                self.found.skipped["Unreal shader frequency %d (%s, unsupported)" %
                                   (frequency, UE_SHADER_FREQUENCIES[frequency])] += 1
            else:
                ctl, ctl_len, code = bounds
                where = "%s@0x%x" % (self.source, self.offset + marker)
                self.found.add(where, bytecode[ctl:ctl + ctl_len], bytecode[code:ctl - 4])
        discard = max(0, self.cursor - INLINE_PREFIX - 24)
        if discard:
            del self.data[:discard]
            self.offset += discard
            self.cursor -= discard


class MissingOodle(ValueError):
    """Keep a missing dependency distinct from corrupt data or a wrong key."""


@functools.lru_cache(maxsize=1)
def ooz_decoder():
    import ctypes
    name = "o2n_ooz.dll" if os.name == "nt" else "libo2n_ooz.so"
    path = os.path.join(HERE, "..", "..", "external", "bin", name)
    try:
        decode = ctypes.CDLL(os.path.abspath(path)).o2n_ooz
    except (OSError, AttributeError):
        raise MissingOodle("Unreal Oodle: build the decoder with bash scripts/build-ooz.sh") from None
    decode.argtypes = (ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t)
    decode.restype = ctypes.c_size_t
    return decode


def ue_inflate(data, method, size):
    if method in ("oodle", "lz4") and not 0 < size <= 256 << 20:
        raise ValueError("invalid Unreal compression block size")
    if method == "oodle":
        import ctypes
        decode = ooz_decoder()
        buf = ctypes.create_string_buffer(size)
        if decode(data, len(data), buf, size) != size:
            raise ValueError("invalid Unreal Oodle block")
        return buf.raw
    elif method == "lz4":
        try:
            data = lz4_block(data, size)
        except Exception:
            raise ValueError("invalid Unreal LZ4 block") from None
    elif method == "zlib":
        z = zlib.decompressobj()
        data = z.decompress(data, size + 1)
        if not z.eof or z.unused_data:
            raise ValueError("invalid Unreal Zlib block")
    elif method == "zstd":
        if _zstd is None:
            raise ValueError("Unreal Zstd block needs Python 3.14 or backports.zstd")
        z = _zstd.ZstdDecompressor(zstd_dict=zstd_dictionary(data))
        try:
            data = z.decompress(data, size + 1)
        except _zstd.ZstdError:
            raise ValueError("invalid Unreal Zstd block") from None
        if not z.eof or z.unused_data:
            raise ValueError("invalid Unreal Zstd block")
    if len(data) != size:
        raise ValueError("Unreal compression block size mismatch")
    return data


def ue_pak_blocks(d, member, key_file):
    with ExitStack() as stack:
        aes = stack.enter_context(Aes(read_key(key_file))) if member.encrypted else None
        remaining = member.size
        for start, size in member.blocks:
            step = max(1, size) if member.method else INLINE_WINDOW
            for off in range(0, size, step):
                length = min(size - off, step)
                at = start + off
                data = d[at:at + (aes_aligned(length) if aes else length)]
                if aes:
                    data = aes.crypt(data)[:length]
                raw_size = min(remaining, member.block_size) if member.method else length
                try:
                    yield ue_inflate(data, member.method, raw_size)
                except MissingOodle:
                    raise
                except (ValueError, zlib.error) as e:
                    if aes:
                        raise ValueError(UE_AES_ERROR + "cannot inflate a PAK member. Check the key and dump.") from None
                    raise ValueError("cannot inflate an Unreal PAK shader member: %s" % e) from None
                remaining -= raw_size
        if remaining:
            raise ValueError("incomplete Unreal pak shader member")


def ue_archive_shaders(d, label, found, archive, entries):
    # Keep archive paths safe to include in the tab-separated source column.
    source = "%s#%s" % (label, ascii(archive.name)[1:-1])
    for i in entries:
        at = archive.table + i * UE_SHADER_ENTRY.size
        off, size, unpacked, _ = _unpack(UE_SHADER_ENTRY.format, d, at)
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
            lslgs_shader(data, where, found)
        if GLSLC_MAGIC in data or BNSH_MAGIC in data:
            scan_blob(data, where, found)


def ue_pak_member_shaders(d, label, found, member, key_file):
    try:
        if member.name.lower().endswith(".ushaderbytecode"):
            bytecode = b"".join(ue_pak_blocks(d, member, key_file))
            try:
                archive = ue_shader_archive(bytecode, 0, len(bytecode), member.name)
            except ValueError:
                if b"LSLGS" not in bytecode:
                    if member.encrypted:
                        raise ValueError(UE_AES_ERROR + "cannot read a PAK shader member. Check the key and dump.")
                    raise
            else:
                ue_archive_shaders(bytecode, label, found, archive, range(archive.count))
                return
            blocks = (bytecode,)
        else:
            blocks = ue_pak_blocks(d, member, key_file)
        scanner = InlineShaders("%s#%s" % (label, ascii(member.name)[1:-1]), found)
        for block in blocks:
            scanner.feed(block)
        scanner.feed(b"", final=True)
    except ValueError as e:
        found.skipped[str(e)] += 1


def ue_pak_shaders(d, label, found, archives, entries=None, key_file=None):
    """Scan all shader entries or a contiguous range across archive members."""
    start = 0
    for archive in archives:
        is_skip = isinstance(archive, str)
        end = start + (archive.count if isinstance(archive, UeShaderArchive) else 1)
        if entries is not None and entries.stop <= start:
            break
        selected = (range(end - start) if entries is None else
                    range(max(0, entries.start - start), min(end, entries.stop) - start))
        if selected:
            if is_skip:
                found.skipped[archive] += 1
            elif isinstance(archive, UePakMember):
                ue_pak_member_shaders(d, label, found, archive, key_file)
            else:
                ue_archive_shaders(d, label, found, archive, selected)
        start = end


# --- Unreal Engine IoStore ----------------------------------------------------

class IoStoreToc(NamedTuple):
    version: int
    entries: int
    ids_at: int
    offsets_at: int
    blocks_at: int
    block_count: int
    block_size: int
    partitions: int
    partition_size: int
    methods: tuple
    encrypted: bool
    directory_at: int
    directory_size: int


def iostore_toc(d):
    r = UeReader(d, 0, len(d))
    (magic, version, header_size, entries, blocks, block_width, methods, method_width,
     block_size, directory_size, partitions, _, _, flags, partition_size) = r.unpack(IOSTORE_HEADER.format)
    if magic != IOSTORE_MAGIC:
        raise ValueError("invalid Unreal IoStore TOC magic")
    if version not in (3, 7, 8):
        raise ValueError("unsupported Unreal IoStore TOC version %d" % version)
    minimum = 144 if version >= 7 else IOSTORE_HEADER.size
    if header_size < minimum or block_width != 12 or not 0 < block_size <= 0xffffff:
        raise ValueError("invalid Unreal IoStore TOC layout")
    if not partitions or not partition_size or (methods and not method_width):
        raise ValueError("invalid Unreal IoStore partition or compression table")
    r.skip(header_size - r.pos)
    ids_at = r.skip(entries * 12)
    offsets_at = r.skip(entries * 10)
    if version >= 7:
        # The seed count occupies the old padding after ContainerFlags.
        seeds, overflow = _unpack("<I8xI", d, 84)
        r.skip(4 * (seeds + overflow))
    blocks_at = r.skip(blocks * block_width)
    methods_at = r.skip(methods * method_width)
    names = ("",) + tuple(d[i:i + method_width].split(b"\0", 1)[0].decode("ascii").lower()
                          for i in range(methods_at, r.pos, method_width or 1))
    if flags & 4:  # TOC and block signatures precede the directory index.
        (signature_size,) = r.unpack("<I")
        r.skip(2 * signature_size + 20 * blocks)
    directory_at = r.skip(directory_size)
    if version >= 7:
        # v8 replaced the 32-byte chunk hash with a 20-byte hash and
        # added three padding bytes after the flags.
        r.skip(entries * (24 if version == 8 else 33))
    return IoStoreToc(version, entries, ids_at, offsets_at, blocks_at, blocks, block_size, partitions,
                      partition_size, names, bool(flags & 2), directory_at, directory_size)


def validate_iostore_directory(data, entries):
    r = UeReader(data, 0, len(data))
    r.fstring()  # Mount point
    (dirs,) = r.unpack("<I")
    dir_at = r.skip(16 * dirs)
    (files,) = r.unpack("<I")
    file_at = r.skip(12 * files)
    (strings,) = r.unpack("<I")
    for _ in range(strings):
        r.fstring()
    if r.end - r.pos >= 16:
        raise ValueError("unexpected data after the Unreal IoStore directory")
    none = 0xffffffff
    for name, child, sibling, first_file in struct.iter_unpack("<4I", data[dir_at:dir_at + 16 * dirs]):
        if ((name != none and name >= strings) or (child != none and child >= dirs) or
                (sibling != none and sibling >= dirs) or (first_file != none and first_file >= files)):
            raise ValueError("invalid Unreal IoStore directory entry")
    for name, next_file, chunk in struct.iter_unpack("<3I", data[file_at:file_at + 12 * files]):
        if name >= strings or (next_file != none and next_file >= files) or chunk >= entries:
            raise ValueError("invalid Unreal IoStore file entry")


def iostore_chunks(d, toc):
    kinds = (8, 9) if toc.version >= 7 else (IOSTORE_EXPORT_BUNDLE,)
    chunks = []
    for i in range(toc.entries):
        kind = d[toc.ids_at + 12 * i + 11]
        if kind not in kinds:
            continue
        at = toc.offsets_at + 10 * i
        offset = int.from_bytes(d[at:at + 5], "big")
        length = int.from_bytes(d[at + 5:at + 10], "big")
        if length:
            chunks.append((offset, length, i))
    return sorted(chunks)


def iostore_block(d, toc, files, i, aes):
    at = toc.blocks_at + 12 * i
    block = d[at:at + 12]
    physical = int.from_bytes(block[:5], "little")
    stored = int.from_bytes(block[5:8], "little")
    size = int.from_bytes(block[8:11], "little")
    method = block[11]
    if not 0 < size <= toc.block_size or not stored:
        raise ValueError("invalid Unreal IoStore compression block size")
    if method >= len(toc.methods) or toc.methods[method] not in ("", "zlib", "zstd", "oodle", "lz4"):
        raise ValueError("unsupported Unreal IoStore compression method %d" % method)
    partition, offset = divmod(physical, toc.partition_size)
    read_size = aes_aligned(stored) if aes else stored
    if partition >= len(files) or offset + read_size > toc.partition_size:
        raise ValueError("Unreal IoStore block outside its partition")
    f = files[partition]
    f.seek(offset)
    data = f.read(read_size)
    if len(data) != read_size:
        raise ValueError("truncated Unreal IoStore UCAS block")
    if aes:
        data = aes.crypt(data)[:stored]
    try:
        return ue_inflate(data, toc.methods[method], size)
    except MissingOodle:
        raise
    except (ValueError, zlib.error) as e:
        if aes and not toc.directory_size:
            raise ValueError(UE_AES_ERROR + "cannot inflate an IoStore block. Check the key and dump.") from None
        raise ValueError("cannot inflate an Unreal IoStore block: %s" % e) from None


def iostore_library(data, chunks, pieces, label, found):
    """UE5 FIoStoreShaderCodeArchiveHeader. Group IDs reference type-9 chunks."""
    r = UeReader(data, 0, len(data))
    (version,) = r.unpack("<I")
    if version != 1:
        raise ValueError("unsupported Unreal IoStore shader library version %d" % version)

    def table(width):
        (count,) = r.unpack("<I")
        return r.skip(count * width), count

    _, maps = table(20)
    _, hashes = table(20)
    ids, groups = table(12)
    _, map_count = table(8)
    codes, shaders = table(8)
    entries, group_count = table(16)
    indices, total = table(4)
    if (maps, hashes, groups, len(data)) != (map_count, shaders, group_count, r.pos):
        raise ValueError("invalid Unreal shader library tables")
    for group in range(groups):
        key = data[ids + group * 12:ids + (group + 1) * 12]
        chunk = chunks.get(key)
        at, count, raw, stored = struct.unpack_from("<4I", data, entries + group * 16)
        if not chunk or key[-1] != 9 or chunk[1] != stored:
            raise ValueError("missing or mismatched Unreal shader group chunk")
        if not count or at + count > total or not 0 < stored <= raw <= 256 << 20:
            raise ValueError("invalid Unreal shader group bounds")
        payload = b"".join(pieces(chunk))
        if raw != stored:
            # Shader-group compression is independent of UCAS block compression.
            payload = ue_inflate(payload, "oodle", raw)
        end = raw
        for j in reversed(range(at, at + count)):
            (index,) = struct.unpack_from("<I", data, indices + j * 4)
            if index >= shaders:
                raise ValueError("invalid Unreal shader index")
            (packed,) = struct.unpack_from("<Q", data, codes + index * 8)
            # Low four bits are frequency, then 30 bits each for group and offset.
            start = packed >> 34
            if ((packed >> 4) & 0x3fffffff) != group or start >= end:
                raise ValueError("invalid Unreal shader group offset")
            # UE5 omits the LSLGS tag. The paired lengths and NVN2 control
            # header still delimit code within each platform-specific record.
            lslgs_shader(payload[start:end], "%s#group[%d][%d]" % (label, chunk[2], index), found)
            end = start


def iostore_shaders(path, label, companions, found, key_file=None):
    try:
        with ExitStack() as stack:
            f = stack.enter_context(_source(path))
            if not (len(f) if isinstance(f, _Member) else os.fstat(f.fileno()).st_size):
                raise ValueError("empty Unreal IoStore TOC")
            d = stack.enter_context(_mapped(f))
            toc = iostore_toc(d)
            chunks = iostore_chunks(d, toc)
            if not chunks:
                return
            if len(companions) < toc.partitions or None in companions[:toc.partitions]:
                raise ValueError("Unreal IoStore TOC is missing its UCAS file or a partition")
            aes = stack.enter_context(Aes(read_key(key_file))) if toc.encrypted else None
            if toc.directory_size:
                directory = d[toc.directory_at:toc.directory_at + toc.directory_size]
                if aes:
                    directory = aes.crypt(directory)
                try:
                    validate_iostore_directory(directory, toc.entries)
                except ValueError:
                    if not aes:
                        raise
                    raise ValueError(UE_AES_ERROR + "invalid IoStore directory. Check the key and dump.") from None
                del directory
            files = [stack.enter_context(_source(p, INLINE_WINDOW))
                     for p in companions[:toc.partitions]]

            @functools.lru_cache(maxsize=1)
            def block_data(block):
                return iostore_block(d, toc, files, block, aes)

            def pieces(chunk):
                offset, size, _ = chunk
                end = offset + size
                first, local = divmod(offset, toc.block_size)
                stop = (end + toc.block_size - 1) // toc.block_size
                if stop > toc.block_count:
                    raise ValueError("Unreal IoStore chunk outside its TOC")
                for block in range(first, stop):
                    data = block_data(block)
                    limit = min(toc.block_size, end - block * toc.block_size)
                    if limit > len(data):
                        raise ValueError("Unreal IoStore chunk outside its block")
                    yield data[local:limit]
                    local = 0

            if toc.version >= 7:
                by_id = {d[toc.ids_at + 12 * i:toc.ids_at + 12 * i + 12]: (off, size, i)
                         for off, size, i in chunks}
                for key, chunk in by_id.items():
                    if key[-1] == 8:
                        if chunk[1] > 256 << 20:
                            raise ValueError("oversized Unreal shader library")
                        iostore_library(b"".join(pieces(chunk)), by_id, pieces, label, found)
            else:
                for chunk in chunks:
                    scanner = InlineShaders("%s#export[%d]" % (label, chunk[2]), found)
                    for data in pieces(chunk):
                        scanner.feed(data)
                    scanner.feed(b"", final=True)
    except (ValueError, OSError) as e:
        found.skipped[str(e) if isinstance(e, ValueError) else "cannot read Unreal IoStore container"] += 1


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
        esz, csz = _unpack("<QQ", d, o + 8)
        if not esz:
            return
        yield o + esz - csz, o + esz, _unpack("<I", d, o + 0x2C)[0]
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
            cs = _unpack("<H", d, a)[0]
            a += 10
        else:
            cs = _unpack("<I", d, a)[0]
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


def idrk_shaders(path, label, found, entries=None):
    """KTGL keeps its shaders in G2S containers ('_S2G') and system resources
    ('_DOK') of GLSLC outputs; only those entries are inflated."""
    with _source(path) as f, _mapped(f) as d:
        for a, b, flags in idrk_entries(d) if entries is None else entries:
            if idrk_data(d, a, b, flags, 4) in (b"_S2G", b"_DOK"):
                glslc_shaders(idrk_data(d, a, b, flags), "%s#IDRK@%#x" % (label, a), found)


def idrk_ranges(path, size, workers):
    """Contiguous runs of entries, weighted by their stored lengths."""
    if workers < 2 or size < IDRK_SPLIT_MIN_BYTES:
        return []
    with _source(path) as f, _mapped(f) as d:
        entries = list(idrk_entries(d))
    return [(entries[r.start:r.stop], weight)
            for r, weight in weighted_ranges([b - a for a, b, _ in entries], workers)]


def kt_gz(d):
    """Koei Tecmo's chunked zlib: u32 chunk size (a power of two, at least
    0x10000), u32 chunk count, u32 inflated length, u32 stored length of each
    chunk, the chunks at 0x80 alignment, each a u32 length + one zlib stream,
    or plain when the stored length is the chunk's inflated length. None when
    d is not in this form."""
    if len(d) < 16:
        return None
    cs, n, tot = _unpack("<III", d)
    if cs < 0x10000 or cs & (cs - 1) or not n or n != (tot + cs - 1) // cs or 12 + 4 * n > len(d):
        return None
    sizes = _unpack("<%dI" % n, d, 12)
    o = (12 + 4 * n + 0x7F) & ~0x7F
    out = []
    for i, s in enumerate(sizes):
        if o + s > len(d):
            return None
        if s == min(cs, tot - i * cs):
            out.append(bytes(d[o:o + s]))
        else:
            ln = _unpack("<I", d, o)[0]
            try:
                out.append(zlib.decompress(d[o + 4:o + 4 + ln]))
            except zlib.error:
                return None
        o = (o + s + 0x7F) & ~0x7F
    return b"".join(out)


def linkdata_index(path):
    virtual = isinstance(path, _VirtualPath)
    paths = posixpath if virtual else os.path
    name = paths.basename(path)
    if name == "DATA1.bin":
        idx = "DATA0.bin"
    elif name == "LINKDATA.BIN":
        idx = "LINKDATA.IDX"
    elif name.startswith("LD_") and name.endswith(".BIN"):
        idx = "LI_" + name[3:-4] + ".IDX"
    else:
        return None
    idx = paths.join(paths.dirname(path), idx)
    if virtual:
        return _VirtualPath(idx, *path.source) if idx in _reader(*path.source).index else None
    return idx if os.path.exists(idx) else None


def linkdata_shaders(path, label, found):
    """A LINKDATA archive: its index has 32-byte entries {u64 offset, u64
    inflated length, u64 stored length, u64 compressed}; each entry is read
    like a loose file (Koei Tecmo's chunked zlib when compressed)."""
    with _source(linkdata_index(path)) as f:
        idx = f.read()
    with _source(path) as f, _mapped(f) as d:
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
    each compressed when its flag (bits 0..2 of +0x0c) is set (LZ4 or
    ZBIC, selected by bit 7), and
    checked against the SHA-256 in the header when bits 3..5 say so. A file
    cut short or damaged is a ValueError that says so."""
    with _source(path) as f:
        d = f.read()
    if len(d) < 0x100 or d[:4] != b"NSO0":
        raise ValueError("%s is not an NSO" % path)
    flags = _unpack("<I", d, 0x0C)[0]
    zbic = o2n_zbic.zbic_flags(d)
    heads = [_unpack("<III", d, 0x10 + 0x10 * i) +
             _unpack("<I", d, 0x60 + 4 * i) for i in range(3)]
    need = max(foff + csize for foff, _, _, csize in heads)
    if len(d) < need:
        raise ValueError("%s is cut short: %d of %d bytes. Copy the dump again." %
                         (path, len(d), need))
    if zbic:
        o2n_zbic.nso_layout(d, zbic)
    segs = []
    for i, (name, (foff, moff, size, csize)) in enumerate(zip(("text", "rodata", "data"), heads)):
        raw = d[foff:foff + csize]
        if flags & (1 << i):
            try:
                seg = o2n_zbic.decompress(raw, size) if zbic else lz4_block(raw, size)
            except Exception as e:
                if zbic:
                    raise ValueError("%s: cannot decode ZBIC %s (%s)" % (path, name, e)) from None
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


class ScanJob(NamedTuple):
    path: str
    label: str
    size: int
    file_order: int
    cra_range: int = 0
    cra: tuple | None = None
    entry_ranges: tuple = ()
    batch: bool = False
    range_kind: str = "idrk"
    ue_archives: tuple = ()
    companions: tuple = ()


class ScanTask(NamedTuple):
    jobs: tuple
    part: str
    size: int
    entries: list | range | None = None
    range_index: int = 0

    def large_loose(self):
        job = self.jobs[0]
        return (self.size >= LARGE_LOOSE_BYTES and job.label.startswith("/") and
                job.cra is None and self.entries is None)


def job_order(job):
    # Main first, then descending size. Ties keep module input order,
    # RomFS path order and CRA member range order.
    return (-job.size if job.file_order else float("-inf"), job.file_order, job.cra_range)


def scan_task(task, nros, key_file=None):
    """Write one part, keeping each file or CRA range's own index and skips."""
    found = Found(task.part)
    records = []
    missing_cra = 0
    scan_file = functools.partial(scan_one, key_file=key_file) if key_file else scan_one

    def recorded(job):
        if found.index or found.skipped:
            records.append((job_order(job), job.label, found.index, found.skipped))
            found.index = {}
            found.skipped = collections.Counter()

    try:
        for job in task.jobs:
            if task.entries is not None and job.range_kind == "ue_pak":
                with _source(job.path) as f, _mapped(f) as d:
                    ue_pak_shaders(d, job.label, found, job.ue_archives, task.entries, key_file)
            elif task.entries is not None:
                scan = kpka_shaders if job.range_kind == "kpka" else idrk_shaders
                scan(job.path, job.label, found, task.entries)
            elif job.cra is not None:
                cra_shaders(job.path, job.label.split("[", 1)[0], job.cra, found)
            elif job.range_kind == "iostore":
                iostore_shaders(job.path, job.label, job.companions, found, key_file)
            elif scan_file(job.path, job.label, job.size, found):
                # Small CRA files are classified here. Keep the original
                # ranges and their size order even though one worker scans all.
                ranges = cra_jobs(job.path, job.label, nros, job.file_order)
                if ranges is None:
                    missing_cra += 1
                    warn_cra_no_module(job.label)
                else:
                    for chunk in ranges:
                        cra_shaders(chunk.path, chunk.label.split("[", 1)[0], chunk.cra, found)
                        recorded(chunk)
            recorded(job)
    except Exception as e:
        # Some decoder exceptions cannot be pickled by the worker pool.
        raise RuntimeError("%s: %s" % (job.label, e)) from None
    finally:
        found.close()
    return records, found.programs, missing_cra


def merge_archive_parts(path, ranges):
    """Rebuild the archive's original part, keeping the first copy of each key."""
    found = {}
    if not any(index for _, index in ranges):
        return found
    with open(path, "wb") as part:
        for src, index in ranges:
            if not index:
                continue
            with open(src, "rb") as f:
                if found.keys().isdisjoint(index):
                    base = part.tell()
                    shutil.copyfileobj(f, part)
                    for k, (st, off, nctl, ncode, where) in index.items():
                        found[k] = st, base + off, nctl, ncode, where
                    continue
                for k, (st, off, nctl, ncode, where) in index.items():
                    if k not in found:
                        found[k] = st, part.tell(), nctl, ncode, where
                        f.seek(off)
                        part.write(f.read(nctl + ncode))
    return found


def scan_tasks(jobs, parts, scratch):
    """Schedule individual jobs first, then batches of smaller loose files."""
    singles, batches, batch = [], [], []
    batch_size = 0
    archive_parts = {}
    for i, job in enumerate(jobs):
        if job.batch:
            if batch and (len(batch) == LOOSE_BATCH_MAX_FILES or
                          batch_size + job.size > LOOSE_BATCH_MAX_BYTES):
                batches.append(ScanTask(tuple(batch), batch_part, batch_size))
                batch, batch_size = [], 0
            if not batch:
                batch_part = os.path.join(parts, "%d.bin" % i)
            batch.append(job)
            batch_size += job.size
        elif job.entry_ranges:
            archive_parts[job.file_order] = os.path.join(parts, "%d.bin" % i)
            for j, (entries, size) in enumerate(job.entry_ranges):
                tmp = os.path.join(scratch, "%d-%d.bin" % (i, j))
                singles.append(ScanTask((job,), tmp, size, entries, j))
        else:
            part = os.path.join(parts, "%d.bin" % i)
            singles.append(ScanTask((job,), part, job.size))
    if batch:
        batches.append(ScanTask(tuple(batch), batch_part, batch_size))
    singles[1:] = sorted(singles[1:], key=lambda task: -task.size)
    return singles + batches, archive_parts


def scan_jobs(jobs, parts, scratch, workers, nros, skipped, programs, key_file=None, dictionaries=()):
    """Cap submitted work and merge by source precedence after the scan."""
    tasks, archive_parts = scan_tasks(jobs, parts, scratch)
    remaining = collections.Counter(
        task.jobs[0].file_order for task in tasks
        if task.entries is not None or task.jobs[0].cra is not None)
    total = sum(len(t.jobs) for t in tasks) - sum(n - 1 for n in remaining.values())
    results, range_results = [], collections.defaultdict(dict)
    done = shaders = missing_cra = 0

    def progress(detail=""):
        print("o2n_shextract: %d/%d files, %d shader copies found%s" %
              (done, total, shaders, detail), flush=True)
        return time.monotonic()

    last = progress(" (starting %d tasks)" % len(tasks))
    first = True
    window = max(workers * 4, 8)
    if not tasks:
        return
    main_task = tasks[0]
    queue, large = collections.deque(), collections.deque()
    for task in tasks[1:]:
        (large if task.large_loose() else queue).append(task)
    scan = functools.partial(scan_task, key_file=key_file)
    try:
        pool = cf.ProcessPoolExecutor(workers, initializer=set_zstd_dictionaries,
                                      initargs=(dictionaries,))
    except PermissionError:
        # Restricted Windows sessions may disallow multiprocessing pipes.
        set_zstd_dictionaries(dictionaries)
        pool = cf.ThreadPoolExecutor(workers)
    with pool as ex:
        pending = {ex.submit(scan, main_task, nros): main_task}
        large_pending = 0
        while pending or queue or large:
            while len(pending) < window:
                # Whole-file maps and decompressors can touch hundreds of MiB
                # apiece. Leave room for the rest of the pool to keep scanning.
                if large and large_pending < LARGE_LOOSE_IN_FLIGHT:
                    task = large.popleft()
                    large_pending += 1
                elif queue:
                    task = queue.popleft()
                else:
                    break
                pending[ex.submit(scan, task, nros)] = task
            ready, _ = cf.wait(pending, timeout=2, return_when=cf.FIRST_COMPLETED)
            for future in ready:
                task = pending.pop(future)
                large_pending -= task.large_loose()
                try:
                    records, progs, missing = future.result()
                except RuntimeError as e:
                    ex.shutdown(wait=False, cancel_futures=True)
                    sys.exit("o2n_shextract: %s" % e)
                programs.update(progs)
                missing_cra += missing
                shaders += sum(len(index) for _, _, index, _ in records)
                job = task.jobs[0]
                if job.file_order in remaining:
                    remaining[job.file_order] -= 1
                    done += remaining[job.file_order] == 0
                else:
                    done += len(task.jobs)
                if task.entries is not None:
                    range_results[job.file_order][task.range_index] = task.part, records
                    last = progress(", %s (range %d/%d)" %
                                    (job.label, task.range_index + 1, len(job.entry_ranges)))
                    first = False
                else:
                    results.extend((order, label, task.part, index, sk)
                                   for order, label, index, sk in records)
                if first:
                    last = progress()
                    first = False
            if time.monotonic() - last >= 2:
                last = progress()
    progress(" (scan complete)")

    if missing_cra:
        # Missing CRA tables used to be counted during discovery, before any
        # scan skips. Keep that ordering for equal counts in the summary.
        skipped[CRA_NO_MODULE] += missing_cra
    for job in jobs:
        if not job.entry_ranges:
            continue
        part = archive_parts[job.file_order]
        chunks = range_results[job.file_order]
        pieces, sk = [], collections.Counter()
        for j in range(len(job.entry_ranges)):
            tmp, records = chunks[j]
            if records:
                _, _, index, chunk_skipped = records[0]
                sk.update(chunk_skipped)
                pieces.append((tmp, index))
        index = merge_archive_parts(part, pieces)
        for tmp, _ in chunks.values():
            if os.path.exists(tmp):
                os.unlink(tmp)
        results.append((job_order(job), job.label, part, index, sk))
    results.sort(key=lambda result: result[0])
    for _, label, part, index, sk in results:
        skipped.update(sk)
        yield label, os.path.basename(part), index


# --- Shin'en's SHN! shader files ---------------------------------------------------

def shn_blocks(d):
    """A SHN! file's blocks: 'SHN!', then {u32 offset, stored length, length,
    alignment, flags} of its data, {offset, stored length, length} of its
    pointer table and {offset, stored length, length, alignment, flags} of
    its GPU code. A block stored at its length is as it is, else one LZ4
    block. Raises ValueError when they do not fit the file."""
    if len(d) < 0x38:
        raise ValueError("header cut short")
    w = _unpack("<13I", d, 4)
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
    with _source(path) as f:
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


@functools.lru_cache(maxsize=1)
def cra_entries(nros):
    """The file table from the first NRO that holds one."""
    for n in nros:
        try:
            with open(n, "rb") as f:
                idx = o2n_cra.Index(f.read())
        except o2n_cra.Error:
            continue
        return idx.files()
    return None


def cra_jobs(path, label, nros, file_order, parts=64):
    """A CRA archive's files in ranges of about equal length."""
    es = cra_entries(nros)
    if es is None:
        return None
    step = sum(e[2] for e in es) / parts
    jobs, cur, size = [], [], 0
    for e in es:
        cur.append(e)
        size += e[2]
        if size >= step:
            jobs.append(ScanJob(path, "%s[%d-%d]" % (label, cur[0][0], cur[-1][0]),
                                size, file_order, len(jobs), tuple(cur)))
            cur, size = [], 0
    if cur:
        jobs.append(ScanJob(path, "%s[%d-%d]" % (label, cur[0][0], cur[-1][0]),
                            size, file_order, len(jobs), tuple(cur)))
    return jobs


def warn_cra_no_module(label):
    print("o2n_shextract: %s: a CRA archive, and no module holds its file table: "
          "start the game once on the console, then copy the modules it saved "
          "with scripts/sdftp.py pull-modules <profile>" % label, file=sys.stderr)


def scan_loose(d, label, found, key_file=None):
    if (magic := ue_pak_magic(d)) >= 0:
        try:
            archives = tuple(ue_pak_archives(d, magic, key_file))
        except ValueError as e:
            found.skipped[str(e)] += 1
            if str(e).startswith(UE_AES_ERROR):
                return
        else:
            ue_pak_shaders(d, label, found, archives, key_file=key_file)
            return
    if d[:8] == UNITYFS_MAGIC:
        unity_bundle(d, label, found)
    elif d[:4] == ZSTD_MAGIC:
        z = zstd_decompress(d[:] if isinstance(d, _Member) else d)
        if z is None:
            found.skipped["zstd file (no zstd module)"] += 1
        else:
            if z[:8] == UNITYFS_MAGIC:
                unity_bundle(z, label, found)
            else:
                scan_blob(z, label, found)
                unity_serialized(lambda a, b: z[a:b], len(z), label, found)
    else:
        z = kt_gz(d)
        if z is None:
            scan_blob(d, label, found)
            unity_serialized(lambda a, b: d[a:b], len(d), label, found)
        else:
            scan_blob(z, label, found)


# --- Unity: UnityFS bundles and SerializedFiles ------------------------------------

UNITYFS_MAGIC = b"UnityFS\0"
UNITY_SHADERS = {48: "Shader", 72: "ComputeShader"}  # class IDs
UNITY_VERSIONS = range(17, 23)  # of SerializedFiles read here (Unity 5.5 on)
UNITY_BLOCKS_KEPT = 8  # unpacked blocks of a bundle kept for the next read


def unity_cstr(d, o):
    end = d.find(b"\0", o)
    if end < 0:
        raise ValueError("a name without its end")
    return bytes(d[o:end]).decode("utf-8", "replace"), end + 1


def unity_unpack(raw, size, how):
    """A bundle's packed bytes: 0 as they are, 1 LZMA (5 bytes of properties,
    then the stream with neither header nor end mark), 2 and 3 one LZ4 block."""
    if how == 0:
        out = bytes(raw)
    elif how == 1:
        props, dict_size = struct.unpack_from("<BI", raw, 0)
        out = lzma.decompress(raw[5:], lzma.FORMAT_RAW, filters=[
            {"id": lzma.FILTER_LZMA1, "dict_size": max(dict_size, 4096), "lc": props % 9,
             "lp": props // 9 % 5, "pb": props // 45}])
    elif how in (2, 3):
        out = lz4_block(raw, size)
    else:
        raise ValueError("compression %d" % how)
    if len(out) != size:
        raise ValueError("a block of another length than the bundle says")
    return out


class UnityBundle:
    """A UnityFS bundle (format 6 to 8): its files are pieces of one run of
    data, which is stored in blocks packed one by one. Blocks are unpacked
    when a read needs them: a bundle can hold gigabytes of textures."""

    def __init__(self, d):
        self.d = d
        version = struct.unpack_from(">I", d, 8)[0]
        _, o = unity_cstr(d, 12)  # the player's version
        _, o = unity_cstr(d, o)  # the engine's
        end, packed, size, flags = struct.unpack_from(">QIII", d, o)
        o += 20
        pad = -o % 16
        # Unity 2019.4 pads the header of format 6 too, without a sign of it.
        if version >= 7 or flags & 0x200 or flags & 0x3F and not any(d[o:o + pad]):
            o += pad
        at = end - packed if flags & 0x80 else o  # the table: at the end, or here
        info = unity_unpack(d[at:at + packed], size, flags & 0x3F)
        o = o if flags & 0x80 else o + packed
        if flags & 0x200:
            o += -o % 16
        self.starts, self.blocks, self.kept = [], [], collections.OrderedDict()
        n, = struct.unpack_from(">I", info, 16)  # after a hash
        p = start = 0
        for size, packed, how in struct.iter_unpack(">IIH", info[20:20 + 10 * n]):
            self.starts.append(start)
            self.blocks.append((o + p, size, packed, how & 0x3F))
            start += size
            p += packed
        self.size = start
        self.files, p = [], 20 + 10 * n
        for _ in range(struct.unpack_from(">I", info, p)[0]):
            off, size = struct.unpack_from(">QQ", info, p + 4)
            name, q = unity_cstr(info, p + 24)
            self.files.append((name, off, size))
            p = q - 4

    def block(self, i):
        if i not in self.kept:
            at, size, packed, how = self.blocks[i]
            self.kept[i] = unity_unpack(self.d[at:at + packed], size, how)
            if len(self.kept) > UNITY_BLOCKS_KEPT:
                self.kept.popitem(last=False)
        self.kept.move_to_end(i)
        return self.kept[i]

    def read(self, a, b):
        """The bytes a to b of the unpacked data."""
        if not 0 <= a <= b <= self.size:
            raise ValueError("a file outside the bundle")
        out, i = [], bisect.bisect_right(self.starts, a) - 1
        while a < b:
            piece = self.block(i)[a - self.starts[i]:b - self.starts[i]]
            out.append(piece)
            a += len(piece)
            i += 1
        return b"".join(out)


def unity_shader_objects(read, size):
    """[(class ID, path ID, start, length)] of the Shader and ComputeShader
    objects of the SerializedFile of size bytes behind read(a, b); None when
    it is no SerializedFile read here."""
    if size < 48:
        return None
    head = read(0, 48)
    meta, length, version, data = struct.unpack_from(">4I", head, 0)
    o = 20
    if version not in UNITY_VERSIONS or head[16]:  # big endian: no console of today
        return None
    if version >= 22:
        meta, length, data = struct.unpack_from(">IQQ", head, 20)
        o = 48
    if length != size or not o < data <= size or meta > size:
        return None
    d = read(0, min(o + meta, size))
    _, o = unity_cstr(d, o)  # the engine's version
    trees, n = struct.unpack_from("<?I", d, o + 4)  # after the platform
    o += 9
    classes = []
    for _ in range(n):
        classes.append(struct.unpack_from("<i", d, o)[0])
        o += 7 + (16 if classes[-1] == 114 else 0) + 16  # a script's ID, the type's hash
        if trees:
            nodes, names = struct.unpack_from("<II", d, o)
            o += 8 + nodes * (32 if version >= 19 else 24) + names
            if version >= 21:
                o += 4 + 4 * struct.unpack_from("<I", d, o)[0]
    row = struct.Struct("<qqIi" if version >= 22 else "<qIIi")
    n, = struct.unpack_from("<I", d, o)
    o += 4
    if not any(c in UNITY_SHADERS for c in classes):
        return []
    out = []
    for _ in range(n):
        o += -o % 4
        path_id, start, length, kind = row.unpack_from(d, o)
        o += row.size
        if classes[kind] in UNITY_SHADERS:
            if not data <= data + start <= data + start + length <= size:
                raise ValueError("an object outside the file")
            out.append((classes[kind], path_id, data + start, length))
    return out


def unity_program_table(d):
    """The packed programs of a Shader object: [(platform, start, length,
    unpacked length)] in d, or None. A Shader ends with four lists with a row
    for each platform (the platform's number, then the programs' offsets,
    lengths and unpacked lengths) and the packed bytes with their length; the
    fields before depend on the Unity version, so the lists are looked for by
    their form."""
    def numbers(o, n):
        if n > 0x10000 or o + 4 * n > len(d):
            raise ValueError
        return struct.unpack_from("<%dI" % n, d, o), o + 4 * n

    for m in re.finditer(rb"(?=[\x01-\x08]\0\0\0[\x01-\x3f]\0\0\0)", d):
        if m.start() % 4:
            continue
        try:
            (n,), o = numbers(m.start(), 1)
            platforms, o = numbers(o, n)
            lists = []
            for _ in range(3):
                (rows,), o = numbers(o, 1)
                if rows != n:
                    raise ValueError
                lists.append([])
                for _ in range(n):
                    (count,), o = numbers(o, 1)
                    row, o = numbers(o, count)
                    lists[-1].append(row)
            (length,), o = numbers(o, 1)
        except ValueError:
            continue
        out = [(p, o + a, z, u) for p, *row in zip(platforms, *lists) for a, z, u in zip(*row)]
        if (out and length <= len(d) - o and all(0 < p < 64 for p in platforms) and
                all(len({len(x) for x in row}) == 1 for row in zip(*lists)) and
                all(0 < z <= u <= 64 << 20 and a + z <= o + length for _, a, z, u in out)):
            return out
    return None


def unity_blob(d, label, found):
    """scan_blob, then NVN2 control sections with their code behind them (at
    once, or from the next 0x100) that nothing wraps."""
    before = len(found.index)
    scan_blob(d, label, found)
    if len(found.index) > before:
        return
    for m in re.finditer(re.escape(NVN2_CTL_MAGIC), d):
        o = m.start()
        if o + KEY_CTL > len(d):
            break
        nctl, ncode = (struct.unpack_from("<I", d, o + at)[0] for at in (0x30, 0x44))
        ctl = d[o:o + nctl]
        for at in (o + nctl, (o + nctl + 0xFF) & ~0xFF):
            code = d[at:at + ncode]
            if ncode and nvn2_ok(ctl, code) and nvn2_stage(ctl, code):
                found.add("%s#NVN2@%#x" % (label, o), ctl, code)
                break


def unity_serialized(read, size, label, found):
    """The shaders in the Shader and ComputeShader objects of a SerializedFile."""
    try:
        for kind, path_id, start, length in unity_shader_objects(read, size) or ():
            unity_object(kind, read(start, start + length), "%s#%d" % (label, path_id), found)
    except Exception as e:  # the LZ4 decoders' errors, a cut table
        found.skipped["Unity file not read: %s" % str(e).split(": ", 1)[-1]] += 1


def unity_object(kind, d, label, found):
    programs = unity_program_table(d) if UNITY_SHADERS[kind] == "Shader" else None
    if programs is None:
        unity_blob(d, label, found)
    for i, (platform, at, packed, size) in enumerate(programs or ()):
        raw = d[at:at + packed]
        unity_blob(raw if packed == size else lz4_block(raw, size),
                   "%s#p%d#%d" % (label, platform, i), found)


def unity_bundle(d, label, found):
    """The shaders of a UnityFS bundle."""
    try:
        b = UnityBundle(d)
    except Exception as e:
        found.skipped["Unity bundle not read: %s" % str(e).split(": ", 1)[-1]] += 1
        return
    for name, off, size in b.files:
        if not name.lower().endswith((".ress", ".resource")):  # textures, sounds
            unity_serialized(lambda x, y, o=off: b.read(o + x, o + y), size,
                             "%s/%s" % (label, name), found)


def scan_one(path, label, size, found, key_file=None):
    """Scan a file, or return True if it needs the CRA file table."""
    if label == "main":
        scan_blob(nso_image(path), "main", found)
        return
    if label.startswith("nro:"):
        with _source(path) as f:
            scan_blob(f.read(), label, found)
        return
    with _source(path) as f:
        head = f.read(16)
        if head[:4] == o2n_cra.MAGIC:
            return True
        if head[:8] in (IDRK, PDRK):
            idrk_shaders(path, label, found)
        elif head[:4] == KPKA_MAGIC:
            kpka_shaders(path, label, found)
        elif head[:4] == SHN_MAGIC:
            f.seek(0)
            shn_shaders(f.read(), label, found)
        elif linkdata_index(path):
            linkdata_shaders(path, label, found)
        elif head:
            if size <= LOOSE_READ_BYTES:
                scan_loose(head + f.read(), label, found, key_file)
            else:
                with _mapped(f) as d:
                    scan_loose(d, label, found, key_file)


MODULE_DIR = "modules"  # include/o2n/config.h O2N_MODULE_DIR
DUMP_TOOL_FILES = (".listing",)  # no game files (tools/host/o2n_nup.py ARTIFACTS)


def saved_modules(beside, given):
    """The .nro files of the modules folder next to a folder of the dump
    (its exefs or romfs) that are not given already (the same file by path).
    tools/host/o2n_movies.py reads them too."""
    d = os.path.join(os.path.dirname(os.path.normpath(beside)), MODULE_DIR)
    if not os.path.isdir(d):
        return []
    have = {os.path.realpath(n) for n in given}
    found = [os.path.join(d, n) for n in sorted(os.listdir(d))
             if n.endswith(".nro") and os.path.realpath(os.path.join(d, n)) not in have]
    if found:
        print("o2n_shextract: %d module(s) from %s" % (len(found), d), flush=True)
    return found


class _VirtualPath(str):
    """Keep worker inputs picklable without sending the archive or its keys."""

    def __new__(cls, name, archive, keys, exefs=False):
        path = super().__new__(cls, name)
        path.source = archive, keys
        path.exefs = exefs
        return path

    def __getnewargs__(self):
        return (str(self), *self.source, self.exefs)


@functools.lru_cache(maxsize=1)
def _reader(archive, keys):
    from o2n_nup import StreamingNupReader
    return StreamingNupReader(archive, keys)


class _Member(io.IOBase):
    """Seekable window over one container entry for mmap-based scanners."""

    def __init__(self, path):
        reader = _reader(*path.source)
        self.archive = reader.archive
        self.index = (reader.archive.child(reader.package.exefs, b"main")
                      if path.exefs else reader.index[path])
        self.size = self.archive.files[self.index][1]
        self.raw = not (self.archive.files[self.index][-1] or getattr(self.archive, "ctr_key", None))
        self.pos = self.start = 0
        self.window = b""
        self.stream = None

    def __len__(self):
        return self.size

    def tell(self):
        return self.pos

    def seek(self, offset, whence=0):
        self.pos = (0, self.pos, self.size)[whence] + offset
        if self.pos < 0:
            raise ValueError("negative member offset")
        return self.pos

    def read(self, size=-1):
        end = self.size if size < 0 else self.pos + size
        data = self[self.pos:end]
        self.pos += len(data)
        return data

    def __getitem__(self, key):
        if isinstance(key, int):
            if key < 0:
                key += self.size
            if not 0 <= key < self.size:
                raise IndexError(key)
            return self[key:key + 1][0]
        begin, end, step = key.indices(self.size)
        if step != 1:
            raise ValueError("unsupported slice stride")
        pieces = []
        while begin < end:
            after = self.start + len(self.window)
            if not self.start <= begin < after:
                if self.stream is None or begin != after:
                    self.stream = self.archive.blocks(self.index, begin)
                self.start = begin
                self.window = next(self.stream)
                after = begin + len(self.window)
            pieces.append(self.window[begin - self.start:end - self.start])
            begin = after
        if end == self.size and self.stream is not None and self.start + len(self.window) == end:
            next(self.stream, None)  # finish the full-stream SHA-256 check
        return b"".join(pieces)

    def find(self, needle, start=0, end=None):
        end = min(self.size, end if end is not None else self.size)
        if self.raw:
            base = self.archive.files[self.index][3]
            pos = self.archive.mm.find(needle, base + start, base + end)
            return pos - base if pos >= 0 else -1
        tail = b""
        while start < end:
            stop = min(start + (1 << 20), end)
            data = tail + self[start:stop]
            i = data.find(needle)
            if i >= 0:
                return start - len(tail) + i
            tail = data[1 - len(needle):] if len(needle) > 1 else b""
            start = stop
        return -1

    def rfind(self, needle, start, end):
        pos = self[start:end].rfind(needle)
        return pos + start if pos >= 0 else -1


def _source(path, buffering=-1):
    return _Member(path) if isinstance(path, _VirtualPath) else open(path, "rb", buffering=buffering)


def _mapped(f):
    if isinstance(f, _Member):
        return nullcontext(f)
    return mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)


def _unpack(fmt, data, offset=0):
    if isinstance(data, _Member):
        return struct.unpack(fmt, data[offset:offset + struct.calcsize(fmt)])
    return struct.unpack_from(fmt, data, offset)


def romfs_files(root, report_progress=False):
    """Collect paths, original relative labels and sizes from directory entries."""
    files = []
    dirs = [(root, "")]
    last = time.monotonic()
    while dirs:
        path, prefix = dirs.pop()
        try:
            entries = os.scandir(path)
        except OSError:
            continue  # As with os.walk, ignore directories that cannot be read.
        with entries:
            for entry in entries:
                rel = prefix + entry.name
                if entry.is_dir():
                    if not entry.is_symlink():
                        dirs.append((entry.path, rel + os.sep))
                else:
                    files.append((entry.path, "/" + rel, entry.stat().st_size))
                    if report_progress and len(files) % 4096 == 0 and time.monotonic() - last >= 2:
                        print("o2n_shextract: listing RomFS, %d files found" % len(files), flush=True)
                        last = time.monotonic()
    files.sort()
    return files


def _linkdata_path_key(path):
    if isinstance(path, _VirtualPath):
        return path.source, str(path)
    # Windows scandir and path joins can spell the same path with different separators.
    return path.replace("\\", "/") if os.name == "nt" else path


def romfs_jobs(files, nros, workers, skipped, key_file=None):
    links = {path: idx for path, _, _ in files if (idx := linkdata_index(path))}
    indexes = {_linkdata_path_key(idx) for idx in links.values()}
    ucas = {os.path.normcase(path[:-5]): (path, size) for path, _, size in files
            if path.lower().endswith(".ucas")}
    for order, (path, label, size) in enumerate(files, len(nros) + 1):
        if indexes and _linkdata_path_key(path) in indexes:
            continue  # LINKDATA reads its own index.
        if path.lower().endswith(".ucas"):
            continue  # Read through the associated TOC.
        if path.lower().endswith(".utoc"):
            stem = os.path.normcase(path[:-5])
            companions = []
            pair = ucas.get(stem)
            while pair is not None:
                companions.append(pair[0])
                size += pair[1]
                pair = ucas.get(stem + "_s%d" % len(companions))
            yield ScanJob(path, label, size, order, range_kind="iostore", companions=tuple(companions))
            continue
        head = b""
        if size >= min(CRA_SPLIT_MIN_BYTES, IDRK_SPLIT_MIN_BYTES, KPKA_SPLIT_MIN_BYTES):
            if isinstance(path, _VirtualPath):
                head = _reader(*path.source).read(path, 0, 8)
            else:
                with open(path, "rb") as f:
                    head = f.read(8)
        if head[:4] == o2n_cra.MAGIC:
            chunks = cra_jobs(path, label, nros, order)
            if chunks is None:
                skipped[CRA_NO_MODULE] += 1
                warn_cra_no_module(label)
            else:
                yield from chunks
            continue
        idrk = size >= IDRK_SPLIT_MIN_BYTES and head in (IDRK, PDRK)
        kpka = size >= KPKA_SPLIT_MIN_BYTES and head[:4] == KPKA_MAGIC
        kind, archives = "idrk", ()
        if idrk:
            ranges = idrk_ranges(path, size, workers)
        elif kpka:
            ranges = kpka_ranges(path, size, workers)
            kind = "kpka"
        elif os.fspath(path).lower().endswith(".pak") and head[:4] != KPKA_MAGIC and head not in (IDRK, PDRK):
            ranges, archives = ue_pak_ranges(path, size, workers, key_file)
            kind = "ue_pak"
        else:
            ranges = ()
        batch = size < LOOSE_BATCH_FILE_BYTES and path not in links and not (idrk or kpka or ranges)
        yield ScanJob(path, label, size, order, entry_ranges=ranges, batch=batch,
                      range_kind=kind, ue_archives=archives)


def read_capture(path, key):
    """Validate the runtime key and both lengths before accepting private data."""
    with open(path, "rb") as f:
        data = f.read((256 << 10) + 4097)
    if not nvn2_ctl(data):
        raise ValueError("invalid NVN2 header")
    size = struct.unpack_from("<I", data, 0x30)[0]
    ctl, code = data[:size], data[size:]
    if not 0x58 <= size <= 4096 or not 0 < len(code) <= 256 << 10 or not nvn2_ok(ctl, code):
        raise ValueError("invalid capture lengths")
    stage = nvn2_stage(ctl, code)
    if stage not in TAKEN or (stage == "cs" and size < 0xbc):
        raise ValueError("unsupported stage or short compute header")
    if key not in (shader_key(ctl, code), legacy_key(ctl, code)):
        raise ValueError("shader key mismatch")
    return ctl, code


def import_captures(folder, out):
    names = sorted(name for name in os.listdir(folder)
                   if re.fullmatch(r"shader-[0-9a-f]{16}\.nvn2", name))
    if not names:
        raise ValueError("no runtime shader captures")
    # Never clear an existing extraction, even if a capture is truncated.
    os.makedirs(out, exist_ok=False)
    os.mkdir(os.path.join(out, "parts"))
    found = Found(os.path.join(out, "parts", "0.bin"))
    try:
        for name in names:
            try:
                found.add(name, *read_capture(os.path.join(folder, name), name[7:23]))
            except ValueError as exc:
                raise ValueError("%s: %s" % (name, exc)) from exc
    finally:
        found.close()
    with open(os.path.join(out, "shaders.tsv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("key\tstage\tpart\toffset\tcontrol\tcode\tsource\n")
        for key, (stage, off, ctl, code, name) in found.index.items():
            f.write(f"{key}\t{stage}\t0.bin\t{off}\t{ctl}\t{code}\t{name}\n")
    with open(os.path.join(out, "programs.tsv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\t".join(STAGES[:5]) + "\n")
    print("runtime captures: %d" % len(found.index))


def main():
    args = sys.argv[1:]
    if len(args) == 3 and args[0] == "--captures":
        try:
            return import_captures(*args[1:])
        except (ValueError, OSError) as exc:
            sys.exit("o2n_shextract: %s" % exc)
    jobs_n = os.cpu_count() or 4
    nros, extra = [], {}
    archive = keys_path = key_file = local_ini = None
    while len(args) >= 2 and args[0] in ("-j", "--nup", "--keys", "--nro", "--ue-local-ini", "--ue-aes-key-file", "--romfs"):
        if args[0] == "-j":
            try:
                jobs_n = int(args[1])
            except ValueError:
                jobs_n = 0
            if jobs_n < 1:
                sys.exit("o2n_shextract: -j must be a positive integer")
        elif args[0] == "--nup":
            archive = args[1]
        elif args[0] == "--keys":
            keys_path = args[1]
        elif args[0] == "--nro":
            nros.append(args[1])
        elif args[0] == "--ue-local-ini":
            local_ini = args[1]
        elif args[0] == "--romfs":
            label, eq, d = args[1].partition("=")
            if not eq or not re.fullmatch(r"[A-Za-z0-9_-]+", label) or label in extra:
                sys.exit("o2n_shextract: --romfs takes <label>=<dir>, each label once")
            if not os.path.isdir(d):
                sys.exit("o2n_shextract: no folder %s" % d)
            extra[label] = d
        else:
            key_file = args[1]
        args = args[2:]
    if local_ini and not key_file:
        try:
            key_file = key_file_from_ini(local_ini)
        except ValueError as e:
            sys.exit("o2n_shextract: %s" % e)
    if not archive and len(args) in (2, 3) and args[-2].lower().endswith((".nup", ".nca")):
        archive = args.pop(-2)
    if archive and len(args) not in (1, 2):
        sys.exit(__doc__)
    if archive:
        args = [args[0] if len(args) == 2 else "", archive, args[-1]]
    if len(args) == 1 and local_ini and (exefs := os.environ.get("O2N_JOB_EXEFS")):
        args = [exefs, os.path.join(os.path.dirname(os.path.normpath(exefs)), "romfs"), args[0]]
    if len(args) != 3:
        sys.exit(__doc__)
    if os.name == "nt":
        jobs_n = min(jobs_n, 61)
    exefs, romfs, out = args
    main_nso = os.path.join(exefs, "main")
    if archive:
        from o2n_nup import Error as ContainerError
        try:
            reader = _reader(archive, keys_path)
        except (OSError, ContainerError, ValueError) as exc:
            sys.exit(f"o2n_shextract: {exc}")
        if not exefs:
            from o2n_nup import NO_DIR
            index = reader.archive.child(reader.package.exefs, b"main") if reader.package.exefs != NO_DIR else None
            if index is not None:
                main_nso = _VirtualPath("main", archive, keys_path, exefs=True)
    if (exefs or not archive) and not os.path.isfile(main_nso):
        sys.exit("o2n_shextract: no main in the ExeFS directory")
    nros = tuple(nros + (saved_modules(exefs, nros) if exefs else []))
    cra_entries.cache_clear()
    print("o2n_shextract: listing RomFS files", flush=True)
    start = time.monotonic()
    if archive:
        files = sorted((_VirtualPath(name, archive, keys_path), "/" + name, size)
                       for name, size in reader.iter_files())
    else:
        files = romfs_files(romfs, report_progress=True)
    files = [(path, name, size) for path, name, size in files
             if os.path.basename(path) not in DUMP_TOOL_FILES]
    for label, d in sorted(extra.items()):
        files.extend((path, label + ":" + name.replace(os.sep, "/"), size)
                     for path, name, size in romfs_files(d)
                     if os.path.basename(path) not in DUMP_TOOL_FILES)
    print("o2n_shextract: listed %d RomFS files in %.2f s" %
          (len(files), time.monotonic() - start), flush=True)
    try:
        dictionaries = load_zstd_dictionaries(romfs, *(d for _, d in sorted(extra.items())), files=files)
    except (RuntimeError, ValueError) as e:
        sys.exit("o2n_shextract: %s" % e)
    jobs = [ScanJob(main_nso, "main", 0, 0)] if exefs or isinstance(main_nso, _VirtualPath) else []
    jobs.extend(ScanJob(n, "nro:" + os.path.basename(n), os.path.getsize(n), order)
                for order, n in enumerate(nros, 1))
    skipped = collections.Counter()
    jobs.extend(romfs_jobs(files, nros, jobs_n, skipped, key_file))
    del files
    jobs.sort(key=job_order)
    parts = os.path.join(out, "parts")
    os.makedirs(parts, exist_ok=True)
    for old in os.listdir(parts):
        os.unlink(os.path.join(parts, old))
    keys = {}
    ue_global = set()
    ue_material = set()
    per_src = collections.Counter()
    conflicts = []
    programs = set()
    # Keep the first copy in the original job order.
    # Range parts use i-j.bin; merged parts use i.bin. Both live in the
    # extraction's work directory so interruption has a single cleanup path.
    for label, part, index in scan_jobs(
            jobs, parts, parts, jobs_n, nros, skipped, programs, key_file, dictionaries):
        for k, (st, off, nctl, ncode, where) in index.items():
            if label.lower().endswith(".utoc"):
                ue_material.add(k)
            elif label.lower().endswith(".pak") and "globalshadercache" in where.lower():
                ue_global.add(k)
            if k in keys:
                if keys[k][1] != st:
                    conflicts.append("%s: stage %s at %s, %s at %s" % (
                        k, keys[k][1], keys[k][6], st, where))
                continue
            keys[k] = (k, st, part, off, nctl, ncode, where)
            per_src[label.split("[", 1)[0]] += 1
    programs = preserve_singletons(keys, parts, programs)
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
    if ue_global or ue_material:
        lines.append("Unreal unique keys by source: global shader cache %d, IoStore %d" %
                     (len(ue_global), len(ue_material)))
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
