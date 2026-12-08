#!/usr/bin/env python3
"""Mockup | LuxTerm render, side by side, with a per-screen difference figure.
Usage: compare.py OUTDIR   (OUTDIR holds luxterm-sim's PNGs; writes 00-compare.png, compare.txt)"""
import os, sys
import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
MOCK = os.path.join(HERE, "../../../../scratchpad/luxmenu-mockups")
PAIRS = [("02-terminal-waiting", "01-waiting"), ("03-terminal-one", "02-one"), ("04-terminal-two", "03-two"),
         ("05-terminal-grid", "04-grid"), ("06-terminal-many", "05-many")]

out = sys.argv[1] if len(sys.argv) > 1 else "."
rows, lines = [], []
for m, r in PAIRS:
    a = Image.open(os.path.join(MOCK, m + ".png")).convert("RGB")
    b = Image.open(os.path.join(out, r + ".png")).convert("RGB")
    x, y = np.asarray(a, np.int16), np.asarray(b, np.int16)
    d = np.abs(x - y).max(axis=2)
    lum = lambda z: (0.2126 * z[..., 0] + 0.7152 * z[..., 1] + 0.0722 * z[..., 2]) / 255
    line = "%-20s vs %-11s  pixels differing >24: %5.2f %%   mean |d| %.2f   mean luminance %.1f %% / %.1f %%" % (
        m, r, 100 * (d > 24).mean(), d.mean(), 100 * lum(x).mean(), 100 * lum(y).mean())
    lines.append(line)
    print(line)
    pair = Image.new("RGB", (1280 * 2 + 16, 720 + 40), (30, 30, 30))
    pair.paste(a, (0, 40)); pair.paste(b, (1296, 40))
    dr = ImageDraw.Draw(pair)
    dr.text((10, 12), "mockup " + m, fill=(220, 220, 220)); dr.text((1306, 12), "luxterm-sim " + r, fill=(220, 220, 220))
    rows.append(pair.resize((pair.width // 2, pair.height // 2), Image.LANCZOS))
sheet = Image.new("RGB", (rows[0].width, sum(r.height for r in rows)), (30, 30, 30))
yy = 0
for r in rows:
    sheet.paste(r, (0, yy)); yy += r.height
sheet.save(os.path.join(out, "00-compare.png"))
open(os.path.join(out, "compare.txt"), "w").write("\n".join(lines) + "\n")
