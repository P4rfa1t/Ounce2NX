"""Create a standalone UE v11 config patch. Never replace the source or an existing output."""

import argparse
from collections import defaultdict
from contextlib import nullcontext
import hashlib
import mmap
from pathlib import Path
import re
from struct import pack
import sys
from typing import NamedTuple
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "shaders"))
import o2n_shextract as ue  # noqa: E402


class Format(NamedTuple):
    mount: str
    seed: int
    guid: bytes
    encrypted: bool
    methods: bytes


class Entry(NamedTuple):
    raw: bytes
    method: int
    encrypted: bool


LIMITS = {
    "r.streaming.poolsize": (1, 16384),
    "r.streaming.maxtempmemoryallowed": (1, 1024),
    "r.rendertargetpoolmin": (0, 4096),
    "r.shadow.maxnumpointshadowcacheupdatesperframe": (1, 64),
    "r.shadow.maxnumspotshadowcacheupdatesperframe": (1, 64),
    "r.shadow.csm.maxcascades": (1, 10),
    "r.shadow.maxcsmresolution": (128, 8192),
    "r.shadow.maxresolution": (128, 8192),
    "r.shadow.wholesceneshadowcachemb": (1, 1024),
    "r.streaming.mipbias": (0, 4),
    "r.streaming.boost": (1, 2),
    "r.streaming.usepertexturebias": (0, 1),
    "r.streaming.limitpoolsizetovram": (0, 1),
    "r.streaming.usefixedpoolsize": (0, 1),
    "r.streaming.useallmips": (0, 1),
    "r.streaming.fullyloadusedtextures": (0, 1),
    "r.dynamicres.operationmode": (0, 2),
    "r.dynamicres.frametimebudget": (1, 100),
    "r.dynamicres.minscreenpercentage": (1, 100),
    "r.dynamicres.maxscreenpercentage": (1, 100),
    "r.capsuleshadowsfullresolution": (0, 1),
    "r.translucencylightingvolumedim": (16, 64),
    "sg.antialiasingquality": (0, 3),
    "r.postprocessaaquality": (0, 6),
    "r.maxanisotropy": (1, 16),
    "r.ssr.quality": (0, 4),
    "r.ambientocclusionlevels": (0, 3),
    "r.bloomquality": (0, 5),
    "r.depthoffieldquality": (0, 4),
    "r.sss.scale": (0, 1),
    "r.sss.quality": (0, 1),
}


def validate(name, value):
    if name in ("r.shadow.texelsperpixelpointlight", "r.shadow.texelsperpixelspotlight"):
        if re.fullmatch(r"[01](?:[.][0-9]{1,3})?|2(?:[.]0{1,3})?", value) and float(value) > 0:
            return
    elif name == "r.streaming.boost" and "." in value:
        if re.fullmatch(r"1[.][0-9]{1,3}|2[.]0{1,3}", value):
            return
    elif name == "r.staticmeshloddistancescale":
        if re.fullmatch(r"[012](?:[.][0-9]{1,3})?", value) and 0.5 <= float(value) <= 2:
            return
    elif name == "r.shadow.distancescale":
        if re.fullmatch(r"(?:0(?:[.][0-9]{1,3})?|1(?:[.]0{1,3})?)", value):
            return
    elif name == "r.setres":
        if re.fullmatch(r"[1-9][0-9]{2,3}x[1-9][0-9]{2,3}", value):
            return
    elif name in LIMITS and re.fullmatch(r"[0-9]{1,5}", value):
        lo, hi = LIMITS[name]
        if lo <= int(value) <= hi:
            return
    raise ValueError("unsupported CVar or value: " + name)


def edit(raw, section, changes):
    """Use reversible decoding for legacy single-byte data and keep original line endings."""
    codec = "utf-16" if raw.startswith(b"\xff\xfe") else "utf-8-sig" if raw.startswith(
        b"\xef\xbb\xbf") else "utf-8"
    if raw.startswith(b"\xfe\xff") or not section or any(c in section for c in "\r\n[]"):
        raise ValueError("unsupported INI section or encoding")
    text = raw.decode(codec, "surrogateescape")
    newline = "\r\n" if "\r\n" in text else "\n"
    profile = section.lower().endswith(" deviceprofile")
    prefix = "+CVars=" if profile else ""
    pattern = re.compile(r"^(\s*)(?:\+?CVars\s*=\s*)?([\w.]+)\s*=", re.I)
    wanted = {}
    for key, value in changes.items():
        name = key.lower()
        validate(name, value)
        if name in wanted:
            raise ValueError("duplicate CVar: " + name)
        wanted[name] = prefix + key + "=" + value
    low = wanted.get("r.dynamicres.minscreenpercentage")
    high = wanted.get("r.dynamicres.maxscreenpercentage")
    if low and high and int(low.rsplit("=", 1)[1]) > int(high.rsplit("=", 1)[1]):
        raise ValueError("dynamic resolution minimum exceeds maximum")
    result = []
    seen = set()
    active = False
    insert = None
    for line in text.splitlines(keepends=True):
        header = re.match(r"^\s*\[([^\]]+)\]", line)
        if header:
            active = header[1].strip().lower() == section.lower()
        match = pattern.match(line) if active else None
        if match and match[2].lower() in wanted:
            name = match[2].lower()
            if name in seen:
                continue
            seen.add(name)
            tail = re.search(r"([ \t]*;.*)?(\r?\n)?\Z", line)
            line = match[1] + wanted[name] + tail[0]
        result.append(line)
        if active:
            insert = len(result)
    if insert is None:
        raise ValueError("missing section: " + section)
    missing = [line + newline for key, line in wanted.items() if key not in seen]
    if missing and not result[insert - 1].endswith("\n"):
        result[insert - 1] += newline
    result[insert:insert] = missing
    return "".join(result).encode(codec, "surrogateescape")


def path_hash(path, seed):
    value = 14695981039346656037 + seed
    for byte in path.lower().encode("utf-16le"):
        value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
    return value


def string(value):
    data = value.encode("ascii") + b"\0"
    return pack("<i", len(data)) + data


def directory_table(dirs):
    data = bytearray(pack("<I", len(dirs)))
    for directory, entries in dirs.items():
        data += string(directory) + pack("<I", len(entries))
        for name, offset in entries.items():
            data += string(name) + pack("<i", offset)
    return data


def read_member(data, encoded, loc, name, limit, fmt, key):
    rec = ue.UeReader(encoded, loc, len(encoded))
    flags, = rec.unpack("<I")
    if flags & 63 == 63:
        rec.skip(4)
    method = (flags >> 23) & 63
    encrypted = bool(flags & (1 << 22))
    offset, = rec.unpack("<I" if flags & (1 << 31) else "<Q")
    size, = rec.unpack("<I" if flags & (1 << 30) else "<Q")
    if not 0 < size <= 65536:
        raise ValueError("only small config members up to 64 KiB are supported")
    methods = [fmt.methods[i:i + 32].rstrip(b"\0").lower() for i in range(0, 160, 32)]
    if method and (method > len(methods) or methods[method - 1] != b"zlib"):
        raise ValueError("only zlib and stored entries are supported")
    header = ue.UeReader(data, offset, limit)
    _, stored, raw, compression, blocks, bits, block_size = ue.ue_pak_header(header)
    if (raw, compression, bits) != (size, method, int(encrypted)) or stored > 131072:
        raise ValueError("member header disagrees with index")
    if method:
        indexed, = rec.unpack("<I" if flags & (1 << 29) else "<Q")
        if indexed != stored or len(blocks) != 1 or (flags >> 6) & 65535 != 1:
            raise ValueError("expected a single matching compression block")
        length = blocks[0][1] - blocks[0][0]
        if (blocks[0][0] != 73 or not 0 < length <= stored or
                (encrypted and rec.unpack("<I")[0] != length) or
                stored != (ue.aes_aligned(length) if encrypted else length)):
            raise ValueError("invalid compressed length")
    else:
        length = raw
        if stored != raw:
            raise ValueError("invalid stored length")
    start = header.pos
    if start + (ue.aes_aligned(stored) if encrypted else stored) > limit:
        raise ValueError("entry overlaps index")
    if hashlib.sha1(data[start:start + stored]).digest() != data[offset + 28:offset + 48]:
        raise ValueError("member SHA-1 mismatch")
    member = ue.UePakMember(name, "zlib" if method else "", encrypted, size, block_size,
                            ((start, length),))
    payload = b"".join(ue.ue_pak_blocks(data, member, key))
    if len(payload) != size:
        raise ValueError("invalid decoded length")
    return Entry(payload, method, encrypted)


def read_pak(path, names, key=None):
    with path.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        magic = ue.ue_pak_magic(data)
        if magic < 17 or len(data) - magic != 204 or data[magic + 4:magic + 8] != pack("<I", 11):
            raise ValueError("expected UE PAK v11 with five compression slots")
        encrypted = bool(data[magic - 1])
        footer = ue.UeReader(data, magic + 8, len(data))
        primary = footer.unpack("<QQ20s")
        index = ue.ue_index(data, primary, magic - 17, "primary", encrypted, key)
        reader = ue.UeReader(index, 0, len(index))
        mount = reader.fstring()
        count, seed, has_hash = reader.unpack("<IQI")
        fmt = Format(mount, seed, data[magic - 17:magic - 1], encrypted, data[magic + 44:])
        if not has_hash:
            raise ValueError("missing path hash index")
        paths = reader.unpack("<QQ20s")
        if not reader.unpack("<I")[0]:
            raise ValueError("missing full directory")
        dirs = reader.unpack("<QQ20s")
        size, = reader.unpack("<I")
        start = reader.skip(size)
        encoded = index[start:start + size]
        hashed = ue.ue_index(data, paths, magic - 17, "path hash", encrypted, key)
        directory = ue.ue_index(data, dirs, magic - 17, "directory", encrypted, key)
        table = ue.UeReader(hashed, 0, len(hashed))
        hashes = dict(table.unpack("<Qi") for _ in range(table.unpack("<I")[0]))
        table = ue.UeReader(directory, 0, len(directory))
        files = {}
        for _ in range(table.unpack("<I")[0]):
            folder = table.fstring()
            for _ in range(table.unpack("<I")[0]):
                name = folder.lstrip("/") + table.fstring()
                loc, = table.unpack("<i")
                if name in files:
                    raise ValueError("duplicate member")
                files[name] = loc
        if len(files) != count or len(hashes) != count:
            raise ValueError("inconsistent directory count")
        entries = {}
        for name in files if names is None else names:
            loc = files.get(name, -1)
            if loc < 0 or hashes.get(path_hash(name, seed)) != loc:
                raise ValueError("missing or inconsistent path hash: " + name)
            entries[name] = read_member(data, encoded, loc, name, min(primary[0], paths[0], dirs[0]),
                                        fmt, key)
        return fmt, entries


def build(fmt, entries, key=None):
    """Single-block entries with both full and pruned directory indexes."""
    use_aes = fmt.encrypted or any(e.encrypted for e in entries.values())
    with ue.Aes(ue.read_key(key)) if use_aes else nullcontext() as aes:
        def padded(data):
            return bytes(data) + bytes(-len(data) % 16)

        def seal(data):
            return aes.crypt(padded(data), decrypt=False)

        body = bytearray()
        encoded = bytearray()
        dirs = defaultdict(dict)
        hashes = {}
        for name, entry in sorted(entries.items()):
            if (not name.isascii() or not name.lower().endswith(".ini") or
                    any(part in ("", ".", "..") for part in name.split("/")) or
                    any(c in name for c in "\\:\0")):
                raise ValueError("invalid config path")
            raw, method, encrypted = entry
            if not 0 < len(raw) <= 65536:
                raise ValueError("config must fit one 64 KiB block")
            folder, _, leaf = name.rpartition("/")
            dirs[(folder + "/") if folder else "/"][leaf] = len(encoded)
            while "/" in folder:
                folder = folder.rsplit("/", 1)[0]
                dirs.setdefault(folder + "/", {})
            digest = path_hash(name, fmt.seed)
            if digest in hashes:
                raise ValueError("duplicate path hash")
            hashes[digest] = len(encoded)
            payload = zlib.compress(raw) if method else raw
            stored = seal(payload) if encrypted else payload
            size = len(stored) if method else len(raw)
            # Low six bits zero encode a single block the size of the raw member.
            flags = 0xe0000000 | (method << 23) | (int(encrypted) << 22) | (64 if method else 0)
            encoded += pack("<III", flags, len(body), len(raw))
            body += pack("<QQQI20s", 0, size, len(raw), method, hashlib.sha1(stored[:size]).digest())
            if method:
                encoded += pack("<I", size)
                if encrypted:
                    encoded += pack("<I", len(payload))
                body += pack("<IQQ", 1, 73, 73 + len(payload))
            body += pack("<BI", encrypted, len(raw) if method else 0) + stored
            body += bytes(-len(body) % 16)

        def index(data):
            return padded(data) if fmt.encrypted else bytes(data)

        def bounds(offset, data):
            return pack("<QQ20s", offset, len(data), hashlib.sha1(data).digest())

        directory = index(directory_table(dirs))
        paths = index(pack("<I", len(hashes)) +
                      b"".join(pack("<Qi", h, loc) for h, loc in hashes.items()) +
                      directory_table(dirs))
        prefix = string(fmt.mount) + pack("<IQI", len(entries), fmt.seed, 1)
        suffix = pack("<I", len(encoded)) + encoded + pack("<I", 0)
        start = len(body) + len(index(prefix + bytes(76) + suffix))
        primary = index(prefix + bounds(start, paths) + pack("<I", 1) +
                        bounds(start + len(paths), directory) + suffix)
        footer = (fmt.guid + bytes([fmt.encrypted]) + ue.UE_PAK_MAGIC + pack("<I", 11) +
                  bounds(len(body), primary) + fmt.methods)
        for block in (primary, paths, directory):
            body += seal(block) if fmt.encrypted else block
        return bytes(body + footer)


def patch(source, output, changes, key=None):
    if not output.name.endswith("_P.pak") or not changes:
        raise ValueError("provide changes and a new *_P.pak output")
    fmt, entries = read_pak(source, changes, key)
    for path, sections in changes.items():
        entry = entries[path]
        for section, values in sections.items():
            entry = entry._replace(raw=edit(entry.raw, section, values))
        entries[path] = entry
    blob = build(fmt, entries, key)
    with output.open("xb") as stream:
        try:
            stream.write(blob)
            stream.flush()
            if read_pak(output, None, key) != (fmt, entries):
                raise ValueError("patch verification failed")
        except BaseException:
            stream.close()
            output.unlink()
            raise
    print(f"Verified {len(entries)} entries, v11 mount {fmt.mount}, "
          f"index encryption {fmt.encrypted}, {len(blob)} bytes, SHA-256 {hashlib.sha256(blob).hexdigest()}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--ue-aes-key-file", type=Path)
    parser.add_argument("--set", action="append", nargs=3, required=True,
                        metavar=("MEMBER", "SECTION", "CVAR=VALUE"))
    args = parser.parse_args()
    changes = {}
    for path, section, assignment in args.set:
        name, _, value = assignment.partition("=")
        values = changes.setdefault(path, {}).setdefault(section, {})
        if name in values:
            parser.error("duplicate CVar")
        values[name] = value
    try:
        patch(args.source, args.output, changes, args.ue_aes_key_file)
    except (ValueError, OSError, zlib.error) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
