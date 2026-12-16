#!/usr/bin/env python3
"""renders spiral's own icon in the ios 5 settings style: brushed metal tile, mint glossy spiral.

everything is drawn from geometry at a large size and scaled down, so the output is reproducible
and contains no third party artwork. usage: make_icon.py OUT_DIR [--readme FILE] [--preview FILE]
"""
from __future__ import annotations

import argparse
import math
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

S = 1024  # master canvas; every measure below is a fraction of it
MINT_LIGHT = (152, 236, 200)
MINT = (62, 180, 137)
MINT_DEEP = (24, 112, 82)

# sizes: settings row on non retina and retina devices, and the package manager icon
OUTPUTS = {"icon.png": 29, "icon@2x.png": 58, "package-icon.png": 64}


def rounded_mask(inset: float, radius: float) -> Image.Image:
    m = Image.new("L", (S, S), 0)
    i = int(S * inset)
    ImageDraw.Draw(m).rounded_rectangle((i, i, S - 1 - i, S - 1 - i), radius=int(S * radius), fill=255)
    return m


def vertical(top: tuple, bottom: tuple) -> Image.Image:
    col = Image.new("RGB", (1, S))
    for y in range(S):
        t = y / (S - 1)
        col.putpixel((0, y), tuple(int(a + (b - a) * t) for a, b in zip(top, bottom)))
    return col.resize((S, S))


def brushed_metal() -> Image.Image:
    """light grey base with the angular sheen of spun aluminium, brightest along one diagonal."""
    base = vertical((236, 237, 240), (178, 182, 189))
    small = 256
    sheen = Image.new("L", (small, small))
    c = (small - 1) / 2
    for y in range(small):
        for x in range(small):
            a = math.atan2(y - c, x - c)
            sheen.putpixel((x, y), int(128 + 70 * math.cos(2 * (a + math.pi / 4)) + 18 * math.cos(6 * a)))
    sheen = sheen.resize((S, S), Image.BICUBIC).filter(ImageFilter.GaussianBlur(S * 0.01))
    lit = Image.merge("RGB", [ImageChops.add(ch, sheen, scale=1.0, offset=-128) for ch in base.split()])
    return lit


def spiral_mask(turns: float = 1.85, width: float = 0.088) -> Image.Image:
    """archimedean spiral stamped with discs, so the stroke has even width and round caps."""
    m = Image.new("L", (S, S), 0)
    d = ImageDraw.Draw(m)
    cx = cy = S / 2
    r0, r1 = S * 0.045, S * 0.30
    w = S * width / 2
    steps = 3000
    for i in range(steps + 1):
        t = i / steps
        a = -math.pi / 2 + t * turns * 2 * math.pi
        r = r0 + (r1 - r0) * t
        x, y = cx + r * math.cos(a), cy + r * math.sin(a)
        d.ellipse((x - w, y - w, x + w, y + w), fill=255)
    # a spiral's outline is lopsided around its start point, so centre it by its bounding box
    l, t, r, b = m.getbbox()
    return ImageChops.offset(m, int(S / 2 - (l + r) / 2), int(S / 2 - (t + b) / 2))


def render() -> Image.Image:
    tile = rounded_mask(0.02, 0.17)
    icon = Image.new("RGBA", (S, S), (0, 0, 0, 0))

    # dark rim, then the metal face inset inside it
    icon.paste((88, 92, 102, 255), (0, 0), tile)
    face = rounded_mask(0.034, 0.158)
    icon.paste(brushed_metal(), (0, 0), face)

    # top half gloss, the soft reflection every ios 5 tile carries
    gloss = Image.new("L", (S, S), 0)
    ImageDraw.Draw(gloss).ellipse((-S * 0.4, -S * 0.95, S * 1.4, S * 0.48), fill=70)
    gloss = ImageChops.multiply(gloss.filter(ImageFilter.GaussianBlur(S * 0.02)), face)
    icon.paste((255, 255, 255, 255), (0, 0), gloss)

    spiral = spiral_mask()

    # engraved look: a light edge below and a dark edge above the mark
    for dy, color, alpha in ((S * 0.012, (255, 255, 255), 150), (-S * 0.008, (20, 40, 34), 120)):
        edge = ImageChops.offset(spiral, 0, int(dy)).filter(ImageFilter.GaussianBlur(S * 0.004))
        edge = edge.point(lambda v, a=alpha: v * a // 255)
        icon.paste(color + (255,), (0, 0), edge)

    # mint body: deep outline, then a vertical gradient fill, then a gloss on its upper half
    icon.paste(MINT_DEEP + (255,), (0, 0), spiral)
    inner = spiral.filter(ImageFilter.MinFilter(int(S * 0.012) * 2 + 1))
    fill = vertical(MINT_LIGHT, MINT)
    icon.paste(fill, (0, 0), inner)
    shine = Image.new("L", (S, S), 0)
    ImageDraw.Draw(shine).rectangle((0, 0, S, S * 0.5), fill=90)
    shine = ImageChops.multiply(shine.filter(ImageFilter.GaussianBlur(S * 0.06)), inner)
    icon.paste((255, 255, 255, 255), (0, 0), shine)
    return icon


def write(out_dir: Path, preview: Path | None, readme: Path | None = None) -> None:
    master = render()
    out_dir.mkdir(parents=True, exist_ok=True)
    for name, size in OUTPUTS.items():
        master.resize((size, size), Image.LANCZOS).save(out_dir / name, optimize=True)
    if readme:
        # twice the displayed size so it stays sharp on high density screens
        master.resize((256, 256), Image.LANCZOS).save(readme, optimize=True)
    if preview:
        sheet = Image.new("RGBA", (900, 420), (239, 239, 244, 255))
        sheet.alpha_composite(master.resize((340, 340), Image.LANCZOS), (30, 40))
        x = 420
        for size in (64, 58, 29):
            sheet.alpha_composite(master.resize((size, size), Image.LANCZOS), (x, 180 - size // 2))
            x += size + 40
        row = Image.new("RGBA", (420, 44), (255, 255, 255, 255))
        row.alpha_composite(master.resize((29, 29), Image.LANCZOS), (14, 7))
        ImageDraw.Draw(row).text((56, 16), "Spiral", fill=(0, 0, 0, 255))
        sheet.alpha_composite(row, (420, 300))
        sheet.save(preview)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("out_dir", type=Path)
    p.add_argument("--preview", type=Path)
    p.add_argument("--readme", type=Path)
    a = p.parse_args()
    write(a.out_dir, a.preview, a.readme)
