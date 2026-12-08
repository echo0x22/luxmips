#!/usr/bin/env python3
"""Finish the README's raster pictures: rounded corners, a soft shadow and a caption under each
screenshot (baked in, so the page needs no table grid), and rounded frames for the animation.

    readme_tiles.py tiles SHOTDIR OUTDIR        SHOTDIR/<name>.png -> OUTDIR/<name>.webp (TILES below)
    readme_tiles.py frames INDIR OUTDIR         every PNG frame -> a 960x540 rounded RGBA frame

Transparent outside the card, so it sits on GitHub's light and dark pages alike; the caption grey
reads on both.
"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter, ImageFont

TILES = {  # name: caption
    "home": "Home: one ray per section",
    "sound": "Sound, with the measured speaker curve",
    "games": "Native games and emulators in one list",
    "apps": "Apps, grouped",
    "picture": "Picture: white balance, keystone",
    "cast": "Cast: one screen for every sender",
    "files": "Files: USB stick, phone, media",
    "languages": "26 interface languages",
    "ambient": "Ambient clock when idle",
    "chess": "Chess",
    "blocks": "Blocks",
    "mines": "Mines",
    "snake": "Snake",
}
W, H, R, PAD, CAP = 960, 540, 22, 18, 110
GREY = (138, 135, 148, 255)
FONT = "/usr/share/fonts/inter/InterVariable.ttf"


def font(size):
    f = ImageFont.truetype(FONT, size)
    try:
        f.set_variation_by_name("Medium")
    except (OSError, ValueError):
        pass
    return f


def rounded(img, radius=R):
    mask = Image.new("L", img.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, img.width - 1, img.height - 1), radius, fill=255)
    out = img.convert("RGBA")
    out.putalpha(mask)
    return out


def card(img, caption=None):
    shot = rounded(img.convert("RGB").resize((W, H), Image.LANCZOS))
    total_h = H + 2 * PAD + (CAP if caption else 0)
    out = Image.new("RGBA", (W + 2 * PAD, total_h), (0, 0, 0, 0))
    shadow = Image.new("RGBA", out.size, (0, 0, 0, 0))
    ImageDraw.Draw(shadow).rounded_rectangle((PAD, PAD + 6, PAD + W, PAD + H + 6), R, fill=(0, 0, 0, 90))
    out.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(9)))
    out.alpha_composite(shot, (PAD, PAD))
    edge = Image.new("RGBA", out.size, (0, 0, 0, 0))  # a hairline, so the card has an edge on dark pages too
    ImageDraw.Draw(edge).rounded_rectangle((PAD, PAD, PAD + W - 1, PAD + H - 1), R, outline=(150, 146, 160, 90), width=2)
    out.alpha_composite(edge)
    if caption:
        d = ImageDraw.Draw(out)
        f = font(44 if len(caption) > 12 else 72)  # short game names are shown four to a row
        tw = d.textlength(caption, font=f)
        d.text(((out.width - tw) / 2, PAD + H + 20), caption, font=f, fill=GREY)
    return out


def main():
    mode, src, dst = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    dst.mkdir(parents=True, exist_ok=True)
    if mode == "tiles":
        for name, caption in TILES.items():
            p = src / f"{name}.png"
            if p.exists():
                card(Image.open(p), caption).save(dst / f"{name}.webp", quality=84, method=6)
    elif mode == "frames":
        for p in sorted(src.glob("*.png")):
            card(Image.open(p)).save(dst / p.name)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
