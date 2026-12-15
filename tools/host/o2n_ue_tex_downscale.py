"""UE4.27 Zen Texture2D census and offline replacement containers.

Counts exact Texture2D script-class exports, not subclasses. Bytes are mip
payload bytes after IoStore inflation, including BC blocks and any padding.
No assumption about GPU tiling can be made from a matching byte count.

Use census or plan on the Paks directory containing global.utoc. Trim writes
whole replacement pairs for changed containers only, never a higher-priority
patch alongside the originals. Keep replacements separate until tested.
Savings use repeated longest-side halvings and tight format blocks for
single mips. They exclude container compression, headers and runtime caches.
"""

import argparse
import fnmatch
import hashlib
import io
import re
import struct
import sys
import zlib
from collections import Counter
from contextlib import ExitStack, contextmanager
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "shaders"))
import o2n_shextract as ue  # noqa: E402

INLINE = 0x48
EXTERNAL = 0x10501
NONE = 0xffffffff
BLOCK = {"PF_BC4": 8, "PF_DXT1": 8, "PF_DXT5": 16, "PF_DXT3": 16,
         "PF_BC5": 16, "PF_BC6H": 16, "PF_BC7": 16}
PIXEL = {"PF_G8": 1, "PF_B8G8R8A8": 4, "PF_FloatRGBA": 8}
PROTECTED = ("Font", "Bustup", "Portrait", "LUT", "UI")


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def category(path):
    name = path.lower().replace("\\", "/")
    for token in PROTECTED + ("LightMap", "Character", "Field", "Effect"):
        if token == "UI":
            if re.search(r"(^|[/_.-])(ui|hud|widget|slate|cutin|finish2d)", name):
                return token
        elif token.lower() in name:
            return token
    return "Other"


def excluded(path, patterns=()):
    return category(path) in PROTECTED or any(
        fnmatch.fnmatchcase(path.lower(), pat.lower()) for pat in patterns)


def linear_size(fmt, w, h):
    if fmt in BLOCK:
        return ((w + 3) // 4) * ((h + 3) // 4) * BLOCK[fmt]
    check(fmt in PIXEL, "unknown pixel format " + fmt)
    return w * h * PIXEL[fmt]


@dataclass(frozen=True)
class Mip:
    at: int
    flags: int
    size: int
    offset: int
    w: int
    h: int


@dataclass(frozen=True)
class Texture:
    at: int
    fmt: str
    first: int
    mips: tuple

    @property
    def size(self):
        return sum(m.size for m in self.mips)

    def savings(self, cap):
        for i, m in enumerate(self.mips):
            if max(m.w, m.h) <= cap:
                return sum(x.size for x in self.mips[:i])
        w, h = self.mips[0].w, self.mips[0].h
        while max(w, h) > cap:
            w, h = max(w // 2, 1), max(h // 2, 1)
        return self.size - linear_size(self.fmt, w, h)


def parse_texture(read, start, length):
    """Read a cooked export through a range reader, skipping inline pixels."""
    end = start + length
    head = read(start, min(length, 4096))
    match = re.search(rb"PF_\w+\x00", head)
    check(match and match.start() >= 24, "missing cooked format")
    at = start + match.start() - 16
    w, h, slices, n = struct.unpack_from("<4I", head, match.start() - 16)
    check(w and h and slices == 1 and n == len(match[0]), "unsupported platform data")
    fmt = match[0][:-1].decode("ascii")
    pos = at + 16 + n
    first, count = struct.unpack("<2I", read(pos, 8))
    check(0 < count <= 32, "invalid mip count")
    pos += 8
    mips = []
    check(first <= 31, "invalid first mip")
    for _ in range(count):
        cooked, flags, size, stored, offset = struct.unpack("<4Iq", read(pos, 24))
        check(cooked == 1 and flags in (INLINE, EXTERNAL) and size == stored and size,
              f"unsupported bulk metadata {flags:x} {size} {stored}")
        tail = pos + 24 + (size if flags == INLINE else 0)
        check(tail + 12 <= end, "truncated mip")
        x, y, depth = struct.unpack("<3I", read(tail, 12))
        check(depth == 1 and x and y, "invalid mip dimensions")
        if not mips:
            check((x, y) == (max(1, w >> first), max(1, h >> first)),
                  "inconsistent first mip dimensions")
        else:
            check(x <= mips[-1].w and y <= mips[-1].h, "increasing mip size")
        mips.append(Mip(pos, flags, size, offset, x, y))
        pos = tail + 12
    check(pos + 12 == end and read(pos, 4) == bytes(4), "unsupported texture suffix")
    return Texture(at, fmt, first, tuple(mips))


def directory(data, entries):
    ue.validate_iostore_directory(data, entries)
    r = ue.UeReader(data, 0, len(data))
    mount = r.fstring()
    dirs = [r.unpack("<4I") for _ in range(r.unpack("<I")[0])]
    files = [r.unpack("<3I") for _ in range(r.unpack("<I")[0])]
    strings = [r.fstring() for _ in range(r.unpack("<I")[0])]
    paths, seen, visited = {}, set(), set()
    stack = [(0, mount)]
    while stack:
        i, parent = stack.pop()
        check(i not in seen, "cyclic directory")
        seen.add(i)
        name, child, sibling, j = dirs[i]
        base = parent if name == NONE else parent + strings[name] + "/"
        if sibling != NONE:
            stack.append((sibling, parent))
        if child != NONE:
            stack.append((child, base))
        while j != NONE:
            check(j not in visited, "cyclic file list")
            visited.add(j)
            name, j, chunk = files[j]
            paths[chunk] = base + strings[name]
    return paths


@contextmanager
def container(path, key):
    with ExitStack() as stack:
        data = path.read_bytes()
        toc = ue.iostore_toc(data)
        check(toc.version == 3, "requires UE4.27 IoStore v3")
        aes = stack.enter_context(ue.Aes(ue.read_key(key))) if toc.encrypted else None
        files = [stack.enter_context(path.with_name(
            path.stem + (f"_s{i}" if i else "") + ".ucas").open("rb"))
                 for i in range(toc.partitions)]
        yield Store(data, toc, files, aes)


class Store:
    def __init__(self, data, toc, files, aes):
        self.data, self.toc, self.files, self.aes = data, toc, files, aes
        self.block = lru_cache(4)(lambda i: ue.iostore_block(data, toc, files, i, aes))
        self.ids = [data[i:i+12] for i in range(toc.ids_at, toc.offsets_at, 12)]
        self.index = {v: i for i, v in enumerate(self.ids)}
        self.spans = [(int.from_bytes(data[i:i+5], "big"), int.from_bytes(data[i+5:i+10], "big"))
                      for i in range(toc.offsets_at, toc.blocks_at, 10)]
        self.meta = toc.directory_at + toc.directory_size
        self.paths = {}
        if toc.directory_size:
            raw = data[toc.directory_at:self.meta]
            self.paths = directory(aes.crypt(raw) if aes else raw, toc.entries)

    def read(self, i, pos=0, size=None):
        base, length = self.spans[i]
        if size is None:
            size = length - pos
        check(0 <= pos <= pos + size <= length, "chunk range outside TOC")
        result = bytearray()
        while size:
            block, off = divmod(base + pos, self.toc.block_size)
            check(block < self.toc.block_count, "invalid block")
            part = self.block(block)[off:off+size]
            check(part, "short block")
            result.extend(part)
            size -= len(part)
            pos += len(part)
        return bytes(result)

    def kind(self, kind):
        matches = [i for i, cid in enumerate(self.ids) if cid[-1] == kind]
        check(len(matches) == 1, f"expected one chunk of type {kind}")
        return matches[0]


def texture_class(store):
    names = store.read(store.kind(8))
    strings = []
    pos = 0
    while pos < len(names):
        header = struct.unpack_from(">H", names, pos)[0]
        pos += 2
        wide = header >> 15
        end = pos + ((header & 32767) << wide)
        strings.append(names[pos:end].decode("utf-16le" if wide else "utf8"))
        pos = end
    objects = store.read(store.kind(7))
    check(len(objects) == 4 + struct.unpack_from("<I", objects)[0] * 32, "invalid script table")
    ids = [cid for name, _, cid, _, _ in struct.iter_unpack("<IIQQQ", objects[4:])
           if strings[name & 0x3fffffff] == "Texture2D"]
    check(len(ids) == 1, "ambiguous Texture2D class")
    return struct.pack("<Q", ids[0])


def textures(store, cls):
    for _, length, i in ue.iostore_chunks(store.data, store.toc):
        def read(at, size):
            return store.read(i, at, size)

        x, y, graph, graph_size = struct.unpack("<4I", read(44, 16))
        check(64 <= x <= y <= graph <= length and (y-x) % 72 == 0, "invalid export map")
        exports = read(x, y-x)
        if cls not in exports:
            continue
        entries = list(struct.iter_unpack("<II", read(y, graph-y)))
        headers = len(entries) - 2 * (len(exports) // 72)
        check(headers > 0, "invalid bundle layout")
        pos = graph + graph_size
        serialized = set()
        for idx, command in entries[headers:]:
            check(idx < len(exports)//72 and command in (0, 1), "invalid bundle command")
            if command == 1:
                check(idx not in serialized, "duplicate serialize command")
                serialized.add(idx)
                h = idx * 72
                size = struct.unpack_from("<Q", exports, h+8)[0]
                if exports[h+32:h+40] == cls:
                    check(i in store.paths, "unindexed texture")
                    try:
                        tex = parse_texture(read, pos, size)
                    except ValueError as exc:
                        raise ValueError(f"chunk {i} {store.paths[i]}: {exc}") from exc
                    yield i, x+h, pos, len(exports) == 72, tex
                pos += size
        check(pos == length and len(serialized)*72 == len(exports), "invalid serialized exports")


def dimension(m):
    if m.w != m.h:
        return "non-square"
    return "<=256" if m.w <= 256 else str(m.w)


class Census:
    def __init__(self):
        self.rows = {}

    def add(self, path, tex, protected, cap):
        m = tex.mips[0]
        group = "single" if len(tex.mips) == 1 else "multi"
        dims = dimension(m)
        keys = ["total", "dimension/" + dims, "format/" + tex.fmt, "mips/" + group,
                "path/" + category(path), "policy/" + ("protected" if protected else "eligible")]
        values = [1, tex.size, tex.savings(1024), tex.savings(512), tex.savings(cap)]
        for key in keys:
            row = self.rows.setdefault(key, [0] * 7)
            for j, v in enumerate(values):
                row[j] += v
            if group == "single":
                row[5] += 1
                row[6] += tex.size

    def report(self, cap):
        print(f"group count bytes saved1024 saved512 selected({cap}) single singleBytes multi multiBytes MiB")
        for key, row in sorted(self.rows.items()):
            print(key, *row, row[0]-row[5], row[1]-row[6], f"{row[1]/1048576:.2f}")


def bulk_index(store, i):
    return store.index.get(store.ids[i][:11] + b"\x03")


def action(store, i, solo, tex, args):
    m = tex.mips[0]
    if max(m.w, m.h) <= args.max_size:
        return "within cap"
    if excluded(store.paths[i], args.exclude):
        return "protected"
    if not solo:
        return "shared export bundle"
    if len(tex.mips) == 1:
        if tex.fmt == "PF_BC7":
            return "BC7 encoding unavailable (requires a BC7 encoder such as ispc_texcomp)"
        if tex.fmt not in ("PF_DXT1", "PF_DXT5") or m.flags != INLINE:
            return "unsupported single " + tex.fmt
        if not args.linear_dxt:
            return "requires confirmed --linear-dxt"
        w, height = m.w, m.h
        while max(w, height) > args.max_size:
            w, height = max(1, w//2), max(1, height//2)
        if m.w % 4 or m.h % 4 or w % 4 or height % 4:
            return "unaligned DXT"
        return "encode"
    kept = [x for x in tex.mips if max(x.w, x.h) <= args.max_size]
    if not kept:
        return "no matching mip"
    if m.flags == EXTERNAL and kept[0].flags != EXTERNAL:
        return "would empty bulk chunk"
    return "strip"


def scan(args):
    paths = sorted(args.paks_dir.glob("pakchunk*-Sage.utoc"))
    check(paths, "no Sage IoStore containers")
    with container(args.paks_dir / "global.utoc", args.ue_aes_key_file) as global_store:
        cls = texture_class(global_store)
    census = Census()
    totals = Counter()
    saved = Counter()
    seen = set()
    for path in paths:
        with container(path, args.ue_aes_key_file) as store:
            changes = {}
            count = 0
            for i, h, pos, solo, tex in textures(store, cls):
                identity = store.ids[i], h
                check(identity not in seen, "duplicate package across containers")
                seen.add(identity)
                name = store.paths[i]
                count += 1
                decision = action(store, i, solo, tex, args)
                totals[decision] += 1
                saved[decision] += tex.savings(args.max_size)
                census.add(name, tex, excluded(name, args.exclude), args.max_size)
                if decision in ("strip", "encode"):
                    changes[i] = h, pos, tex
            print(path.name, count, flush=True)
            if changes and args.command == "plan":
                validate_writer(store)
                changed = sum(1 for _ in replacements(store, changes, args.max_size))
                print("validated in memory", changed, "replacement chunks", flush=True)
            if changes and args.command == "trim":
                write_pair(store, changes, args.max_size, args.out / path.name, args.ue_aes_key_file)
    census.report(args.max_size)
    print("issue/action, count, theoretical payload bytes saved at selected cap")
    for name, amount in totals.most_common():
        print(name, amount, saved[name])


def downsample(fmt, raw, w, h, cap):
    """Only for explicitly confirmed linear DDS blocks."""
    from PIL import Image

    codec = fmt.removeprefix("PF_")
    mode = "RGB" if codec == "DXT1" else "RGBA"

    def dds(image):
        out = io.BytesIO()
        image.save(out, format="DDS", pixel_format=codec)
        return out.getvalue()

    header = bytearray(dds(Image.new(mode, (4, 4)))[:128])
    check(len(raw) == linear_size(fmt, w, h), "padded DXT data")
    struct.pack_into("<3I", header, 12, h, w, len(raw))
    image = Image.open(io.BytesIO(header + raw))
    if codec == "DXT1" and "A" in image.getbands():
        check(image.getchannel("A").getextrema() == (255, 255), "DXT1 alpha would be lost")
    while max(w, h) > cap:
        w, h = max(1, w // 2), max(1, h // 2)
    check(w % 4 == h % 4 == 0, "unaligned DXT result")
    encoded = dds(image.convert(mode).resize((w, h), Image.Resampling.LANCZOS))
    decoded = Image.open(io.BytesIO(encoded))
    decoded.load()
    check(decoded.size == (w, h) and len(encoded) == 128 + linear_size(fmt, w, h),
          "invalid DXT encoder output")
    return w, h, encoded[128:]


def rewrite(data, bulk, h, pos, tex, cap):
    """Rewrite a single-export package. Keep cooked and Zen address spaces distinct."""
    original, length = struct.unpack_from("<QQ", data, h)
    delta = original - pos
    check(pos + length == len(data), "not an isolated export")
    check(struct.unpack_from("<q", data, tex.at-8)[0] == len(data)+delta-8,
          "unknown platform skip offset")
    cut = next((i for i, m in enumerate(tex.mips) if max(m.w, m.h) <= cap), None)
    encoded = None
    if cut is None:
        check(len(tex.mips) == 1 and tex.fmt in ("PF_DXT1", "PF_DXT5"), "no usable mip")
        m = tex.mips[0]
        check(m.flags == INLINE, "external single mip")
        w, height, encoded = downsample(tex.fmt, data[m.at+24:m.at+24+m.size], m.w, m.h, cap)
        cut = 0
    else:
        w, height = tex.mips[cut].w, tex.mips[cut].h
    kept = tex.mips[cut:]
    result = bytearray(data[:tex.mips[0].at])
    # Cooked SizeX/Y precede FirstMip stripping. The first serialized mip
    # carries the actual reduced size. Preserve this relation on re-read.
    if encoded:
        check(tex.first == 0, "already stripped DXT")
        struct.pack_into("<II", result, tex.at, w, height)
    struct.pack_into("<II", result, len(result)-8, tex.first+cut, len(kept))
    external = bytearray()
    cursor = 0
    for idx, m in enumerate(tex.mips):
        if m.flags == EXTERNAL:
            check(m.offset == cursor and cursor+m.size <= len(bulk), "non-contiguous bulk")
            cursor += m.size
        else:
            check(m.offset == m.at+24+delta, "invalid inline offset")
        if idx < cut:
            continue
        offset = len(external) if m.flags == EXTERNAL else len(result)+24+delta
        size = len(encoded) if encoded else m.size
        result.extend(struct.pack("<4Iq", 1, m.flags, size, size, offset))
        if m.flags == EXTERNAL:
            external.extend(bulk[m.offset:m.offset+m.size])
        else:
            result.extend(encoded or data[m.at+24:m.at+24+m.size])
        result.extend(struct.pack("<3I", w if encoded else m.w, height if encoded else m.h, 1))
    check(cursor == len(bulk), "unowned bulk bytes")
    result.extend(data[-12:])
    struct.pack_into("<Q", result, h+8, len(result)-pos)
    struct.pack_into("<q", result, tex.at-8, len(result)+delta-8)
    new = parse_texture(lambda a, n: result[a:a+n], pos, len(result)-pos)
    check(new.first == tex.first+cut and len(new.mips) == len(kept) and new.fmt == tex.fmt,
          "mip round trip failed")
    for before, after in zip(kept, new.mips):
        if before.flags == EXTERNAL:
            check(external[after.offset:after.offset+after.size] ==
                  bulk[before.offset:before.offset+before.size], "bulk mip changed")
        else:
            check(result[after.at+24:after.at+24+after.size] ==
                  (encoded or data[before.at+24:before.at+24+before.size]), "inline mip changed")
    return bytes(result), bytes(external)


def header_entries(store):
    """UE4.27 FIoContainerHeader with empty local name map."""
    i = store.kind(10)
    data = bytearray(store.read(i))
    total, names, hashes = struct.unpack_from("<III", data, 8)
    check(names == 0 and hashes == 8, "unsupported container name map")
    count = struct.unpack_from("<I", data, 28)[0]
    start = 32 + 8 * count
    size = struct.unpack_from("<I", data, start)[0]
    check(count == total and count*32 <= size <= len(data)-start-4, "invalid package store")
    offsets = {bytes(data[32+j*8:40+j*8]): start+4+j*32 for j in range(count)}
    check(len(offsets) == count, "duplicate package ID")
    return i, data, offsets


def replacements(store, changes, cap):
    header, data, offsets = header_entries(store)
    for i, (h, pos, tex) in changes.items():
        at = offsets[store.ids[i][:8]]
        check(struct.unpack_from("<QII", data, at) == (store.spans[i][1], 1, 1),
              "package size or bundle count mismatch")
        bulk = bulk_index(store, i) if any(m.flags == EXTERNAL for m in tex.mips) else None
        check(bulk is not None or all(m.flags == INLINE for m in tex.mips), "missing bulk chunk")
        payload = store.read(bulk) if bulk is not None else b""
        asset, trimmed = rewrite(store.read(i), payload, h, pos, tex, cap)
        struct.pack_into("<Q", data, at, len(asset))
        yield i, asset
        if bulk is not None:
            check(trimmed, "empty external chunk")
            yield bulk, trimmed
    yield header, bytes(data)


def validate_writer(store):
    toc, src = store.toc, store.data
    check(toc.partitions == 1 and not src[80] & 4, "requires unsigned single partition")
    check(len(src) == store.meta + 33*toc.entries, "unexpected TOC metadata layout")
    check(len(store.index) == toc.entries, "duplicate chunk IDs")
    check(all(base % toc.block_size == 0 for base, _ in store.spans), "shared compression block")


def build(store, changes, cap, output):
    """Keep all chunk IDs and directory indices. Stream unchanged compressed blocks verbatim."""
    validate_writer(store)
    toc, src = store.toc, store.data
    head = bytearray(src[:toc.blocks_at])
    tail = bytearray(src[toc.blocks_at + 12*toc.block_count:])
    blocks = bytearray()
    digests = {}
    bs = toc.block_size

    def span(i, length):
        off = len(blocks)//12 * bs
        at = toc.offsets_at + i*10
        head[at:at+10] = off.to_bytes(5, "big") + length.to_bytes(5, "big")

    for i, raw in replacements(store, changes, cap):
        check(i not in digests, "shared replacement chunk")
        span(i, len(raw))
        meta = len(tail) - 33*(toc.entries-i)
        digests[i] = hashlib.sha256(raw).digest()
        tail[meta:meta+32] = hashlib.sha1(raw).digest() + bytes(12)
        tail[meta+32] &= ~1
        for pos in range(0, len(raw), bs):
            part = raw[pos:pos+bs]
            compressed = zlib.compress(part, 1) if "zlib" in toc.methods else part
            method = 0
            if len(compressed) < len(part):
                method = toc.methods.index("zlib")
                tail[meta+32] |= 1
            else:
                compressed = part
            blocks.extend(output.tell().to_bytes(5, "little") + len(compressed).to_bytes(3, "little")
                          + len(part).to_bytes(3, "little") + bytes([method]))
            padded = compressed.ljust(ue.aes_aligned(len(compressed)), b"\0")
            output.write(store.aes.crypt(padded, decrypt=False) if store.aes else padded)
    for i, (base, length) in sorted(enumerate(store.spans), key=lambda item: item[1]):
        if i in digests:
            continue
        span(i, length)
        for j in range(base//bs, (base+length+bs-1)//bs):
            at = toc.blocks_at + j*12
            physical = int.from_bytes(src[at:at+5], "little")
            size = ue.aes_aligned(int.from_bytes(src[at+5:at+8], "little"))
            store.files[0].seek(physical)
            raw = store.files[0].read(size)
            check(len(raw) == size, "short UCAS copy")
            blocks.extend(output.tell().to_bytes(5, "little") + src[at+5:at+12])
            output.write(raw)
    check(output.tell() <= toc.partition_size, "partition overflow")
    struct.pack_into("<I", head, 28, len(blocks)//12)
    return bytes(head + blocks + tail), digests


def verify(original, result, changes, digests):
    check(result.paths == original.paths and result.ids == original.ids, "directory changed")
    _, data, offsets = header_entries(result)
    for i, digest in digests.items():
        raw = result.read(i)
        check(hashlib.sha256(raw).digest() == digest, "readback mismatch")
        at = result.meta + i*33
        check(result.data[at:at+20] == hashlib.sha1(raw).digest(), "chunk hash mismatch")
        if i in changes:
            h, pos, _ = changes[i]
            check(struct.unpack_from("<Q", data, offsets[result.ids[i][:8]])[0] == len(raw)
                  and struct.unpack_from("<Q", raw, h+8)[0] == len(raw)-pos, "bad export size")
            parse_texture(lambda a, n: raw[a:a+n], pos, len(raw)-pos)


def write_pair(store, changes, cap, path, key):
    with path.with_suffix(".ucas").open("xb") as output:
        toc, digests = build(store, changes, cap, output)
    with path.open("xb") as output:
        output.write(toc)
    with container(path, key) as result:
        verify(store, result, changes, digests)
    print("verified", path.name, len(changes), "textures")


def arguments(argv=None):
    cli = argparse.ArgumentParser(description=__doc__)
    commands = cli.add_subparsers(dest="command", required=True)
    for name in ("census", "plan", "trim"):
        sub = commands.add_parser(name)
        sub.add_argument("paks_dir", type=Path)
        sub.add_argument("--ue-aes-key-file", type=Path)
        sub.add_argument("--max-size", type=int, choices=(256, 512, 1024, 2048), default=1024)
        sub.add_argument("--exclude", action="append", default=[], help="additional path glob")
        sub.add_argument("--linear-dxt", action="store_true",
                         help="confirm linear DXT1/5 blocks and enable Pillow DDS encoding")
        if name == "trim":
            sub.add_argument("--out", type=Path, required=True,
                             help="new directory outside Paks for full replacement pairs")
    args = cli.parse_args(argv)
    if args.command == "trim":
        if args.out.resolve().is_relative_to(args.paks_dir.resolve()) or args.out.exists():
            cli.error("choose an unused output directory outside Paks")
    return args


def main(argv=None):
    args = arguments(argv)
    try:
        if args.command == "trim":
            args.out.mkdir()
        scan(args)
    except (ValueError, OSError, ImportError, KeyError, IndexError, struct.error) as exc:
        sys.exit(f"failed: {exc}. Discard any incomplete output.")


if __name__ == "__main__":
    main()
