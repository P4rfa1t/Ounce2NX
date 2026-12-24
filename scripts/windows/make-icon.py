#!/usr/bin/env python3
"""Draws the desktop app's icons, src/gui/ounce2nx.ico (Windows) and
ounce2nx.icns (macOS): the two consoles of the logo on a dark plate, every
size drawn for itself on whole pixels (a shrunk picture blurs). Run it after a
change of the drawing; needs Pillow and scripts/fetch-fonts.sh.

usage: python3 scripts/windows/make-icon.py [preview.png]
"""
import io
import os
import struct
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FONT = os.path.join(ROOT, "external", "fonts", "IBMPlexSans-SemiBold.ttf")
OUT = os.path.join(ROOT, "src", "gui", "ounce2nx.ico")
OUT_MAC = os.path.join(ROOT, "src", "gui", "ounce2nx.icns")
TOP, BOTTOM = (30, 45, 43), (17, 21, 24)
WHITE, GREEN = (236, 241, 241), (62, 207, 172)
SMOOTH = 8
# size: a console's width and height, the front one's offset, the line, the
# digits' font size (0: none, too small to read)
SIZES = {
    16: (8, 6, 5, 4, 1, 0),
    20: (10, 7, 6, 5, 1, 0),
    24: (13, 9, 7, 6, 1, 0),
    32: (18, 12, 10, 8, 1, 9),
    40: (22, 15, 12, 10, 2, 11),
    48: (25, 17, 13, 11, 2, 13),
    64: (32, 21, 18, 15, 2, 16),
    128: (60, 39, 32, 27, 3.5, 29),
    256: (117, 76, 64, 54, 6, 56),
    # macOS's: its icons leave a border free, so the plate is 13/16 of the
    # picture (832 of 1024 pixels).
    26: (13, 9, 7, 6, 1, 0),
    52: (27, 18, 14, 12, 2, 14),
    104: (48, 31, 26, 22, 3, 23),
    208: (95, 62, 52, 44, 5, 45),
    416: (190, 123, 104, 88, 10, 91),
    832: (380, 247, 208, 176, 20, 182),
}
WINDOWS = (16, 20, 24, 32, 40, 48, 64, 128, 256)
# The picture's name in an .icns file: its size (a name for a Retina screen
# is one of half the points).
MACOS = (("ic11", 32), ("ic12", 64), ("ic07", 128), ("ic13", 256), ("ic08", 256),
         ("ic14", 512), ("ic09", 512), ("ic10", 1024))


def draw(size):
    w, h, dx, dy, line, font = SIZES[size]
    k = SMOOTH
    n = size * k
    fill = Image.new("RGB", (1, n))
    for y in range(n):
        t = y / (n - 1)
        fill.putpixel((0, y), tuple(round(a + (b - a) * t) for a, b in zip(TOP, BOTTOM)))
    im = fill.resize((n, n))
    d = ImageDraw.Draw(im)
    x0, y0 = (size - w - dx) // 2, (size - h - dy) // 2
    # The back console's digit stands in the part the front one leaves free.
    for x, y, color, digit, at in ((x0, y0, WHITE, "2", (0.4, 0.44)),
                                   (x0 + dx, y0 + dy, GREEN, "1", (0.5, 0.5))):
        box = (x * k, y * k, (x + w) * k - 1, (y + h) * k - 1)
        inside = fill.getpixel((0, round((y + h / 2) * k)))
        d.rounded_rectangle(box, max(1.5, h * 0.2) * k, fill=inside, outline=color,
                            width=round(line * k))
        if font:
            d.text(((x + w * at[0]) * k, (y + h * at[1]) * k), digit, fill=color, anchor="mm",
                   font=ImageFont.truetype(FONT, font * k))
    plate = Image.new("L", (n, n), 0)
    ImageDraw.Draw(plate).rounded_rectangle((0, 0, n - 1, n - 1), size * 0.18 * k, fill=255)
    im.putalpha(plate)
    return im.resize((size, size), Image.BOX)


def bitmap(im):
    """An icon entry as Windows has always read it: a bitmap of 32 bits a
    pixel, bottom row first, with an empty mask."""
    w, h = im.size
    r, g, b, a = im.split()
    rows = Image.merge("RGBA", (b, g, r, a)).transpose(Image.FLIP_TOP_BOTTOM).tobytes()
    mask = bytes(((w + 31) // 32) * 4 * h)
    return struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, len(rows) + len(mask),
                       0, 0, 0, 0) + rows + mask


def write_macos():
    parts = b""
    for name, size in MACOS:
        im = Image.new("RGBA", (size, size), (0, 0, 0, 0))
        plate = draw(size * 13 // 16)
        im.paste(plate, ((size - plate.width) // 2,) * 2)
        png = io.BytesIO()
        im.save(png, "PNG", optimize=True)
        parts += name.encode() + struct.pack(">I", 8 + len(png.getvalue())) + png.getvalue()
    with open(OUT_MAC, "wb") as f:
        f.write(b"icns" + struct.pack(">I", 8 + len(parts)) + parts)
    print("make-icon: %s (%d bytes)" % (os.path.relpath(OUT_MAC, ROOT), os.path.getsize(OUT_MAC)))


def main():
    write_macos()
    entries = []
    for size in WINDOWS:
        im = draw(size)
        if size >= 128:
            png = io.BytesIO()
            im.save(png, "PNG", optimize=True)
            entries.append((size, png.getvalue(), im))
        else:
            entries.append((size, bitmap(im), im))
    with open(OUT, "wb") as f:
        f.write(struct.pack("<HHH", 0, 1, len(entries)))
        at = 6 + 16 * len(entries)
        for size, data, _ in entries:
            f.write(struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), at))
            at += len(data)
        for _, data, _ in entries:
            f.write(data)
    print("make-icon: %s (%d bytes)" % (os.path.relpath(OUT, ROOT), os.path.getsize(OUT)))
    if len(sys.argv) > 1:
        sheet = Image.new("RGB", (1200, 560), (243, 243, 243))
        ImageDraw.Draw(sheet).rectangle((600, 0, 1200, 560), fill=(32, 32, 32))
        for side in (0, 600):
            x = side + 10
            for size, _, im in entries[:7]:
                sheet.paste(im, (x, 10), im)
                x += size + 12
            sheet.paste(entries[-1][2], (side + 330, 100), entries[-1][2])
            sheet.paste(entries[-2][2], (side + 190, 100), entries[-2][2])
            for i, y in ((0, 100), (3, 370)):
                im = entries[i][2]
                big = im.resize((im.width * (10 if i == 0 else 5),) * 2, Image.NEAREST)
                sheet.paste(big, (side + 10, y), big)
        sheet.save(sys.argv[1])


if __name__ == "__main__":
    main()
