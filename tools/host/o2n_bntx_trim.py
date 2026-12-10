"""Trim standalone Switch BNTX mip chains into a sparse RomFS override tree."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import os
from pathlib import Path
import shutil
import stat
import struct
import sys
import uuid

try:
    from compression import zstd
except ImportError:
    zstd = None

try:
    if zstd is None:
        import zstandard
    else:
        zstandard = None
except ImportError:
    zstandard = None


BNTX_HEADER = struct.Struct("<8sIHBBIHHII")
CONTAINER = struct.Struct("<4sI6Q")
BLOCK = struct.Struct("<4sIQ")
BRTI_LAYOUT = struct.Struct("<BBHHH9I")
RLT_HEADER = struct.Struct("<4sIII")
RLT_SECTION = struct.Struct("<QIIII")
RLT_ENTRY = struct.Struct("<IHBB")
U64 = struct.Struct("<Q")

# The high byte of the BRTI format selects a storage format. The low byte
# selects the channel interpretation and does not change block geometry.
PIXEL_BYTES = {
    0x01: 1, 0x02: 1, 0x03: 2, 0x04: 2, 0x05: 2, 0x06: 2, 0x07: 2,
    0x08: 2, 0x09: 2, 0x0A: 2, 0x0B: 4, 0x0C: 4, 0x0E: 4, 0x0F: 4,
    0x12: 4, 0x14: 4, 0x3B: 2,
}
ASTC_BLOCKS = (
    (4, 4), (5, 4), (5, 5), (6, 5), (6, 6), (8, 5), (8, 6), (8, 8),
    (10, 5), (10, 6), (10, 8), (10, 10), (12, 10), (12, 12),
)


def _require(condition, message):
    if not condition:
        raise ValueError(message)


def _align(value, boundary):
    return (value + boundary - 1) & -boundary


def _div_up(value, divisor):
    return (value + divisor - 1) // divisor


def _power_of_two(value):
    return value > 0 and value & (value - 1) == 0


def _u64(data, offset):
    return U64.unpack_from(data, offset)[0]


def _block_geometry(fmt):
    code = fmt >> 8
    if code in PIXEL_BYTES:
        return 1, 1, PIXEL_BYTES[code]
    if 0x1A <= code <= 0x20:
        return 4, 4, 8 if code in (0x1A, 0x1D) else 16
    if 0x2D <= code <= 0x3A:
        width, height = ASTC_BLOCKS[code - 0x2D]
        return width, height, 16
    return None


def _block_height(rows):
    """Log2 of the next power-of-two GOB count, capped at 16 GOBs."""
    return min(4, (_div_up(rows, 8) - 1).bit_length())


def _mip_layout(width, height, count, geometry, block_height):
    # A GOB is 64 bytes across and eight rows high. Each pass compares both
    # the effective GOB height and the byte count, which can agree independently.
    block_w, block_h, block_bytes = geometry
    layout = []
    for level in range(count):
        columns = _div_up(max(1, width >> level), block_w)
        rows = _div_up(max(1, height >> level), block_h)
        bh = min(block_height, _block_height(rows))
        layout.append((bh, _align(columns * block_bytes, 64) * _align(rows, 8 << bh)))
    return layout


@dataclass(frozen=True)
class Texture:
    offset: int
    flags: int
    dim: int
    tile: int
    swizzle: int
    samples: int
    format: int
    width: int
    height: int
    depth: int
    array_length: int
    layout: int
    image_dim: int
    image_size: int
    alignment: int
    mip_table: int
    mips: tuple

    @property
    def block_height(self):
        return self.layout & 7

    @property
    def end(self):
        return self.mips[0] + self.image_size


@dataclass(frozen=True)
class Archive:
    target: bytes
    alignment: int
    brtd: int
    reloc: int
    textures: tuple
    metadata_relocs: int
    data_pointers: tuple


def _texture(data, offset, limit, strings, strings_end):
    if offset % 8 or not strings_end <= offset <= limit - 0xA0:
        raise ValueError(f"invalid BRTI offset {offset:#x}")
    magic, next_block, block_size = BLOCK.unpack_from(data, offset)
    end = offset + block_size
    _require(magic == b"BRTI" and offset + 0xA0 <= end <= limit
             and next_block in (0, block_size), f"invalid BRTI block at {offset:#x}")
    (flags, dim, tile, swizzle, count, samples, fmt, _access, width, height, depth,
     array_length, layout, _layout2) = BRTI_LAYOUT.unpack_from(data, offset + 0x10)
    size, alignment, _channels, image_dim = struct.unpack_from("<4I", data, offset + 0x50)
    name, parent, table = struct.unpack_from("<3Q", data, offset + 0x60)
    _require(strings + 0x18 <= name < strings_end - 2 and parent == 0x20,
             f"invalid BRTI name or parent at {offset:#x}")
    _require(_power_of_two(alignment) and width and height and depth and array_length
             and samples and size and 1 <= count <= max(width, height, depth).bit_length(),
             f"invalid BRTI dimensions, alignment or size at {offset:#x}")
    _require(table % 8 == 0 and offset + 0xA0 <= table <= end - 8 * count,
             f"invalid mip table at {offset:#x}")
    mips = struct.unpack_from(f"<{count}Q", data, table)
    _require(mips[0] >= limit + 16 and mips[0] % alignment == 0
             and all(a < b for a, b in zip(mips, mips[1:]))
             and mips[-1] < mips[0] + size,
             f"invalid mip offsets at {offset:#x}")
    if tile == 0:
        _require(all((mip - mips[0]) % 512 == 0 for mip in mips),
                 f"unaligned block-linear mip at {offset:#x}")
    return (Texture(offset, flags, dim, tile, swizzle, samples, fmt, width, height, depth,
                    array_length, layout, image_dim, size, alignment, table, mips), end)


def _relocations(data, reloc, brtd, required_meta, required_data):
    magic, position, section_count, reserved = RLT_HEADER.unpack_from(data, reloc)
    _require(magic == b"_RLT" and position == reloc and section_count == 2 and reserved == 0,
             "invalid _RLT header")
    entries_start = reloc + RLT_HEADER.size + section_count * RLT_SECTION.size
    _require(entries_start <= len(data), "truncated _RLT sections")
    seen = set()
    index = 0
    data_pointers = []
    for section, required in enumerate((required_meta, required_data)):
        base, start, size, first, count = RLT_SECTION.unpack_from(
            data, reloc + RLT_HEADER.size + section * RLT_SECTION.size)
        end = start + size
        valid_range = (start == 0 and 0 < end <= brtd if section == 0
                       else start == brtd and end == reloc)
        _require(base == 0 and valid_range and first == index
                 and entries_start + (first + count) * RLT_ENTRY.size <= len(data),
                 f"invalid _RLT section {section}")
        if section == 0:
            metadata_end = end
            metadata_count = count
        section_locations = set()
        for entry in range(first, first + count):
            position, repeat, pointers, padding = RLT_ENTRY.unpack_from(
                data, entries_start + entry * RLT_ENTRY.size)
            stride = 8 * (pointers + padding)
            last = position + (repeat - 1) * stride + 8 * pointers
            _require(repeat and pointers and position % 8 == 0
                     and 0x28 <= position < last <= metadata_end, f"invalid _RLT entry {entry}")
            for row in range(position, position + repeat * stride, stride):
                for slot in range(row, row + 8 * pointers, 8):
                    pointer = _u64(data, slot)
                    _require(slot not in seen and (start <= pointer < end or pointer == 0),
                             f"invalid _RLT pointer at {slot:#x}")
                    seen.add(slot)
                    section_locations.add(slot)
                    if section == 1:
                        data_pointers.append(slot)
        _require(required <= section_locations, f"missing _RLT pointers in section {section}")
        index = first + count
    table_end = entries_start + index * RLT_ENTRY.size
    _require(not any(data[table_end:]), "unexpected data after _RLT entries")
    return metadata_count, tuple(data_pointers)


def parse_bntx(data):
    """Validate and return the metadata of a little-endian 64-bit BNTX."""
    _require(len(data) >= 0x58, "truncated BNTX header")
    magic, _version, bom, shift, address_bits, name, _flags, strings, reloc, size = (
        BNTX_HEADER.unpack_from(data))
    _require(magic == b"BNTX\0\0\0\0" and bom == 0xFEFF and address_bits == 64
             and 3 <= shift <= 16 and size == len(data), "invalid BNTX header or file size")
    alignment = 1 << shift
    target, count, table, brtd, dictionary, _pool, _current_pool, _base_pool = (
        CONTAINER.unpack_from(data, BNTX_HEADER.size))
    _require(target in (b"NX  ", b"Ounc"), "unsupported BNTX target")
    _require(0x58 <= table <= brtd - count * 8 and table % 8 == 0
             and 0x58 <= strings <= brtd - BLOCK.size
             and (brtd + 16) % alignment == 0 and reloc % alignment == 0
             and brtd + BLOCK.size <= reloc <= size - RLT_HEADER.size,
             "invalid BNTX section offsets or alignment")
    sig, next_block, strings_size = BLOCK.unpack_from(data, strings)
    strings_end = strings + strings_size
    _require(sig == b"_STR" and strings + 0x18 <= name - 2 < strings_end - 2
             and strings_end <= brtd and next_block in (0, strings_size)
             and strings + 0x18 <= dictionary <= strings_end - 4
             and data[dictionary:dictionary + 4] == b"_DIC", "invalid BNTX strings or dictionary")
    _require(BLOCK.unpack_from(data, brtd) == (b"BRTD", 0, reloc - brtd),
             "invalid BRTD block")
    textures = []
    blocks = []
    required_meta = {0x28, 0x38}
    required_data = {0x30}
    for slot in range(table, table + 8 * count, 8):
        offset = _u64(data, slot)
        tex, block_end = _texture(data, offset, brtd, strings, strings_end)
        textures.append(tex)
        blocks.append((offset, block_end))
        required_meta.update((slot, offset + 0x60, offset + 0x68, offset + 0x70))
        required_data.update(range(tex.mip_table, tex.mip_table + 8 * len(tex.mips), 8))
    end = strings_end
    for start, block_end in sorted(blocks):
        _require(start >= end, "overlapping BRTI blocks")
        end = block_end
    end = brtd + 16
    for tex in sorted(textures, key=lambda item: item.mips[0]):
        _require(end <= tex.mips[0] and tex.end <= reloc, "overlapping or out-of-range BRTD images")
        end = tex.end
    meta_count, pointers = _relocations(data, reloc, brtd, required_meta, required_data)
    return Archive(target, alignment, brtd, reloc, tuple(textures), meta_count, pointers)


def _cut(tex, max_size):
    if not (tex.dim == 2 and tex.image_dim == 1 and tex.depth == tex.array_length == 1
            and tex.samples == 1 and tex.tile == 0 and tex.swizzle == 0 and tex.flags in (1, 9)
            and tex.layout == tex.block_height and _power_of_two(tex.width)
            and _power_of_two(tex.height)):
        return 0, tex.block_height
    count = len(tex.mips)
    longest = max(tex.width, tex.height)
    cut = max(0, longest.bit_length() - max_size.bit_length())
    # The threshold need not be a power of two.
    if longest >> cut > max_size:
        cut += 1
    geometry = _block_geometry(tex.format)
    if not 0 < cut < count or geometry is None:
        return 0, tex.block_height
    original = _mip_layout(tex.width, tex.height, count, geometry, tex.block_height)
    lengths = [b - a for a, b in zip(tex.mips, (*tex.mips[1:], tex.end))]
    if lengths != [size for _, size in original]:
        return 0, tex.block_height
    width, height = max(1, tex.width >> cut), max(1, tex.height >> cut)
    bh = _block_height(_div_up(height, geometry[1]))
    if _mip_layout(width, height, count - cut, geometry, bh) != original[cut:]:
        return 0, tex.block_height
    return cut, bh


def _write_relocations(output, original, archive, retired):
    # Fixed metadata stays at its original offsets. Copy its entries verbatim.
    # Rebuild only the data section's entries, omitting retired mip slots.
    reloc = len(output)
    count = archive.metadata_relocs
    section0 = archive.reloc + RLT_HEADER.size
    entries = section0 + 2 * RLT_SECTION.size
    data_entries = bytearray()
    slots = sorted(slot for slot in archive.data_pointers if slot not in retired)
    pos = 0
    while pos < len(slots):
        first = slots[pos]
        length = 1
        while pos + length < len(slots) and length < 255 and slots[pos + length] == first + 8 * length:
            length += 1
        data_entries.extend(RLT_ENTRY.pack(first, 1, length, 0))
        pos += length
    output.extend(RLT_HEADER.pack(b"_RLT", reloc, 2, 0))
    output.extend(original[section0:section0 + RLT_SECTION.size])
    output.extend(RLT_SECTION.pack(0, archive.brtd, reloc - archive.brtd, count,
                                   len(data_entries) // RLT_ENTRY.size))
    output.extend(original[entries:entries + count * RLT_ENTRY.size])
    output.extend(data_entries)
    struct.pack_into("<Q", output, archive.brtd + 8, reloc - archive.brtd)
    struct.pack_into("<II", output, 0x18, reloc, len(output))


def trim_bntx(data, max_size, *, verify=False):
    """Return (rebuilt BNTX or None, number of textures trimmed)."""
    _require(max_size > 0, "maximum texture size must be positive")
    archive = parse_bntx(data)
    cuts = [_cut(tex, max_size) for tex in archive.textures]
    trimmed = sum(cut > 0 for cut, _ in cuts)
    if not trimmed:
        return None, 0

    original = memoryview(data)
    output = bytearray(original[:archive.brtd + 16])
    retired = set()
    mip_slots = {0x30}
    retained = []
    # Preserve the original image order, independent of dictionary or BRTI order.
    for tex, (cut, bh) in sorted(zip(archive.textures, cuts), key=lambda item: item[0].mips[0]):
        source = tex.mips[cut]
        start = _align(len(output), tex.alignment)
        output.extend(bytes(start - len(output)))
        output.extend(original[source:tex.end])
        mips = tuple(start + offset - source for offset in tex.mips[cut:])
        struct.pack_into(f"<{len(tex.mips)}Q", output, tex.mip_table, *mips, *([0] * cut))
        mip_slots.update(range(tex.mip_table, tex.mip_table + 8 * len(tex.mips), 8))
        retired.update(range(tex.mip_table + 8 * len(mips), tex.mip_table + 8 * len(tex.mips), 8))
        if cut:
            struct.pack_into("<H", output, tex.offset + 0x16, len(mips))
            struct.pack_into("<2I", output, tex.offset + 0x24,
                             max(1, tex.width >> cut), max(1, tex.height >> cut))
            struct.pack_into("<I", output, tex.offset + 0x34, bh)
            struct.pack_into("<I", output, tex.offset + 0x50, tex.end - source)
        retained.append((start, source, tex.end))
    _require(all(slot in mip_slots or _u64(data, slot) == 0 for slot in archive.data_pointers),
             "unsupported additional BRTD relocation pointer")
    output.extend(bytes(-len(output) % archive.alignment))
    _write_relocations(output, original, archive, retired)
    if len(output) >= len(data):
        return None, 0
    parse_bntx(output)
    if verify:
        rebuilt = memoryview(output)
        for start, source, end in retained:
            _require(rebuilt[start:start + end - source] == original[source:end],
                     "retained image data differs from the source")
    return output, trimmed


def _decompress(data):
    if zstd is not None:
        try:
            return zstd.decompress(data)
        except zstd.ZstdError as error:
            raise ValueError(f"invalid Zstd frame: {error}") from error
    if zstandard is not None:
        try:
            with zstandard.ZstdDecompressor().stream_reader(data, read_across_frames=True) as reader:
                return reader.read()
        except zstandard.ZstdError as error:
            raise ValueError(f"invalid Zstd frame: {error}") from error
    raise ValueError(".bntx.zst requires Python 3.14+ or the zstandard package")


def _compress(data):
    if zstd is not None:
        try:
            encoded = zstd.compress(data)
            size = zstd.get_frame_info(encoded).decompressed_size
        except zstd.ZstdError as error:
            raise ValueError(f"cannot compress Zstd frame: {error}") from error
    elif zstandard is not None:
        try:
            encoded = zstandard.ZstdCompressor(write_content_size=True).compress(data)
            size = zstandard.frame_content_size(encoded)
        except zstandard.ZstdError as error:
            raise ValueError(f"cannot compress Zstd frame: {error}") from error
    else:
        raise ValueError(".bntx.zst requires Python 3.14+ or the zstandard package")
    _require(size == len(data), "output Zstd frame is missing its content size")
    return encoded


def _is_archive(path):
    return path.name.lower().endswith((".bntx", ".bntx.zst"))


def _is_link(path):
    info = path.lstat()
    return stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def _files(root, sub):
    _require(root.is_dir(), "RomFS input must be a directory")
    paths = set()
    for part in sub or (".",):
        relative = Path(part)
        _require(not relative.anchor and ".." not in relative.parts, "--sub must be relative to RomFS")
        start = root
        for component in relative.parts:
            start /= component
            _require(not _is_link(start), "--sub must use real directories inside RomFS")
        _require(start.is_dir(), f"--sub is not a directory: {relative}")
        for folder, dirs, names in os.walk(start, onerror=_raise):
            folder = Path(folder)
            dirs[:] = [name for name in dirs if not _is_link(folder / name)]
            for name in names:
                path = folder / name
                if _is_archive(path) and not _is_link(path) and path.is_file():
                    paths.add(path)
    return sorted(paths)


def _raise(error):
    raise error


@dataclass(frozen=True)
class FileResult:
    source_bytes: int
    packed_bytes: int
    source_raw: int
    packed_raw: int
    textures: int = 0


def _process(path, root, out, max_size, verify):
    compressed = path.name.lower().endswith(".zst")
    encoded = path.read_bytes()
    raw = _decompress(encoded) if compressed else encoded
    if max_size is None:
        parse_bntx(raw)
        return FileResult(len(encoded), len(encoded), len(raw), len(raw))
    trimmed, count = trim_bntx(raw, max_size, verify=verify)
    if trimmed is not None:
        packed = _compress(trimmed) if compressed else trimmed
        if len(packed) < len(encoded):
            if out is not None:
                dest = out / path.relative_to(root)
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(packed)
                if verify:
                    packed = dest.read_bytes()
            if verify:
                decoded = _decompress(packed) if compressed else packed
                _require(decoded == trimmed, "output bytes differ after serialization")
                parse_bntx(decoded)
            return FileResult(len(encoded), len(packed), len(raw), len(trimmed), count)
    return FileResult(len(encoded), len(encoded), len(raw), len(raw))


def _run(files, root, out, max_size, workers, verify):
    def process(path):
        try:
            return _process(path, root, out, max_size, verify), None
        except (OSError, ValueError) as error:
            return None, error

    errors = 0
    results = []
    with ThreadPoolExecutor(max_workers=workers) as executor:
        for path, (result, error) in zip(files, executor.map(process, files)):
            if error is None:
                results.append(result)
            else:
                print(f"{path.relative_to(root)}: {error}", file=sys.stderr)
                errors += 1
    print(f"Validated {len(results)}/{len(files)} archives, {errors} errors")
    if max_size is not None:
        changed = sum(result.textures > 0 for result in results)
        textures = sum(result.textures for result in results)
        print(f"Trimmed {textures} textures in {changed} archives, {len(results) - changed} unchanged")
        for label, before, after in (
            ("On disk", sum(r.source_bytes for r in results), sum(r.packed_bytes for r in results)),
            ("Uncompressed", sum(r.source_raw for r in results), sum(r.packed_raw for r in results)),
        ):
            mib = 1 << 20
            print(f"{label}: {before:,} -> {after:,} bytes "
                  f"({before / mib:,.2f} -> {after / mib:,.2f} MiB, "
                  f"{(before - after) / mib:,.2f} MiB saved)")
    return errors


def _positive(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("expected a positive integer")
    return number


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    trim = commands.add_parser("trim-dir", help="build or measure a sparse override tree")
    trim.add_argument("romfs_dir", type=Path)
    trim.add_argument("--out", required=True, type=Path, help="new or empty override directory")
    trim.add_argument("--max-size", required=True, type=_positive)
    trim.add_argument("--dry-run", action="store_true", help="measure savings without writing files")
    trim.add_argument("--verify", action="store_true",
                      help="also check retained bytes and round-trip every replacement")
    check = commands.add_parser("verify", help="validate an archive or directory of archives")
    check.add_argument("path", type=Path)
    for command in (trim, check):
        command.add_argument("--sub", nargs="+", help="scan these relative subdirectories")
        command.add_argument("--workers", type=_positive, default=4)
    args = parser.parse_args(argv)
    try:
        if args.command == "verify":
            path = args.path.resolve(strict=True)
            if path.is_file():
                _require(_is_archive(path) and not args.sub, "verify requires a BNTX file or directory")
                return bool(_run([path], path.parent, None, None, args.workers, True))
            return bool(_run(_files(path, args.sub), path, None, None, args.workers, True))

        root = args.romfs_dir.resolve(strict=True)
        out = args.out.resolve()
        _require(out != root and root not in out.parents and out not in root.parents,
                 "RomFS input and override output must be separate directories")
        files = _files(root, args.sub)
        if args.dry_run:
            return bool(_run(files, root, None, args.max_size, args.workers, args.verify))

        _require(not out.exists() or (out.is_dir() and not any(out.iterdir())),
                 "override output must be a new or empty directory")
        out.parent.mkdir(parents=True, exist_ok=True)
        staged = out.with_name(f".o2n-bntx-{uuid.uuid4().hex}")
        staged.mkdir()
        try:
            if _run(files, root, staged, args.max_size, args.workers, args.verify):
                return 1
            if out.is_dir():
                out.rmdir()
            staged.rename(out)
        finally:
            if staged.exists():
                shutil.rmtree(staged)
    except (OSError, ValueError) as error:
        parser.exit(1, f"o2n-bntx-trim: {error}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
