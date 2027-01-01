"""Build a private UE5 v8 texture patch. Requires blake3.
For inline textures run with SOURCE.utoc --out DIR --bgra-prefix DIR/
--bgra-min-mib 4 --portrait-prefix DIR/ --verify. Portraits require Pillow 13.
Omit --drop and --map-prefix to leave streamed textures and BuiltData intact.
For a companion patch add --patch-suffix _998_P --exclude-utoc PREVIOUS.utoc.
Use --verify alone with a generated v8 UTOC for offline validation.
For reviewed sRGB Texture2D assets use --single-mip PATH --dry-run --verify.
UE4.27 v3 requires --linear-ue4 and produces a full replacement pair.
"""
import argparse
from collections import Counter
from dataclasses import dataclass
import os
import shutil
import tempfile
import hashlib
import re
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "shaders"))
import o2n_shextract as ue
sys.path.pop(0)

pack = struct.pack
unpack = struct.unpack_from
put = struct.pack_into
NONE = 0xffffffff
BLOCK = 65536


def check(ok, why):
    if not ok:
        raise ValueError(why)


def u(d, p):
    return unpack("<I", d, p)[0]


def word(i):
    return pack("<I", i)


def directory(d, t):
    r = ue.UeReader(d, t.directory_at, t.directory_at + t.directory_size)
    root = r.fstring()
    dirs = [r.unpack("<4I") for _ in range(r.unpack("<I")[0])]
    files = [r.unpack("<3I") for _ in range(r.unpack("<I")[0])]
    names = [r.fstring() for _ in range(r.unpack("<I")[0])]
    result = {}
    seen = set()

    def walk(i, prefix):
        while i != NONE:
            check(i not in seen, "directory cycle")
            seen.add(i)
            name, child, i, f = dirs[i]
            path = prefix if name == NONE else prefix + names[name] + "/"
            while f != NONE:
                name, f, index = files[f]
                key = path + names[name]
                check(key not in result and index < t.entries, "bad directory file")
                result[key] = index
            walk(child, path)

    walk(0, "")
    check(len(result) == len(files) and len(seen) == len(dirs), "orphan directory entries")
    return root, result


class Store:
    def __init__(self, path):
        self.path = path
        self.d = path.read_bytes()
        t = self.t = ue.iostore_toc(self.d)
        check(t.version == 8 and t.partitions == 1 and self.d[80] in (8, 9)
              and t.block_size == BLOCK, "expected unsigned single-part v8")
        self.root, self.paths = directory(self.d, t)
        self.container = self.d[56:64]
        self.ids = [self.d[j:j+12] for j in range(t.ids_at, t.offsets_at, 12)]
        self.header = self.ids.index(self.container + b"\0\0\0\x06")

    def package_ids(self):
        return {key[:8] for key in self.ids if key[-1] == 1}

    def span(self, i):
        j = self.t.offsets_at + i * 10
        start = int.from_bytes(self.d[j:j+5], "big")
        check(start % BLOCK == 0, "unaligned virtual offset")
        return start // BLOCK, int.from_bytes(self.d[j+5:j+10], "big")

    def read(self, i, limit=None):
        start, size = self.span(i)
        count = (size + BLOCK - 1) // BLOCK
        with self.path.with_suffix(".ucas").open("rb") as f:
            data = b"".join(ue.iostore_block(self.d, self.t, [f], j, None)
                            for j in range(start, start + min(count, limit or count)))
        check(len(data) == min(size, (limit or count) * BLOCK), "bad chunk length")
        return data


def raw_swap(data):
    out = bytearray(data)
    check(len(data) % 128 == 0, "partial sector")
    for i in range(32, 64):
        out[i::128], out[i+32::128] = data[i+32::128], data[i::128]
    return out


def geometry(width_bytes, rows):
    pitch = (width_bytes + 63) // 64
    bh = min(16, 1 << (((rows + 7) // 8) - 1).bit_length())
    return pitch, bh, pitch * 512 * bh * ((rows + 8*bh - 1) // (8*bh))


def layout(data, width, height, *, encode):
    """Move 16-byte sectors across all horizontal GOBs of a row at once."""
    pitch, bh, size = geometry(width * 4, height)
    check(len(data) == (width * height * 4 if encode else size), "bad surface length")
    linear = bytearray(pitch * 64 * height)
    tiled = bytearray(size) if encode else raw_swap(data)
    a = memoryview(linear).cast("Q")
    b = memoryview(tiled).cast("Q")
    step = 64 * bh
    for y in range(height):
        start = y * width * 4
        row = y * pitch * 8
        if encode:
            linear[row*8:row*8+width*4] = data[start:start+width*4]
        gob = (y // (8*bh) * pitch * bh + y // 8 % bh) * 64
        base = gob + (y % 8 // 2) * 8 + (y % 2) * 2
        for x, delta in enumerate((0, 1, 4, 5, 32, 33, 36, 37)):
            left = slice(row+x, row+pitch*8, 8)
            right = slice(base+delta, base+delta+step*pitch, step)
            if encode:
                b[right] = a[left]
            else:
                a[left] = b[right]
    if encode:
        return raw_swap(tiled)
    return b"".join(linear[i:i+width*4] for i in range(0, len(linear), pitch*64))


def half(data, width, height):
    """Independent integer channels, one round-to-nearest after four samples."""
    check(len(data) == width * height * 4 and width % 2 == height % 2 == 0, "bad dimensions")
    row = width * 4
    bias = int.from_bytes(b"\x02\0" * (width//2), "little")
    out = bytearray(len(data)//4)
    for pos in range(0, len(data), row*2):
        pair = data[pos:pos+row*2]
        for c in range(4):
            total = bias
            for start in (c, c+4, row+c, row+c+4):
                lane = bytearray(width)
                lane[::2] = pair[start:start+row-4:8]
                total += int.from_bytes(lane, "little")
            out[pos//4+c:pos//4+row//2:4] = (total >> 2).to_bytes(width, "little")[::2]
    return out


BGRA = b"PF_B8G8R8A8\0"
BC3 = b"PF_DXT5\0"
G8 = b"PF_G8\0"
INLINE = 0x48
EXTERNAL = 0x10501


def surface(fmt, width, height):
    if fmt == BC3:
        return geometry(((width+3)//4)*16, (height+3)//4)
    check(fmt in (BGRA, G8), "unsupported surface")
    return geometry(width * (4 if fmt == BGRA else 1), height)


def layout_word(fmt, width, height):
    # In these cooked 2D assets the low nibble of the packaged NVN layout
    # is log2(GOBs per block). BC3 uses block rows, not texel rows.
    _, bh, _ = surface(fmt, width, height)
    return 0x10000 | (bh.bit_length() - 1)


class Texture:
    """Restricted to one v5 Zen export with explicit per-mip bulk indices."""
    def __init__(self, d, bulk=b""):
        h = self.header = u(d, 4)
        ex = u(d, 32)
        check(not u(d, 0) and u(d, 36) == ex + 72 and h < len(d)
              and unpack("<QQ", d, ex) == (0, len(d)-h-4)
              and d[-4:] == word(0x9e2a83c1), "bad Zen export")
        end = 76 + 10*u(d, 60) + u(d, 64)
        table = self.table = end + 16 + unpack("<Q", d, end)[0]
        j = d.index(b"PF_", h, h+256)
        fmt = self.fmt = d[j:j+u(d, j-4)]
        check(fmt in (BGRA, BC3), "unsupported pixel format")
        w, y, packed = unpack("<III", d, j-16)
        self.width, self.height = w, y
        check(0 < w <= 16384 and 0 < y <= 16384 and packed == 0x40000001,
              "expected 2D texture with platform data")
        check(unpack("<Q", d, j-40)[0] == len(d)-4-(j-32), "platform skip length")
        k = j + len(fmt)
        n = self.count = u(d, k+12)
        check(u(d, k) == layout_word(fmt, w, y), "invalid texture block height")
        check(1 <= n <= 15 and unpack("<II", d, k+4) == (0, 0)
              and table + 32*n == u(d, 24) and unpack("<Q", d, table-8)[0] == n*32,
              "unexpected mip table or LOD bias")
        p = self.first = k + 16
        self.platform = j-16
        self.sizes = []
        cursor = 0
        for i in range(n):
            off, dup, length, flag, pad = unpack("<QqQII", d, table+32*i)
            check(u(d, p) == i and dup == -1 and not pad, "bad bulk record")
            p += 4
            expected = surface(fmt, w, y)[2]
            check(length == expected, f"invalid mip {i} storage {length} vs {expected}")
            self.sizes.append(length)
            if flag == INLINE:
                check(off == p-h, "bad inline offset")
                p += length
            else:
                check(flag == EXTERNAL and off == cursor, "bad external offset")
                cursor += length
            check(unpack("<III", d, p) == (w, y, 1), "mip dimensions")
            p += 12
            w, y = max(1, w//2), max(1, y//2)
        check(cursor == len(bulk) and d[p:] == bytes(12)+word(0x9e2a83c1), "texture tail")

    def trim(self, d, bulk, *, single=None):
        h, table, p = self.header, self.table, self.first
        w, y = self.width//2, self.height//2
        head = bytearray(d[:h])
        data = bytearray(d[h:p])
        j = self.platform - h
        if bulk:
            check(self.fmt == BC3 and self.count > 2 and w >= 128 and y >= 128
                  and u(d, table+24) == u(d, table+56) == EXTERNAL, "unsupported chain")
            del head[table:table+32]
            put("<Q", head, table-8, (self.count-1)*32)
            for q in (4, *range(24, 60, 4)):
                put("<I", head, q, u(head, q)-32)
            put("<I", data, len(data)-4, self.count-1)
            p += 16
            for i, length in enumerate(self.sizes[1:]):
                q = table+32*i
                inline = u(head, q+24) == INLINE
                off = unpack("<Q", head, q)[0]
                put("<Q", head, q, off - (16 if inline else self.sizes[0]))
                end = p + 16 + (length if inline else 0)
                data += word(i) + d[p+4:end]
                p = end
            data += d[p:-4]
            bulk = bulk[self.sizes[0]:]
        else:
            check(self.count == 1, "expected inline single mip")
            if single is not None:
                w, y, tiled = single
            elif self.fmt == BC3:
                w, y = self.width//4, self.height//4
                tiled = bc3_quarter(d[p+4:-28], self.width, self.height)
            else:
                pixels = layout(d[p+4:-28], self.width, self.height, encode=False)
                tiled = layout(half(pixels, self.width, self.height), w, y, encode=True)
            put("<Q", head, table+16, len(tiled))
            data += word(0) + tiled + pack("<III", w, y, 1) + bytes(12)
        # Preserve source/import dimensions and packed slice/optional flags.
        put("<II", data, j, w, y)
        put("<I", data, self.first-h-16, layout_word(self.fmt, w, y))
        put("<Q", data, j-24, len(data)-(j-16))
        put("<Q", head, u(head, 32)+8, len(data))
        result = bytes(head + data + d[-4:])
        Texture(result, bulk)
        return result, bulk


def quarter_rgba(image):
    """Alpha-weighted RGB with no intermediate 8-bit premultiplication."""
    from PIL import Image, ImageMath
    alpha = image.getchannel("A").convert("F")
    weights = alpha.reduce(4)
    denom = weights.point(lambda x: x + 1e-8)
    result = []
    for channel in "RGB":
        color = image.getchannel(channel).convert("F")
        product = ImageMath.lambda_eval(lambda v: v["x"] * v["a"], x=color, a=alpha)
        mean = ImageMath.lambda_eval(lambda v: v["x"] / v["w"], x=product.reduce(4), w=denom)
        result.append(mean.point(lambda x: x + 0.5).convert("L"))
    return Image.merge("RGBA", (*result, weights.point(lambda x: x + 0.5).convert("L")))


def alpha_block(values):
    """Fit both BC3 alpha modes, retaining exact transparent/opaque endpoints."""
    lo, hi = min(values), max(values)
    if lo == hi:
        return bytes((lo, hi)) + bytes(6)
    mid = values.translate(None, b"\0\xff")
    choices = [(hi, lo)]
    if mid:
        choices.append((min(mid), max(mid)))
    best = None
    for a, b in choices:
        n = 7 if a > b else 5
        palette = [a, b] + [((n-i)*a+i*b)//n for i in range(1, n)]
        if n == 5:
            palette += [0, 255]
        error = bits = 0
        for i, v in enumerate(values):
            if v == a:
                code = 0
            elif v == b:
                code = 1
            elif n == 5 and v in (0, 255):
                code = 6 + (v == 255)
            else:
                code = min(range(8), key=lambda j: abs(v-palette[j]))
            bits |= code << (3*i)
            error += (v-palette[code])**2
        if best is None or error < best[0]:
            best = error, bytes((a, b)) + bits.to_bytes(6, "little")
        if not error:
            break
    return best[1]


def encode_bc3(image):
    # Pillow supplies RGB565 endpoint fitting. Its alpha selector can miss
    # exact endpoints on mixed blocks, so replace that plane independently.
    w, h = image.size
    data = bytearray(image.tobytes("bcn", 3))
    alpha = image.getchannel("A").tobytes()
    for y in range(0, h, 4):
        rows = [alpha[i*w:(i+1)*w] for i in range(y, y+4)]
        for x in range(0, w, 4):
            values = b"".join(row[x:x+4] for row in rows)
            if values in (bytes(16), b"\xff"*16):
                continue
            pos = y*w + 4*x
            data[pos:pos+8] = alpha_block(values)
    return data


def bc3_quarter(data, width, height):
    """Pillow BCN codec. Each 16-byte BC3 block occupies four layout words."""
    from PIL import Image
    check(width % 16 == height % 16 == 0, "quarter BC3 needs whole output blocks")
    blocks = layout(data, width, height//4, encode=False)
    encoded = bytearray()
    for row in range(0, height, 512):
        rows = min(512, height-row)
        src = Image.frombytes("RGBA", (width, rows), blocks[row*width:(row+rows)*width], "bcn", 3)
        small = quarter_rgba(src)
        # Fill transparent RGB with the alpha-weighted local block color to
        # keep transparent black out of the endpoint fit. Preserve alpha.
        fill = small.reduce(4).resize(small.size, Image.Resampling.NEAREST)
        mask = small.getchannel("A").point([255] + [0]*255)
        fill.putalpha(0)
        small.paste(fill, mask=mask)
        encoded.extend(encode_bc3(small))
    return layout(encoded, width//4, height//16, encode=True)


# Script import ID for /Script/Engine.Texture2D in the v8 export map.
TEXTURE2D = 0x5b93bca796d1fa6f
PROTECTED = {
    "font": r"font|glyph|typeface|sdf",
    "lut": r"lut|lookup|colorgrad|palette",
    "normal": r"normal|bc5|(?:^|[/_.-])(?:n|nm|nrm)\d*(?:$|[/_.-])",
    "atlas-ui": r"atlas|sprite|sheet|widget|slate|icon|hud|menu|portrait|bustup|(?:^|[/_.-])ui",
    "non-2d": r"cube|array|volume|3d|rendertarget|virtualtexture",
    "mask-id": r"mask|alpha|opacity|cutout|stencil|materialid|objectid|idmap|segmentation"
               r"|(?:^|[/_.-])(?:m|id|a|orm|rma|ao)\d*(?:$|[/_.-])",
    "data": r"roughness|metallic|occlusion|heightmap|depth|flowmap|lightmap|shadowmap|builtdata",
}


def single_size(fmt, width, height, cap):
    check(fmt in (BGRA, BC3), "unsupported pixel format")
    check(1 <= cap <= 8192, "invalid-size-cap")
    check(all(0 < n <= 8192 and not n & (n-1) for n in (width, height)), "npot-or-range")
    check(max(width, height) < 4 * min(width, height), "long-strip")
    check(max(width, height) > cap, "within-cap")
    factor = 2
    while max(width, height) // factor > cap:
        factor *= 2
    w, h = width // factor, height // factor
    check(min(w, h) >= (4 if fmt == BC3 else 1), "partial-block")
    return w, h


def linear_reduce(image, factor):
    """Box-filter straight sRGB in premultiplied linear light, then unpremultiply."""
    from PIL import Image, ImageMath
    lut = [v/12.92 if v <= .04045 else ((v+.055)/1.055)**2.4
           for v in (i/255 for i in range(256))]
    alpha = image.getchannel("A").convert("F")
    weights = alpha.reduce(factor)
    denom = weights.point(lambda x: x + 1e-8)

    def srgb(v):
        x = v["color"] / v["weight"]
        return (x <= .0031308)*x*12.92 + (x > .0031308)*(x**(1/2.4)*1.055 - .055)

    channels = []
    for c in "RGB":
        channel = image.getchannel(c).point(lut, "F")
        product = ImageMath.lambda_eval(lambda v: v["x"] * v["a"], x=channel, a=alpha)
        color = ImageMath.lambda_eval(srgb, color=product.reduce(factor), weight=denom)
        channels.append(color.point(lambda x: x * 255 + .5).convert("L"))
    return Image.merge("RGBA", (*channels, weights.point(lambda x: x + .5).convert("L")))


def decode_color(fmt, raw, w, h):
    from PIL import Image
    codec = ("bcn", 3) if fmt == BC3 else ("raw", "BGRA")
    return Image.frombytes("RGBA", (w, h), bytes(raw), *codec)


def resample_color(fmt, raw, width, height, w, h, verify_pixels):
    """Process whole rows of output blocks to bound float plane memory."""
    stride = width * (1 if fmt == BC3 else 4)
    check(len(raw) == stride * height, "non-tight-payload")
    factor = width // w
    band = max(256, 4*factor)
    result = bytearray()
    alpha = Counter()
    for y in range(0, height, band):
        rows = min(band, height-y)
        src = decode_color(fmt, raw[y*stride:(y+rows)*stride], width, rows)
        hist = src.getchannel("A").histogram()
        alpha.update(zero=hist[0], partial=sum(hist[1:255]))
        small = linear_reduce(src, factor)
        if fmt == BC3:
            # Transparent black should not bias RGB565 endpoint selection.
            from PIL import Image
            fill = small.reduce(4).resize(small.size, Image.Resampling.NEAREST)
            fill.putalpha(0)
            small.paste(fill, mask=small.getchannel("A").point([255] + [0]*255))
            encoded = encode_bc3(small)
        else:
            encoded = small.tobytes("raw", "BGRA")
        if verify_pixels:
            from PIL import ImageChops
            decoded = decode_color(fmt, encoded, *small.size)
            if fmt == BC3:
                # Lossy RGB565. Compare visible color and alpha, ignoring hidden RGB.
                diff = ImageChops.difference(decoded.convert("RGBa"), small.convert("RGBa"))
                check(all(hi <= limit for (_, hi), limit in zip(diff.getextrema(), (64, 64, 64, 19))),
                      "bc3-round-trip-error")
            else:
                check(decoded.tobytes() == small.tobytes(), "bgra-round-trip-error")
        result.extend(encoded)
    check(not alpha["zero"] or alpha["partial"], "binary-alpha")
    check(len(result) == w*h*(1 if fmt == BC3 else 4) < len(raw), "no-reduction")
    return bytes(result)


def single_v8(data, cap, verify_pixels):
    tex = Texture(data)
    ex = u(data, 32)
    check(tex.table+32 <= ex and ex+72 <= tex.header <= tex.platform-24,
          "overlapping-metadata")
    check(unpack("<Q", data, ex+32)[0] == TEXTURE2D, "not-texture2d")
    check(tex.count == 1 and u(data, tex.table+24) == INLINE, "not-inline-single")
    width, height, fmt = tex.width, tex.height, tex.fmt
    w, h = single_size(fmt, width, height, cap)
    check(surface(fmt, w, h)[2] < tex.sizes[0], "no-reduction")
    rows = 4 if fmt == BC3 else 1
    raw = layout(data[tex.first+4:-28], width, height//rows, encode=False)
    encoded = resample_color(fmt, raw, width, height, w, h, verify_pixels)
    tiled = layout(encoded, w, h//rows, encode=True)
    new, _ = tex.trim(data, b"", single=(w, h, tiled))
    check(len(new) < len(data), "no-reduction")
    if verify_pixels:
        after = Texture(new)
        check((after.width, after.height, after.fmt) == (w, h, fmt) and
              layout(new[after.first+4:-28], w, h//rows, encode=False) == encoded,
              "tiled-round-trip-error")
    return new


# UE script object IDs for LightMapTexture2D, ShadowMapTexture2D and
# MapBuildDataRegistry. Reject unknown export classes and bulk layouts.
LIGHT = 0x6fe6ca4e48506419
SHADOW = 0x5e90a76c6b6d37bf
REGISTRY = 0x4376ccf6eaa5fb6c


def built_data(d, bulk, drop=False):
    """Repack exports in physical order. Inline offsets are export-relative."""
    h = u(d, 4)
    end = 76 + 10*u(d, 60) + u(d, 64)
    table = end + 16 + unpack("<Q", d, end)[0]
    stop = u(d, 24)
    check(unpack("<Q", d, table-8)[0] == stop-table and (stop-table) % 32 == 0,
          "BuiltData bulk table")
    check(d[-4:] == word(0x9e2a83c1) and (u(d, 36)-u(d, 32)) % 72 == 0, "BuiltData header")
    head = bytearray(d[:h])
    entries = bytearray()
    exports = bytearray()
    retained = bytearray()
    seen = set()
    ranges = []
    counts = [0, 0]
    offset = 0
    order = sorted(range(u(d, 32), u(d, 36), 72), key=lambda j: unpack("<Q", d, j)[0])
    for j in order:
        start, size = unpack("<QQ", d, j)
        check(start == offset, "noncontiguous export")
        offset += size
        x = d[h+start:h+offset]
        cl = unpack("<Q", d, j+32)[0]
        put("<Q", head, j, len(exports))
        if cl == REGISTRY:
            exports.extend(x)
            continue
        check(cl in (LIGHT, SHADOW), "unknown map export")
        k = x.index(b"PF_", 40, 160)
        r = k + u(x, k-4)
        fmt = x[k:r]
        width, height, flags = unpack("<III", x, k-16)
        extra, reserved, first, n = unpack("<4I", x, r)
        skip = unpack("<Q", x, k-40)[0]
        check(flags == 0x40000001 and not reserved and not first and 1 <= n <= 15
              and skip == size-k+32-(4 if cl == LIGHT else 0)
              and (fmt == BC3 if cl == LIGHT else fmt in (BGRA, G8)), "map platform")
        check(0 < width <= 16384 and 0 < height <= 16384
              and extra == layout_word(fmt, width, height), "invalid map block height")
        p = r+16
        new = bytearray(x[:p])
        for level in range(n):
            idx = u(x, p)
            check(idx not in seen and table+32*idx < stop, "invalid or reused mip index")
            seen.add(idx)
            p += 4
            off, dup, length, flag, pad = unpack("<QqQII", d, table+32*idx)
            check(dup == -1 and not pad and flag in (INLINE, EXTERNAL), "map bulk flags")
            w, y = max(1, width >> level), max(1, height >> level)
            check(length == surface(fmt, w, y)[2], "invalid map mip storage")
            check(unpack("<III", x, p+(length if flag == INLINE else 0)) == (w, y, 1),
                  "map mip dimensions")
            if flag == EXTERNAL:
                ranges.append((off, off+length))
                if drop and not level and max(w, y) >= 1024:
                    check(n > 1, "cannot drop only mip")
                    nw, nh = max(1, w//2), max(1, y//2)
                    put("<II", new, k-16, nw, nh)
                    # Narrow shadow maps can cross a tile-height boundary
                    # even though the longest side is still 512 texels.
                    put("<I", new, r, layout_word(fmt, nw, nh))
                    put("<I", new, r+12, n-1)
                    put("<Q", new, k-40, skip-16)
                    counts[int(cl == SHADOW)] += 1
                    p += 12
                    continue
                dest = len(retained)
                retained += bulk[off:off+length]
            else:
                check(off == p, "bad map inline offset")
                dest = len(new)+4
            new += word(len(entries)//32)
            entries += pack("<QqQII", dest, -1, length, flag, 0)
            next_mip = p + (length if flag == INLINE else 0) + 12
            new += x[p:next_mip]
            p = next_mip
        check(size-p == (16 if cl == LIGHT else 12), "bad map texture tail")
        new += x[p:]
        put("<Q", head, j+8, len(new))
        exports += new
    check(h+offset+4 == len(d) and len(seen)*32 == stop-table, "unreferenced map data")
    cursor = 0
    for begin, finish in sorted(ranges):
        check(begin == cursor and finish <= len(bulk), "map bulk range")
        cursor = finish
    check(cursor == len(bulk), "map bulk length")
    removed = stop-table-len(entries)
    head[table:stop] = entries
    put("<Q", head, table-8, len(entries))
    for q in (4, *range(24, 60, 4)):
        put("<I", head, q, u(head, q)-removed)
    return bytes(head+exports+d[-4:]), bytes(retained), counts


def fstring(text):
    data = text.encode("ascii") + b"\0"
    return word(len(data)) + data


def pak(root):
    # Empty primary index plus path hash, pruned directory and full directory.
    def descriptor(offset, data):
        return pack("<QQ", offset, len(data)) + hashlib.sha1(data).digest()

    first = fstring(root) + bytes(12)
    size = len(first) + 88
    index = (first + word(1) + descriptor(size, bytes(8))
             + word(1) + descriptor(size+8, bytes(4)) + bytes(8))
    footer = bytes(17) + ue.UE_PAK_MAGIC + word(11) + descriptor(0, index) + bytes(160)
    return index + bytes(12) + footer


def encode_directory(root, paths):
    dirs = [[NONE]*4]
    files = []
    names = {}
    tree = {"": 0}
    for index, path in enumerate(paths):
        parent = ""
        i = 0
        *parts, leaf = path.split("/")
        for part in parts:
            parent += part + "/"
            if parent not in tree:
                tree[parent] = len(dirs)
                dirs.append([names.setdefault(part, len(names)), NONE, dirs[i][1], NONE])
                dirs[i][1] = tree[parent]
            i = tree[parent]
        files.append((names.setdefault(leaf, len(names)), dirs[i][3], index))
        dirs[i][3] = len(files)-1
    return (fstring(root) + word(len(dirs)) + b"".join(pack("<4I", *r) for r in dirs)
            + word(len(files)) + b"".join(pack("<3I", *r) for r in files)
            + word(len(names)) + b"".join(map(fstring, names)))


def records(header, container, wanted):
    check(header[:16] == b"nCoI" + word(5) + container, "bad container header")
    n = u(header, 16)
    end = 20 + n*8
    base = end+4
    limit = base + u(header, end)
    check(base+n*16 <= limit <= len(header), "invalid store size")
    result = {}
    for i in range(n):
        key = header[20+i*8:28+i*8]
        if key not in wanted:
            continue
        arrays = []
        for field, stride in ((0, 8), (8, 20)):
            p = base+16*i+field
            count, rel = unpack("<II", header, p)
            start = p+rel
            stop = start+count*stride
            check(not count or base+n*16 <= start < stop <= limit, "invalid store reference")
            arrays.append(header[start:stop])
        result[key] = tuple(arrays)
    check(result.keys() == wanted, "missing package records")
    return result


def container_header(container, entries):
    fixed = bytearray(16*len(entries))
    arrays = bytearray()
    keys = sorted(entries, key=lambda k: int.from_bytes(k, "little"))
    for i, key in enumerate(keys):
        for j, stride in enumerate((8, 20)):
            data = entries[key][j]
            if data:
                p = i*16+j*8
                put("<II", fixed, p, len(data)//stride, len(fixed)+len(arrays)-p)
                arrays += data
    header = (b"nCoI" + word(5) + container + word(len(keys)) + b"".join(keys)
              + word(len(fixed)+len(arrays)) + fixed + arrays + bytes(20))
    return header + pack("<QQI", len(header)+16, 4, 0)


def digest(data):
    from blake3 import blake3
    return blake3(data).digest()[:20]


def chunk_hash(key, seed=0):
    value = seed or 0xcbf29ce484222325
    for byte in key:
        value = ((value * 0x100000001b3) ^ byte) & 0xffffffffffffffff
    return value


def seeds_for(chunks):
    # Small patches can use singleton buckets exclusively. Negative seeds
    # encode the final slot directly, without reordering package IDs.
    hashes = [chunk_hash(key) for key, _ in chunks]
    check(len(hashes) == len(set(hashes)), "duplicate chunk hash")
    for count in range(len(chunks), 65537):
        slots = [h % count for h in hashes]
        if len(set(slots)) == len(slots):
            seeds = bytearray(count*4)
            for i, slot in enumerate(slots):
                put("<i", seeds, slot*4, -1-i)
            return seeds
    raise ValueError("too many chunks for a small patch")


@dataclass(frozen=True)
class ChunkInfo:
    size: int
    checksum: bytes
    source: Path | None = None

    def __len__(self):
        return self.size

    def matches(self, data):
        if len(data) != self.size:
            return False
        with self.source.open("rb") as f:
            view = memoryview(data)
            return all(f.read(BLOCK) == view[i:i + BLOCK] for i in range(0, len(data), BLOCK)) and not f.read(1)


def toc(root, container, paths, chunks):
    directory_data = encode_directory(root, paths)
    ids, offsets, blocks, meta = (bytearray() for _ in range(4))
    physical = 0
    for key, data in chunks:
        check(len(key) == 12 and data, "bad chunk")
        ids += key
        offsets += (len(blocks)//12*BLOCK).to_bytes(5, "big") + len(data).to_bytes(5, "big")
        for pos in range(0, len(data), BLOCK):
            size = min(BLOCK, len(data)-pos)
            blocks += physical.to_bytes(5, "little") + size.to_bytes(3, "little")*2 + b"\0"
            physical += (size+15) & ~15
        meta += (data.checksum if isinstance(data, ChunkInfo) else digest(data)) + bytes(4)
    seeds = seeds_for(chunks)
    h = ue.IOSTORE_HEADER.pack(ue.IOSTORE_MAGIC, 8, 144, len(chunks), len(blocks)//12,
                               12, 0, 32, BLOCK, len(directory_data), 1,
                               int.from_bytes(container, "little"), bytes(16), 8, 2**64-1)
    h = bytearray(h.ljust(144, b"\0"))
    put("<I", h, 84, len(seeds)//4)
    return h + ids + offsets + seeds + blocks + directory_data + meta


def write(path, root, container, entries, assets):
    chunks = list(assets.values())
    chunks.append((container+b"\0\0\0\x06", container_header(container, entries)))
    index = toc(root, container, assets, chunks)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.with_suffix(".ucas").open("xb") as f:
        for _, data in chunks:
            if isinstance(data, ChunkInfo):
                with data.source.open("rb") as src:
                    shutil.copyfileobj(src, f, BLOCK)
            else:
                f.write(data)
            f.write(bytes(-len(data) % 16))
    with path.open("xb") as f:
        f.write(index)
    with path.with_suffix(".pak").open("xb") as f:
        f.write(pak(root))


def verify(path, expected=None, original=None):
    a = Store(path)
    discovery = pak(a.root)
    with path.with_suffix(".pak").open("rb") as f:
        pd = f.read(len(discovery) + 1)
    check(pd == discovery and not list(ue.ue_pak_archives(pd, ue.ue_pak_magic(pd))),
          "invalid discovery Pak")
    check(len(set(a.ids)) == len(a.paths)+1 == len(a.ids), "chunk count or duplicates")
    count = u(a.d, 84)
    check(count > 0, "missing patch hash index")
    for i, key in enumerate(a.ids):
        slot = chunk_hash(key) % count
        seed = unpack("<i", a.d, a.t.offsets_at+10*len(a.ids)+4*slot)[0]
        check(seed == -1-i, "bad perfect hash lookup")
    keys = set()
    total = 0
    assets = {}
    for name, i in sorted(a.paths.items(), key=lambda item: item[1]):
        check(i == len(assets), "non-contiguous directory")
        key = a.ids[i]
        check(name.endswith((".uasset", ".ubulk")), "unknown file")
        kind = 1 if name.endswith(".uasset") else 2
        check(key[8:] == bytes((0, 0, 0, kind)), "bad chunk type")
        assets[name] = None  # retain directory order even when bulk comes first

    def checked(name):
        i = a.paths[name]
        key = a.ids[i]
        data = a.read(i)
        if expected is not None:
            check(name in expected, "unexpected chunk")
            expected_key, payload = expected[name]
            equal = payload.matches(data) if isinstance(payload, ChunkInfo) else payload == data
            check(key == expected_key and equal, "round-trip mismatch")
        assets[name] = key, ChunkInfo(len(data), digest(data))
        return data

    for name in assets:
        if name.endswith(".ubulk"):
            check(name[:-5]+"uasset" in assets, "orphan bulk")
            continue
        data = checked(name)
        key = a.ids[a.paths[name]]
        other = name[:-6]+"ubulk"
        bulk = checked(other) if other in assets else b""
        if other in assets:
            check(key[:8] == a.ids[a.paths[other]][:8], "bulk package mismatch")
        keys.add(key[:8])
        if name.endswith("_BuiltData.uasset"):
            rebuilt, retained, _ = built_data(data, bulk)
            check(rebuilt == data and retained == bulk, "inconsistent map package")
            total += len(bulk)
            del rebuilt, retained
        else:
            total += sum(Texture(data, bulk).sizes)
        del data, bulk
    check(keys and (expected is None or assets.keys() == expected.keys()), "missing assets")
    header = a.read(a.header)
    entries = records(header, a.container, keys)
    check(header == container_header(a.container, entries), "invalid package store")
    if original is not None:
        check(entries == original, "changed dependencies")
    chunks = [*assets.values(), (a.ids[a.header], header)]
    # Canonical reconstruction covers every field, logical and physical offsets,
    # block methods, directory links, per-chunk hashes and reserved bytes.
    check(a.d == toc(a.root, a.container, assets, chunks), "noncanonical or corrupt TOC")
    with path.with_suffix(".ucas").open("rb") as f:
        for _, data in chunks:
            f.seek(len(data), 1)
            pad = -len(data) % 16
            check(f.read(pad) == bytes(pad), "invalid UCAS padding")
        check(not f.read(1), "extra UCAS bytes")
    print(f"Verified {len(keys)} packages, {len(chunks)} chunks, {a.t.block_count} blocks, "
          f"{total} single texture + map bulk bytes")


def collect(a, drop, prefix, portraits, minimum, excluded=()):
    matched = 0
    for name, i in sorted(a.paths.items()):
        if not name.endswith(".uasset"):
            continue
        multi = drop and Path(name).stem == drop
        if multi:
            matched += 1
        if a.ids[i][:8] in excluded:
            continue
        portrait = portraits and name.startswith(portraits) and a.span(i)[1] >= 90 << 20
        if not multi and not portrait and not (
                prefix and name.startswith(prefix) and a.span(i)[1] >= minimum << 20):
            continue
        d = a.read(i)
        if not multi and not portrait and BGRA not in d[u(d, 4):u(d, 4)+256]:
            continue
        bulk_name = name[:-6] + "ubulk"
        b = a.read(a.paths[bulk_name]) if multi else b""
        try:
            tex = Texture(d, b)
            if not multi and not portrait:
                check(tex.fmt == BGRA, "unexpected format")
                check(tex.count == 1, "expected inline single mip")
                check(tex.width % 2 == tex.height % 2 == 0, "bad dimensions")
        except ValueError as exc:
            if multi or portrait:
                raise
            print(f"skip {name}: {exc}")
            continue
        if portrait:
            check(tex.fmt == BC3 and (tex.width, tex.height) == (8704, 10784), "portrait layout")
        new, new_bulk = tex.trim(d, b)
        yield name, new, new_bulk
    check(not drop or matched == 1, "missing or ambiguous mip selection")


def single_candidates(names, paths, ids, span, transform, excluded=()):
    """Account only requested paths, consistently in inflated .uasset bytes."""
    counts, sizes = Counter(), Counter()
    packages = Counter(key[:8] for key in ids)
    saved = 0
    for name in sorted(set(names)):
        i = paths.get(name)
        size = span(i)[1] if i is not None else 0
        try:
            check(i is not None, "missing-path")
            check(ids[i][:8] not in excluded, "excluded-package")
            for reason, pattern in PROTECTED.items():
                check(not re.search(pattern, name, re.I), reason)
            check(packages[ids[i][:8]] == 1 and name[:-6]+"ubulk" not in paths,
                  "shared-or-bulk-package")
            check(size <= 257 << 20, "oversized-package")
            new = transform(i)
            check(len(new) < size, "no-reduction")
        except (ValueError, struct.error, OverflowError) as exc:
            reason = str(exc) if isinstance(exc, ValueError) else "malformed-layout"
            print(f"skip {name}: {reason}")
        else:
            reason = "eligible"
            saved += size - len(new)
            print(f"eligible {name}: {size} -> {len(new)} bytes")
            yield name, new, b""
        counts[reason] += 1
        sizes[reason] += size
    print(f"single-mip eligible count={counts['eligible']} bytes={sizes['eligible']} saved={saved}")
    for reason in sorted(counts.keys() - {"eligible"}):
        print(f"single-mip skipped reason={reason} count={counts[reason]} bytes={sizes[reason]}")


def single_v3(ue4, data, cls, cap, verify_pixels):
    """UE4.27 Zen uses cooked offsets and inline FByteBulkData, unlike v8."""
    ex, bundles, graph, graph_size = unpack("<4I", data, 44)
    pos = graph + graph_size
    check(64 <= ex and ex+72 == bundles and bundles+24 == graph and pos < len(data)
          and unpack("<6I", data, bundles) == (0, 2, 0, 0, 0, 1), "not-solo-export")
    check(data[ex+32:ex+40] == cls, "not-texture2d")
    original, length = unpack("<QQ", data, ex)
    check(pos + length == len(data), "export-length")

    def parse(raw):
        return ue4.parse_texture(lambda at, n: raw[at:at+n], pos, len(raw)-pos)

    tex = parse(data)
    check(not tex.first and len(tex.mips) == 1 and tex.mips[0].flags == INLINE,
          "not-inline-single")
    m = tex.mips[0]
    fmt = tex.fmt.encode("ascii") + b"\0"
    w, h = single_size(fmt, m.w, m.h, cap)
    delta = original - pos
    start = m.at+24
    check(0 <= m.offset == start+delta and unpack("<q", data, tex.at-8)[0] == len(data)+delta-8
          and data[-12:] == bytes(12), "invalid-cooked-offset-or-tail")
    raw = resample_color(fmt, data[start:-24], m.w, m.h, w, h, verify_pixels)
    out = bytearray(data[:start]) + raw + pack("<3I", w, h, 1) + data[-12:]
    put("<2I", out, tex.at, w, h)
    put("<2I", out, m.at+8, len(raw), len(raw))
    put("<Q", out, ex+8, len(out)-pos)
    put("<q", out, tex.at-8, len(out)+delta-8)
    after = parse(out)
    check(len(out) < len(data) and after.fmt == tex.fmt and len(after.mips) == 1 and
          (after.mips[0].w, after.mips[0].h, after.mips[0].size, after.mips[0].offset)
          == (w, h, len(raw), m.offset) and out[start:-24] == raw, "ue4-round-trip-error")
    return bytes(out), (ex, pos, tex)


def write_v3(ue4, store, source, path, changes, staged):
    """Rebuild an unsigned v3 pair. Copy untouched compressed blocks verbatim."""
    toc = store.toc
    index = bytearray(store.data[:toc.blocks_at])
    tail = bytearray(store.data[toc.blocks_at+12*toc.block_count:])
    blocks, digests = bytearray(), {}
    with path.with_suffix(".ucas").open("xb") as out:
        for i, (base, size) in sorted(enumerate(store.spans), key=lambda item: item[1]):
            at = toc.offsets_at + 10*i
            index[at:at+5] = (len(blocks)//12 * toc.block_size).to_bytes(5, "big")
            if i in staged:
                raw = staged[i].read_bytes()
                index[at+5:at+10] = len(raw).to_bytes(5, "big")
                meta = len(tail) - 33*(toc.entries-i)
                tail[meta:meta+32] = hashlib.sha1(raw).digest() + bytes(12)
                tail[meta+32] &= ~1
                digests[i] = hashlib.sha256(raw).digest()
                for start in range(0, len(raw), toc.block_size):
                    part = raw[start:start+toc.block_size]
                    blocks += out.tell().to_bytes(5, "little") + len(part).to_bytes(3, "little")*2 + b"\0"
                    out.write(part)
                    out.write(bytes(-len(part) % 16))
                continue
            for j in range(base//toc.block_size, (base+size+toc.block_size-1)//toc.block_size):
                p = toc.blocks_at + j*12
                entry = store.data[p:p+12]
                store.files[0].seek(int.from_bytes(entry[:5], "little"))
                length = aligned(int.from_bytes(entry[5:8], "little"))
                block = store.files[0].read(length)
                check(len(block) == length, "short v3 block")
                blocks += out.tell().to_bytes(5, "little") + entry[5:]
                out.write(block)
        check(out.tell() <= toc.partition_size, "partition overflow")
    put("<I", index, 28, len(blocks)//12)
    path.write_bytes(index + blocks + tail)
    with ue4.container(path, None) as result:
        ue4.verify(store, result, changes, digests)

    def pair_size(p):
        return p.stat().st_size + p.with_suffix(".ucas").stat().st_size

    before, after = pair_size(source), pair_size(path)
    check(after < before, "v3 replacement pair would not shrink")
    print(f"Verified {len(changes)} UE4 textures, pair {before} -> {after} bytes")


def run_v3(args, cap):
    # Lazy import keeps the legacy v8 tool standalone.
    original_path = sys.path.copy()
    try:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import o2n_ue_tex_downscale as ue4
    finally:
        sys.path[:] = original_path
    with ue4.container(args.source.with_name("global.utoc"), None) as global_store:
        cls = ue4.texture_class(global_store)
    with ue4.container(args.source, None) as store:
        ue4.validate_writer(store)
        check(not store.toc.encrypted, "encrypted UE4 container")
        end = 0
        for base, length in sorted(store.spans):
            check(length and base >= end and base+length <= store.toc.block_count*store.toc.block_size,
                  "overlapping or invalid UE4 chunk span")
            end = base+length
        header, data, offsets = ue4.header_entries(store)
        paths = {name: i for i, name in store.paths.items()}
        check(len(paths) == len(store.paths), "ambiguous paths")
        changes = {}

        def transform(i):
            key = store.ids[i]
            check(key[8:] == bytes(3)+b"\x02" and key[:8] in offsets, "bad-chunk")
            at = offsets[key[:8]]
            check(unpack("<QII", data, at) == (store.spans[i][1], 1, 1), "bad-package-store")
            raw, record = single_v3(ue4, store.read(i), cls, cap, args.verify or not args.dry_run)
            changes[i] = record
            put("<Q", data, at, len(raw))
            return raw

        singles = single_candidates(args.single_mip, paths, store.ids, store.spans.__getitem__, transform)
        if args.dry_run:
            for _ in singles:
                pass
            return
        check(not args.out.exists() and not args.out.resolve().is_relative_to(args.source.resolve().parent),
              "choose an unused v3 output directory outside the source directory")
        args.out.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=args.out.parent, prefix=".ue4-") as tmp:
            staged = {}
            for name, raw, _ in singles:
                i = paths[name]
                staged[i] = Path(tmp) / str(i)
                staged[i].write_bytes(raw)
            check(changes, "no matches")
            staged[header] = Path(tmp) / str(header)
            staged[header].write_bytes(data)
            path = Path(tmp) / "pair" / args.source.name
            path.parent.mkdir()
            write_v3(ue4, store, args.source, path, changes, staged)
            path.parent.rename(args.out)


def map_candidates(a, prefix, excluded=()):
    names = [p for p in a.paths if p.startswith(prefix) and p.endswith("_BuiltData.ubulk")]
    for p in sorted(names, key=lambda name: -a.span(a.paths[name])[1]):
        name = p[:-5]+"uasset"
        if a.ids[a.paths[name]][:8] in excluded:
            continue
        new, bulk, counts = built_data(a.read(a.paths[name]), a.read(a.paths[p]), True)
        if sum(counts):
            print(name, "light/shadow", *counts, flush=True)
            yield name, new, bulk


def aligned(n):
    return (n+15) & ~15


def assemble(a, out, singles, maps, suffix="_999_P", excluded_containers=()):
    check(re.fullmatch(r"_[0-9]+_P", suffix), "expected patch suffix _<number>_P")
    path = out / (a.path.stem + suffix + ".utoc")
    check(not any(path.with_suffix(ext).exists() for ext in (".utoc", ".ucas", ".pak")),
          "patch exists, use a fresh output directory")
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out, prefix=".ue-chunks-") as tmp:
        _assemble(a, path, singles, maps, excluded_containers, Path(tmp))


def _assemble(a, path, singles, maps, excluded_containers, scratch):
    out = path.parent
    assets = {}
    container = hashlib.sha256(a.container + path.stem.encode()).digest()[:8]
    check(container != a.container and container not in excluded_containers, "container ID collision")
    header = a.read(a.header)
    store = records(header, a.container, a.package_ids())
    entries = {}
    size = before = 0
    # Choose a descending prefix of complete map pairs. Reserve the exact
    # padded package store as it grows, never split a pair across containers.
    for optional, source in ((False, singles), (True, maps)):
        for name, data, bulk in source:
            pairs = [(name, data)]
            if bulk:
                pairs.append((name[:-6]+"ubulk", bulk))
            key = a.ids[a.paths[name]][:8]
            check(key not in entries, "duplicate package")
            extra = sum(aligned(len(payload)) for _, payload in pairs)
            proposed = dict(entries)
            proposed[key] = store[key]
            projected = size + extra + aligned(len(container_header(container, proposed)))
            if optional and projected >= (18 << 30)//10:
                print("Map budget reached before", name, projected)
                break
            check(projected < 2 << 30, "patch exceeds 2 GiB")
            entries = proposed
            size += extra
            for file, payload in pairs:
                i = a.paths[file]
                before += a.span(i)[1]
                # Never use an archive-supplied path for a host file name.
                staged = scratch / str(len(assets))
                staged.write_bytes(payload)
                assets[file] = a.ids[i], ChunkInfo(len(payload), digest(payload), staged)
            del pairs, data, bulk, payload
    check(entries, "no matches")
    print(f"{len(entries)} packages: {before} -> {sum(len(v) for _, v in assets.values())} bytes")
    with tempfile.TemporaryDirectory(dir=out, prefix=".ue-trim-") as tmp:
        staged = Path(tmp) / path.name
        write(staged, a.root, container, entries, assets)
        verify(staged, assets, entries)
        # Publish the discovery Pak last. Never replace a concurrent build.
        published = []
        try:
            for ext in (".ucas", ".utoc", ".pak"):
                src, dst = staged.with_suffix(ext), path.with_suffix(ext)
                if os.name == "nt":
                    src.rename(dst)  # Windows rename refuses existing files, including on SD.
                else:
                    os.link(src, dst)
                published.append(dst)
        except BaseException:
            for dst in reversed(published):
                dst.unlink(missing_ok=True)
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--patch-suffix", default="_999_P", help="patch suffix (default _999_P)")
    parser.add_argument("--exclude-utoc", type=Path, action="append", default=[],
                        help="skip packages in this container (repeatable)")
    parser.add_argument("--drop")
    parser.add_argument("--bgra-prefix")
    parser.add_argument("--bgra-min-mib", type=int, default=16)
    parser.add_argument("--portrait-prefix")
    parser.add_argument("--map-prefix", help="experimental BuiltData trimming (off by default)")
    parser.add_argument("--single-mip", action="append", metavar="PATH",
                        help="exact reviewed static sRGB .uasset path (repeatable, Pillow 13)")
    parser.add_argument("--max-size", type=int, help="single-mip longest side cap (default 1024)")
    parser.add_argument("--linear-ue4", action="store_true",
                        help="confirm tight linear UE4.27 v3 layout, write full replacement pair")
    parser.add_argument("--dry-run", action="store_true", help="report single-mip candidates without writing")
    parser.add_argument("--verify", action="store_true",
                        help="check pixel round trip during dry run, or verify existing v8 patch if no --out")
    args = parser.parse_args()
    if args.single_mip:
        if any((args.drop, args.bgra_prefix, args.portrait_prefix, args.map_prefix)):
            parser.error("use --single-mip separately from legacy selection flags")
        if not (args.out or args.dry_run):
            parser.error("--single-mip requires --dry-run or --out")
        if any(not p.endswith(".uasset") or re.search(r"[*?\[\\]", p) for p in args.single_mip):
            parser.error("provide exact slash-separated .uasset paths")
        cap = 1024 if args.max_size is None else args.max_size
        if not 1 <= cap <= 8192:
            parser.error("--max-size must be 1..8192")
        if args.linear_ue4:
            if args.exclude_utoc or args.patch_suffix != "_999_P" or args.source.suffix != ".utoc":
                parser.error("--linear-ue4 requires a source .utoc without v8 patch options")
            return run_v3(args, cap)
    elif args.dry_run or args.linear_ue4 or args.max_size is not None:
        parser.error("--dry-run, --linear-ue4 and --max-size require --single-mip")
    if args.out or args.dry_run:
        a = Store(args.source)
        excluded = set()
        containers = set()
        for path in args.exclude_utoc:
            previous = Store(path)
            excluded.update(previous.package_ids())
            containers.add(previous.container)
        if args.single_mip:
            def transform(i):
                check(a.ids[i][8:] == bytes(3)+b"\x01", "bad-chunk")
                return single_v8(a.read(i), cap, args.verify or not args.dry_run)

            singles = single_candidates(args.single_mip, a.paths, a.ids, a.span, transform, excluded)
            if args.dry_run:
                for _ in singles:
                    pass
                return
        else:
            singles = collect(a, args.drop, args.bgra_prefix, args.portrait_prefix,
                              args.bgra_min_mib, excluded)
        maps = map_candidates(a, args.map_prefix, excluded) if args.map_prefix else ()
        assemble(a, args.out, singles, maps, args.patch_suffix, containers)
    elif args.verify:
        verify(args.source)
    else:
        parser.error("provide --out or --verify")


if __name__ == "__main__":
    main()
