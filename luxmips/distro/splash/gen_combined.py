#!/usr/bin/env python3
"""LuxMIPS combined splash: beam -> lens -> spectrum + 'lux mips' wordmark.
Renders the still (splash-D-combined.png) and, with --anim DIR, the intro frames."""
import sys, os, math
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter

W, H, SS = 1280, 720, 2
# Font notice: what this writes embeds glyphs of the fonts below; a binary or image built from it carries licenses/ (FONTS.md).
FONT = "/usr/share/fonts/inter/InterVariable.ttf"
WARM = (255, 214, 150); WHITE = (238, 240, 244); GREY = (150, 156, 166)
CX, CY, R = W / 2, 262, 74          # lens
TY = 452                            # wordmark baseline box top

def font(size, weight):
    f = ImageFont.truetype(FONT, int(size * SS))
    try: f.set_variation_by_axes([14 if size < 30 else 32, weight])
    except Exception: pass
    return f
def layer(): return Image.new("RGB", (W * SS, H * SS), (0, 0, 0))
def blur(img, r): return img.filter(ImageFilter.GaussianBlur(r * SS))
def arr(img): return np.asarray(img.resize((W, H), Image.LANCZOS), dtype=np.float32) / 255.0
def k(c, s): return tuple(int(v * s) for v in c)
def box(cx, cy, r): return [(cx - r) * SS, (cy - r) * SS, (cx + r) * SS, (cy + r) * SS]

def build_layers():
    L = {}
    # beam: thin white ray from the left edge to the lens rim
    b = layer(); d = ImageDraw.Draw(b)
    d.line([(0, CY * SS), ((CX - R) * SS, CY * SS)], fill=WHITE, width=2 * SS)
    L["beam"] = arr(b) + 0.9 * arr(blur(b, 5))
    # lens: warm ring, inner ring, hot centre, wide halo
    r = layer(); d = ImageDraw.Draw(r)
    d.ellipse(box(CX, CY, R), outline=WARM, width=3 * SS)
    d.ellipse(box(CX, CY, R * .6), outline=k(WARM, .42), width=1 * SS)
    d.ellipse(box(CX, CY, 6), fill=(255, 244, 224))
    h = layer(); ImageDraw.Draw(h).ellipse(box(CX, CY, R * 1.5), fill=k(WARM, .30))
    L["ring"] = arr(r) + 0.9 * arr(blur(r, 9)) + arr(blur(h, 80))
    # spectrum: five soft bands leaving the lens to the right, strongest mid-way
    f = layer(); d = ImageDraw.Draw(f)
    bands = [((255, 96, 84), -1.0), ((255, 190, 92), -0.5), ((120, 228, 160), 0.0), ((96, 170, 255), 0.5), ((172, 124, 255), 1.0)]
    for col, t in bands:
        ye = CY + t * 132
        d.polygon([(CX * SS, (CY - 1) * SS), (CX * SS, (CY + 1) * SS), (W * SS, (ye + 30) * SS), (W * SS, (ye - 30) * SS)], fill=k(col, .50))
    fan = arr(blur(f, 15))
    x = np.arange(W, dtype=np.float32)
    start = CX + R + 6
    ramp = np.clip((x - start) / 150.0, 0, 1) * np.clip((W + 160 - x) / 640.0, 0, 1) ** 1.6
    L["fan"] = fan * ramp[None, :, None]
    L["fan_x0"] = start
    # wordmark: bold glowing 'lux' + thin 'mips', centred under the lens
    probe = ImageDraw.Draw(layer()); f1, f2 = font(96, 760), font(96, 200)
    w1 = probe.textlength("lux", font=f1) / SS; w2 = probe.textlength("mips", font=f2) / SS
    x0 = CX - (w1 + w2 + 8) / 2
    g = layer(); ImageDraw.Draw(g).text((x0 * SS, TY * SS), "lux", font=f1, fill=WARM)
    t = layer(); d = ImageDraw.Draw(t)
    d.text((x0 * SS, TY * SS), "lux", font=f1, fill=(255, 236, 208))
    d.text(((x0 + w1 + 8) * SS, TY * SS), "mips", font=f2, fill=GREY)
    L["word"] = arr(t) + 0.45 * arr(blur(g, 34))
    s = layer(); d = ImageDraw.Draw(s); fs = font(15, 500); txt = "VF320"; tr = 0.6 * fs.size
    tw = sum(d.textlength(c, font=fs) for c in txt) + tr * (len(txt) - 1); xx = CX * SS - tw / 2
    for c in txt:
        d.text((xx, 606 * SS), c, font=fs, fill=(112, 118, 128)); xx += d.textlength(c, font=fs) + tr
    L["sub"] = arr(s)
    L["bg"] = np.empty((H, W, 3), np.float32); L["bg"][:] = (4 / 255, 5 / 255, 7 / 255)
    return L

def ease(t): t = min(1.0, max(0.0, t)); return t * t * (3 - 2 * t)

def compose(L, beam=1.0, ring=1.0, fan=1.0, word=1.0, sub=1.0):
    """beam/fan are wipe progress 0..1 (left to right); ring/word/sub are intensities."""
    x = np.arange(W, dtype=np.float32)
    bx = np.clip((beam * (CX - R) - x) / 24.0 + 1, 0, 1)             # soft leading edge
    fx = np.clip((L["fan_x0"] + fan * (W - L["fan_x0"]) - x) / 90.0, 0, 1)
    out = L["bg"] + L["beam"] * bx[None, :, None] + L["ring"] * ring + L["fan"] * fx[None, :, None] * min(1.0, fan * 1.6) \
        + L["word"] * word + L["sub"] * sub
    return Image.fromarray((np.clip(out, 0, 1) * 255 + 0.5).astype(np.uint8))

def frame_at(L, t):
    """Intro timeline in seconds; settles into the still."""
    return compose(L, beam=ease(t / 0.55), ring=ease((t - 0.45) / 0.45) * (1 + 0.25 * max(0, 1 - abs(t - 0.95) / 0.25)),
                   fan=ease((t - 0.8) / 0.9), word=ease((t - 1.35) / 0.7), sub=ease((t - 1.9) / 0.6))

if __name__ == "__main__":
    L = build_layers()
    compose(L).save("splash-D-combined.png"); print("wrote splash-D-combined.png")
    if len(sys.argv) > 2 and sys.argv[1] == "--anim":
        out = sys.argv[2]; os.makedirs(out, exist_ok=True); fps = 25; n = int(3.2 * fps)
        for i in range(n):
            frame_at(L, i / fps).save(f"{out}/f{i:03d}.png")
        print("wrote", n, "frames to", out)
