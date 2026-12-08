#!/usr/bin/env python3
"""Sheets for review: the approved mockups next to the simulated screens (00-compare-mockups.png)
and every simulated screen (00-contact-sheet.png), plus a per-screen difference figure.
  compare.py OUT_DIR MOCKUP_DIR"""
import os, sys, glob
import numpy as np
from PIL import Image, ImageDraw, ImageFont

out, mock = sys.argv[1], sys.argv[2]
PAIRS = [("01-home", "plane/01-home"), ("07-apps", "plane/04-apps-games"), ("08-cast-phone", "plane/19-cast"),
         ("10-hdmi-laptop", "plane/20-hdmi"), ("11-media-browser", "plane/22-media-files"),
         ("12-settings-picture", "plane/10-settings-picture-keystone"), ("13-settings-system", "plane/12-settings-system-vendor"),
         ("14-settings-about", "plane/15-settings-about"), ("15-ambient", "plane/30-ambient"),
         ("16-quick-panel", "plane/27-quick-panel")]
try:
    F = ImageFont.truetype("/usr/share/fonts/inter/InterVariable.ttf", 20)
    FB = ImageFont.truetype("/usr/share/fonts/inter/InterVariable.ttf", 30)
except OSError:
    F = FB = None
W, H, pad, cap = 640, 360, 20, 34

def load(p):
    return Image.open(p).convert("RGB")

rows = len(PAIRS)
sheet = Image.new("RGB", (2 * W + 3 * pad, 70 + rows * (H + cap + pad) + pad), (14, 12, 10))
d = ImageDraw.Draw(sheet)
d.text((pad, 20), "LuxMenu: mockup (left) vs simulation of the device build (right)",
       fill=(255, 240, 218), font=FB)
report = []
for i, (m, s) in enumerate(PAIRS):
    y = 70 + i * (H + cap + pad)
    a, b = load(os.path.join(mock, m + ".png")), load(os.path.join(out, s + ".png"))
    sheet.paste(a.resize((W, H), Image.LANCZOS), (pad, y))
    sheet.paste(b.resize((W, H), Image.LANCZOS), (2 * pad + W, y))
    diff = np.abs(np.asarray(a, np.int16) - np.asarray(b, np.int16)).max(axis=2)
    share = (diff > 24).mean() * 100
    report.append("%-22s %-40s %5.1f %% of pixels differ by more than 24 levels" % (m, s, share))
    d.text((pad, y + H + 6), "mockup " + m, fill=(190, 172, 148), font=F)
    d.text((2 * pad + W, y + H + 6), "simulation " + s + "   (%.1f %% px differ > 24)" % share, fill=(190, 172, 148), font=F)
sheet.save(os.path.join(out, "00-compare-mockups.png"))
open(os.path.join(out, "00-compare-mockups.txt"), "w").write("\n".join(report) + "\n")

files = sorted(glob.glob(os.path.join(out, "plane", "*.png"))) + sorted(glob.glob(os.path.join(out, "ru", "*.png")))
cols, tw = 5, 384
th = tw * 9 // 16
cs = Image.new("RGB", (cols * (tw + 12) + 12, 60 + ((len(files) + cols - 1) // cols) * (th + 30 + 12) + 12), (14, 12, 10))
d = ImageDraw.Draw(cs)
d.text((12, 14), "LuxMenu host simulation: every scripted state (plane mode; ru = Russian app names)", fill=(255, 240, 218), font=FB)
for i, p in enumerate(files):
    x, y = 12 + (i % cols) * (tw + 12), 60 + (i // cols) * (th + 30 + 12)
    cs.paste(load(p).resize((tw, th), Image.LANCZOS), (x, y))
    d.text((x, y + th + 4), os.path.basename(os.path.dirname(p)) + "/" + os.path.basename(p)[:-4], fill=(190, 172, 148), font=F)
cs.save(os.path.join(out, "00-contact-sheet.png"))
print("\n".join(report))
