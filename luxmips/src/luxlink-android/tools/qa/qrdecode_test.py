#!/usr/bin/env python3
"""The scanner's decoder (zxing-cpp, the same library and options as QrScanActivity) against the
projector's pairing code photographed badly: small, blurred, low contrast, inverted (the menu
draws light modules on dark), turned, in perspective, through moiré, as a poor JPEG, with glare.

    python3 -m venv v && v/bin/pip install zxing-cpp segno pillow numpy && v/bin/python qrdecode_test.py [OUTDIR]
"""
import io, math, random, sys
import numpy as np
import segno, zxingcpp
from PIL import Image, ImageDraw, ImageFilter, ImageOps

random.seed(7)
TOKEN = "".join(random.choice("0123456789abcdef") for _ in range(32))
URL = "http://luxmips.local/#t=" + TOKEN
HC = "http://hclink/?m=p2p&n=VF%20320&a=aa:bb:cc:dd:ee:ff#x"   # a HiChip receiver's code (HcQr), recognised too

def render(text, scale=8, border=4):
    b = io.BytesIO(); segno.make(text, error="m").save(b, kind="png", scale=scale, border=border); b.seek(0)
    return Image.open(b).convert("L")

def on_wall(img, w=900, h=700):
    """The code as a photo of a wall: grey background, the code somewhere in it."""
    bg = Image.new("L", (w, h), 128)
    bg.paste(img, ((w - img.width) // 2, (h - img.height) // 2))
    return bg

def perspective(img, k=0.25):
    w, h = img.size
    src = [(0, 0), (w, 0), (w, h), (0, h)]
    dst = [(w * k, h * 0.05), (w * (1 - k * 0.3), 0), (w, h), (0, h * (1 - 0.08))]
    A = []; B = []
    for (x, y), (u, v) in zip(dst, src):
        A += [[x, y, 1, 0, 0, 0, -u * x, -u * y], [0, 0, 0, x, y, 1, -v * x, -v * y]]; B += [u, v]
    coef = np.linalg.solve(np.array(A), np.array(B))
    return img.transform((w, h), Image.PERSPECTIVE, tuple(coef), Image.BILINEAR, fillcolor=128)

def moire(img, period=3.3, amp=55):
    a = np.asarray(img).astype(np.float32)
    yy, xx = np.mgrid[0:a.shape[0], 0:a.shape[1]]
    a += amp * np.sin(2 * math.pi * (xx * math.cos(0.3) + yy * math.sin(0.3)) / period)
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))

def contrast(img, lo, hi):
    a = np.asarray(img).astype(np.float32) / 255
    return Image.fromarray((lo + a * (hi - lo)).astype(np.uint8))

def noise(img, sigma=28):
    a = np.asarray(img).astype(np.float32) + np.random.default_rng(1).normal(0, sigma, np.asarray(img).shape)
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))

def jpeg(img, q=18):
    b = io.BytesIO(); img.save(b, "JPEG", quality=q); b.seek(0); return Image.open(b).convert("L")

def glare(img):
    """A lamp's reflection on a glossy screen: a washed-out spot over data modules (not a finder
    pattern: no decoder reads a code with a corner missing), within the M level's 15 % repair."""
    g = img.convert("L").copy(); d = ImageDraw.Draw(g)
    w, h = g.size; cx, cy = w / 2 - 40, h / 2 + 10         # left of the alignment pattern
    d.ellipse((cx - 40, cy - 28, cx + 40, cy + 28), fill=235)
    return g.filter(ImageFilter.GaussianBlur(1))

def decode(img):
    # QrScanActivity: tryHarder (rotate), tryInvert, tryDownscale, tryDenoise; QR only
    r = zxingcpp.read_barcodes(img, formats=zxingcpp.BarcodeFormat.QRCode, try_rotate=True, try_invert=True,
                               try_downscale=True, try_denoise=True)
    return r[0].text if r else None

base = render(URL)
cases = {
    "plain": on_wall(base),
    "small (2 px modules)": on_wall(render(URL, scale=2)),
    "inverted (menu: light on dark)": on_wall(ImageOps.invert(base)),
    "low contrast 100..150": contrast(on_wall(base), 100, 150),
    "blur 2 px": on_wall(base).filter(ImageFilter.GaussianBlur(2)),
    "turned 23 deg": on_wall(base).rotate(23, fillcolor=128, expand=True),
    "upside down": on_wall(base).rotate(180),
    "perspective": perspective(on_wall(base)),
    "moire": moire(on_wall(base)),
    "noise": noise(on_wall(base)),
    "jpeg q18": jpeg(on_wall(base)),
    "glare": glare(on_wall(base)),
    "inverted + low contrast + blur": contrast(on_wall(ImageOps.invert(base)), 70, 140).filter(ImageFilter.GaussianBlur(1.2)),
    "mirrored (front camera)": ImageOps.mirror(on_wall(base)),
    "HiChip receiver code": on_wall(render(HC)),
}
out = sys.argv[1] if len(sys.argv) > 1 else None
fail = 0
for name, img in cases.items():
    want = HC if name.startswith("HiChip") else URL
    got = decode(img)
    ok = got == want
    fail += not ok
    print("%-4s %s" % ("ok" if ok else "FAIL", name) + ("" if ok else "  -> %r" % got))
    if out: img.save("%s/qr-%s.png" % (out, "".join(c if c.isalnum() else "-" for c in name)))
print("%d of %d decoded" % (len(cases) - fail, len(cases)))
sys.exit(1 if fail else 0)
