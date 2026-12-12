"""Rasterization shared by the two on-device dictionary glyph formats."""
from pathlib import Path
from PIL import Image, ImageDraw

FONT = Path(__file__).resolve().parents[1] / "vendor/NotoSansJP-Regular.otf"


TEXT_SIZE = 30


def glyph_tile(font, character):
    # Allow full descenders in Latin and Greek while keeping Japanese centered.
    ink = Image.new("L", (60, 60))
    ImageDraw.Draw(ink).text((30, 30), character, anchor="mm", font=font, fill=255)
    baseline_offset = -3 if ord(character) < 0x0400 else 0
    top = 16 - baseline_offset
    bounds = ink.getbbox()
    left = 16
    if bounds:
        x0, y0, x1, y1 = bounds
        if x1-x0 > 28 or y1-y0 > 28:
            glyph = ink.crop(bounds)
            glyph.thumbnail((28, 28), Image.Resampling.BOX)
            tile = Image.new("L", (28, 28))
            dx = max(0, min(28-glyph.width, x0-left))
            dy = max(0, min(28-glyph.height, y0-top))
            tile.paste(glyph, (dx, dy))
            return tile
        top = max(y1 - 28, min(top, y0))
        left = max(x1 - 28, min(left, x0))
    return ink.crop((left, top, left + 28, top + 28))
