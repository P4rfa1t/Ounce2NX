#!/usr/bin/env python3
"""Make original Ounce2NX compatibility-wrapper icons, not game artwork.

Install Pillow locally; choose a directory containing the requested fonts.
Output is a private, new directory suitable for the packer's icon_dir.
"""
import argparse
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


LABELS = {
    'AmericanEnglish': (('SPLATOON', 'RAIDERS'), 'segoeuib.ttf'),
    'Japanese': (('スプラトゥーン', 'レイダース'), 'msgothic.ttc'),
    'Korean': (('스플래툰', '레이더스'), 'malgun.ttf'),
    'TraditionalChinese': (('斯普拉遁', '塗擊隊'), 'msjh.ttc'),
    'SimplifiedChinese': (('斯普拉遁', '涂击队'), 'msyh.ttc'),
}


def make_icon(labels, font_path, brand_path, path):
    # Draw at 2x for clean edges on the HOME screen. No imported game art.
    image = Image.new('RGB', (512, 512), '#182529')
    draw = ImageDraw.Draw(image)
    draw.rounded_rectangle((74, 42, 300, 206), radius=33, outline='#f1f5f4', width=14)
    draw.rounded_rectangle((212, 118, 438, 282), radius=33, outline='#42d5b4', width=14)
    number = ImageFont.truetype(str(brand_path), 74)
    draw.text((187, 124), '2', font=number, fill='#f1f5f4', anchor='mm')
    draw.text((325, 200), '1', font=number, fill='#42d5b4', anchor='mm')
    for y, label in zip((326, 385), labels):
        for size in range(52, 23, -1):
            font = ImageFont.truetype(str(font_path), size)
            if draw.textlength(label, font=font) <= 444:
                break
        draw.text((256, y), label, font=font, fill='#f1f5f4', anchor='mm')
    brand = ImageFont.truetype(str(brand_path), 32)
    draw.text((256, 462), 'OUNCE2NX', font=brand, fill='#42d5b4', anchor='mm')
    image.resize((256, 256), Image.Resampling.LANCZOS).save(path, format='JPEG',
                                                           quality=93, progressive=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--fonts', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    args = parser.parse_args()
    brand = args.fonts / 'segoeuib.ttf'
    for _, font in LABELS.values():
        if not (args.fonts / font).is_file():
            parser.error('missing font ' + font)
    args.out.mkdir(parents=True, exist_ok=False)
    for language, (labels, font) in LABELS.items():
        make_icon(labels, args.fonts / font, brand, args.out / ('icon_' + language + '.dat'))


if __name__ == '__main__':
    main()
