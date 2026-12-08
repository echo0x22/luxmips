#!/usr/bin/env python3
"""Contact sheet of simulated screens: sheet.py OUT.png COLS WIDTH DIR... (PNG files, sorted)."""
import sys, os, glob
from PIL import Image, ImageDraw, ImageFont
out, cols, tw = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
files = []
for d in sys.argv[4:]:
    files += sorted(glob.glob(os.path.join(d, "*.png"))) if os.path.isdir(d) else [d]
th, pad, cap = tw * 9 // 16, 12, 26
rows = (len(files) + cols - 1) // cols
im = Image.new("RGB", (cols * (tw + pad) + pad, rows * (th + cap + pad) + pad), (14, 12, 10))
d = ImageDraw.Draw(im)
try:
    f = ImageFont.truetype("/usr/share/fonts/inter/InterVariable.ttf", 16)
except OSError:
    f = None
for i, p in enumerate(files):
    x, y = pad + (i % cols) * (tw + pad), pad + (i // cols) * (th + cap + pad)
    im.paste(Image.open(p).convert("RGB").resize((tw, th), Image.LANCZOS), (x, y))
    d.text((x, y + th + 4), os.path.basename(os.path.dirname(p)) + "/" + os.path.basename(p)[:-4], fill=(190, 172, 148), font=f)
im.save(out)
