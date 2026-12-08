#!/usr/bin/env python3
"""LuxMenu mockups, round 2: the LuxMIPS home menu, rendered the way the projector would show it.

Every screen is built from the two hardware layers the design relies on, kept separate:

  Plane  the video plane. Soft things only (glows, the spectrum fan, halos, the terminal
         background). Drawn in screen coordinates, then stored the way the device would store
         it: 640x360, YCbCr 4:2:0, 8 bit, dithered, and stretched back to 1280x720.
  UI     the graphics layer. Crisp things only (text, hairlines, rings, icons, terminal cells,
         the QR code, a few small gradient sprites), ARGB with per-pixel alpha, over the plane.

Usage:
  luxmenu_mock.py                 all stills + contact sheet + QA images + QR decode check
  luxmenu_mock.py home terminal   only the screens whose file name contains one of the words
  luxmenu_mock.py --motion        motion preview (motion-preview.mp4 + .gif, needs ffmpeg)
  luxmenu_mock.py --qr            only the QR decode check (needs zbarimg and/or OpenCV)
Environment: LUX_SS = supersampling factor for the graphics layer (default 3); LUXMENU_MOCKUPS = the
output directory (default scratchpad/luxmenu-mockups at the top of the repository).
"""
import os, sys, math, subprocess, itertools
from multiprocessing import Pool
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter
from scipy.ndimage import gaussian_filter

W, H = 1280, 720
SS = int(os.environ.get("LUX_SS", "3"))
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.environ.get("LUXMENU_MOCKUPS") or os.path.join(HERE, "..", "..", "..", "scratchpad", "luxmenu-mockups")
SAFE = (64, 40, 1216, 686)                 # x0, y0, x1, y1: nothing you must read sits outside

# ---------------------------------------------------------------- facts shown on screen (current values, 2026-11-16)
HOST, IP, WIFI = "luxmips", "10.20.88.227", "Example-WiFi"
KERNEL, KERNEL_PREV = "7.4.0-rc2-vf320-drm1", "7.4.0-rc2-vf320-audio1-uart1"
LOADER, LOADER_DATE = "stickfota", "2026-11-16"
CLOCK, DATE = "21:47", "Monday 16 November"
SSH_CMD = "ssh root@" + IP
HOSTKEY = "SHA256:Qm3fJ8…dGfiT1Zw"          # placeholder: the real one is read from /etc/dropbear at start

# ---------------------------------------------------------------- palette
BG = (5, 4, 3)                 # plane black, slightly warm
INK = (255, 240, 218)          # primary text, warm white
BEAM = (255, 244, 228)         # the light path
LUX = (255, 214, 150)          # identity amber (same as the boot splash)
AMBER = (245, 166, 60)         # values, active controls
DIM = (190, 172, 148)          # secondary text
MUTE = (148, 133, 114)         # tertiary text: labels beside a brighter value, never the only carrier
LINE = (70, 61, 51)            # resting hairlines
# one wavelength per Home destination, in spectral order (the splash's five plus cyan for Terminal)
# one wavelength per Home destination, the splash's five in spectral order; Terminal (an app) has cyan
SPEC = [(255, 96, 84), (255, 190, 92), (120, 228, 160), (96, 170, 255), (172, 124, 255)]
C_CAST, C_HDMI, C_MEDIA, C_APPS, C_SET = SPEC
C_TERM = (104, 214, 206)
OKC, WARN = SPEC[2], SPEC[0]
QR_LIGHT, QR_DARK = (196, 186, 170), (10, 9, 8)    # the one light surface: a projected card, ~72 % luminance

# Ashen Ember, the Konsole colour scheme LuxMIPS uses: every terminal cell is drawn with it
AE_BG, AE_FG, AE_FGI, AE_FGF = (12, 14, 16), (245, 243, 239), (250, 248, 244), (232, 229, 224)
AE_N = [(74, 80, 86), (200, 51, 41), (78, 178, 56), (220, 183, 72), (91, 128, 186), (180, 117, 201), (78, 171, 179), (190, 184, 176)]
AE_I = [(112, 118, 124), (236, 75, 60), (123, 193, 93), (233, 186, 99), (118, 161, 201), (196, 145, 216), (112, 194, 185), (223, 216, 207)]
AE_F = [(92, 98, 104), (199, 72, 50), (107, 163, 77), (203, 159, 79), (93, 132, 169), (166, 120, 184), (88, 163, 156), (172, 167, 160)]

# Font notice: what this writes embeds glyphs of the fonts below; a binary or image built from it carries licenses/ (FONTS.md).
INTER = "/usr/share/fonts/inter/InterVariable.ttf"
FONTS = {"mono": "/usr/share/fonts/Adwaita/AdwaitaMono-Regular.ttf", "mono-b": "/usr/share/fonts/Adwaita/AdwaitaMono-Bold.ttf"}
_fc = {}

def font(face, size, wt):
    if face == "inter" and size <= 52 and 300 <= wt < 700:
        wt = 620 if wt >= 560 else 420          # the shipped glyph atlases: Regular 420, SemiBold 620
    key = (face, size, wt, SS)
    if key not in _fc:
        if face == "inter":
            f = ImageFont.truetype(INTER, int(round(size * SS)))
            f.set_variation_by_axes([max(14, min(32, size)), wt])
        else:
            f = ImageFont.truetype(FONTS[face], int(round(size * SS)))
        _fc[key] = f
    return _fc[key]

def k(c, s): return tuple(min(255, int(v * s)) for v in c)
def mix(a, b, t): return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))
def ease(t): t = min(1.0, max(0.0, t)); return t * t * (3 - 2 * t)
def ease_out(t): t = min(1.0, max(0.0, t)); return 1 - (1 - t) ** 3
def spec_at(pos):
    n = len(SPEC) - 1; lo = int(math.floor(min(max(pos, 0), n))); hi = min(n, lo + 1)
    return mix(SPEC[lo], SPEC[hi], pos - lo)

# ---------------------------------------------------------------- video plane
def _resize(a, size, how):
    return np.dstack([np.asarray(Image.fromarray(a[:, :, c], "F").resize(size, how)) for c in range(a.shape[2])])

def fblur(a, sigma):
    """Float gaussian blur; large radii are done at reduced size (the result is soft anyway)."""
    f = 4 if sigma >= 14 else 2 if sigma >= 6 else 1
    if f > 1:
        a = _resize(a, (W // f, H // f), Image.BOX)
    a = gaussian_filter(a, sigma=(sigma / f, sigma / f, 0), mode="nearest")
    return _resize(a, (W, H), Image.BICUBIC) if f > 1 else a

class Plane:
    def __init__(self, base=BG):
        self.acc = np.zeros((H, W, 3), np.float32)
        self.acc[:] = np.array(base, np.float32) / 255
    def add(self, draw_fn, blur=0.0, gain=1.0):
        img = Image.new("RGB", (W, H), (0, 0, 0))
        draw_fn(ImageDraw.Draw(img))
        a = np.asarray(img, np.float32) / 255
        if blur:
            a = fblur(a, blur)
        self.acc += gain * a
        return a
    def blob(self, cx, cy, r, col, blur, gain=1.0):
        self.add(lambda d: d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=col), blur, gain)

def plane_store(acc, seed=7):
    """What the device keeps: 640x360 Y (8 bit, video range, dithered) + 320x180 Cb, Cr."""
    a = _resize(np.clip(acc, 0, 1).astype(np.float32), (W // 2, H // 2), Image.LANCZOS)
    r, g, b = a[:, :, 0], a[:, :, 1], a[:, :, 2]
    y = 16 + 219 * (0.299 * r + 0.587 * g + 0.114 * b)
    cb = 128 + 224 * (-0.168736 * r - 0.331264 * g + 0.5 * b)
    cr = 128 + 224 * (0.5 * r - 0.418688 * g - 0.081312 * b)
    rng = np.random.default_rng(seed)
    y = np.clip(np.round(y + rng.triangular(-0.9, 0, 0.9, y.shape)), 16, 235).astype(np.float32)
    sub = lambda c: np.clip(np.round(c.reshape(H // 4, 2, W // 4, 2).mean(axis=(1, 3))), 16, 240).astype(np.float32)
    return y, sub(cb), sub(cr)

def plane_show(y, cb, cr):
    """Hardware scaler + colour conversion back to what the panel shows (float RGB)."""
    up = lambda c, how: np.asarray(Image.fromarray(c, "F").resize((W, H), how))
    yy, b, r = up(y, Image.BICUBIC), up(cb, Image.BILINEAR), up(cr, Image.BILINEAR)
    yy = (yy - 16) / 219; b = (b - 128) / 224; r = (r - 128) / 224
    return np.clip(np.dstack([yy + 1.402 * r, yy - 0.344136 * b - 0.714136 * r, yy + 1.772 * b]), 0, 1)

def plane_rgb(acc, seed=7): return plane_show(*plane_store(acc, seed))

# ---------------------------------------------------------------- graphics layer
class UI:
    def __init__(self):
        self.rgb = np.zeros((H, W, 3), np.float32)      # premultiplied
        self.a = np.zeros((H, W), np.float32)
        self.layers = {}
        self.texts = []                                  # ink boxes of every text run, for the QA pass
    def m(self, col, a=1.0):
        key = (tuple(col), round(float(a), 3))
        if key not in self.layers:
            img = Image.new("L", (W * SS, H * SS), 0)
            self.layers[key] = (img, ImageDraw.Draw(img))
        return self.layers[key][1]
    def over(self, col, m, x=0, y=0):
        """Composite colour col (tuple, or an array the size of m) with coverage m at (x, y)."""
        c = np.asarray(col, np.float32) / 255 if not isinstance(col, np.ndarray) else col
        h, w = m.shape
        sl = (slice(y, y + h), slice(x, x + w))
        cm = c * m[..., None] if c.ndim == 3 else c * m[..., None]
        self.rgb[sl] = self.rgb[sl] * (1 - m[..., None]) + cm
        self.a[sl] = self.a[sl] * (1 - m) + m
    def flush(self):
        for (col, a), (img, _) in self.layers.items():
            self.over(col, np.asarray(img.reduce(SS), np.float32) / 255 * a)
        self.layers = {}
    def plate(self, x0, y0, x1, y1, col, amax, fade=48):
        """Light spilling up from a lit line: vertical alpha ramp, soft ends. A small ARGB sprite on the device."""
        self.flush()
        h, w = y1 - y0, x1 - x0
        v = (np.linspace(0, 1, h, dtype=np.float32) ** 1.7)[:, None]
        x = np.arange(w, dtype=np.float32)[None, :]
        self.over(col, (amax * v * np.clip(x / fade, 0, 1) * np.clip((w - x) / fade, 0, 1)).astype(np.float32), x0, y0)
    def image(self, img, x, y):
        self.flush()
        a = np.asarray(img.convert("RGB"), np.float32) / 255
        self.rgb[y:y + a.shape[0], x:x + a.shape[1]] = a
        self.a[y:y + a.shape[0], x:x + a.shape[1]] = 1

def S(*v): return [c * SS for c in v]
def wpx(w): return max(1, int(round(w * SS)))

def tw(s, size, wt=400, track=0.0, face="inter", feat=None):
    f = font(face, size, wt)
    return (f.getlength(s, features=feat) + track * size * SS * max(0, len(s) - 1)) / SS if track == 0 else \
        (sum(f.getlength(c) for c in s) + track * size * SS * (len(s) - 1)) / SS

_ink = {}
def ink_box(s, size, wt, face, feat):
    """The real ink box of a string relative to its origin and baseline, measured on a raster
    (Pillow's getbbox reports the advance, not the ink, for the last glyph)."""
    key = (s, size, wt, face, tuple(feat or ()), SS)
    if key not in _ink:
        f = font(face, size, wt); l, t, r, b = f.getbbox(s, anchor="ls", features=feat)
        pad = 4 * SS; img = Image.new("L", (int(r - l) + 2 * pad, int(b - t) + 2 * pad), 0)
        ImageDraw.Draw(img).text((pad - l, pad - t), s, font=f, fill=255, anchor="ls", features=feat)
        bb = img.point(lambda v: 255 if v > 40 else 0).getbbox()
        _ink[key] = [0, 0, 0, 0] if bb is None else [(bb[0] - pad + l) / SS, (bb[1] - pad + t) / SS, (bb[2] - pad + l) / SS, (bb[3] - pad + t) / SS]
    return _ink[key]

def T(ui, x, y, s, size, wt=400, col=INK, a=1.0, anchor="l", track=0.0, face="inter", feat=None, ink=False):
    """Text with its BASELINE at y. ink=True aligns the first (anchor l) or last (anchor r) INK edge
    to x instead of the glyph origin, so a 52 px and a 24 px line start on the same visible edge.
    Returns the advance width in screen pixels."""
    f = font(face, size, wt); w = tw(s, size, wt, track, face, feat)
    bb = ink_box(s, size, wt, face, feat) if track == 0 else [0, -size * .73, w, 0]
    if anchor == "r": x -= (bb[2] if ink else w)
    elif anchor == "m": x -= w / 2
    elif ink: x -= bb[0]
    d = ui.m(col, a)
    if track == 0:
        d.text((x * SS, y * SS), s, font=f, fill=255, anchor="ls", features=feat)
    else:
        xx = x * SS
        for c in s:
            d.text((xx, y * SS), c, font=f, fill=255, anchor="ls"); xx += f.getlength(c) + track * size * SS
    if a > .05 and s.strip():
        ui.texts.append((x + bb[0], y + bb[1], x + bb[2], y + bb[3], s))
    return w

def caps(ui, x, y, s, col=MUTE, a=1.0, size=18, anchor="l"):
    return T(ui, x, y, s.upper(), size, 600, col, a, anchor, track=0.11)

def line(ui, pts, col, w=2.0, a=1.0, cap=True):
    d = ui.m(col, a); p = [(x * SS, y * SS) for x, y in pts]
    d.line(p, fill=255, width=wpx(w), joint="curve")
    if cap and w >= 1.5:
        r = wpx(w) / 2
        for x, y in (p[0], p[-1]):
            d.ellipse([x - r, y - r, x + r, y + r], fill=255)

def grad_line(ui, p0, p1, c0, c1, w, a=1.0):
    """An anti-aliased line whose colour runs from c0 to c1: on the device the line rasteriser lerps
    the colour along its length, so it costs the same as a plain line."""
    ui.flush()
    img = Image.new("L", (W * SS, H * SS), 0); d = ImageDraw.Draw(img)
    q0, q1 = (p0[0] * SS, p0[1] * SS), (p1[0] * SS, p1[1] * SS)
    d.line([q0, q1], fill=255, width=wpx(w)); r = wpx(w) / 2
    for x, y in (q0, q1): d.ellipse([x - r, y - r, x + r, y + r], fill=255)
    m = np.asarray(img.reduce(SS), np.float32) / 255 * a
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    dx, dy = p1[0] - p0[0], p1[1] - p0[1]
    t = np.clip(((xx - p0[0]) * dx + (yy - p0[1]) * dy) / max(1e-6, dx * dx + dy * dy), 0, 1)[..., None]
    c0a, c1a = np.array(c0, np.float32) / 255, np.array(c1, np.float32) / 255
    ui.over(c0a + (c1a - c0a) * t, m)

def dashed(ui, x0, x1, y, col, w=2.0, a=1.0, on=10, off=12, phase=0.0):
    x = x0 - phase
    while x < x1:
        xa, xb = max(x0, x), min(x1, x + on)
        if xb > xa:
            line(ui, [(xa, y), (xb, y)], col, w, a, cap=False)
        x += on + off

def ring(ui, cx, cy, r, col, w=2.0, a=1.0):
    ui.m(col, a).ellipse(S(cx - r, cy - r, cx + r, cy + r), outline=255, width=wpx(w))

def dashed_ring(ui, cx, cy, r, col, w=2.0, a=1.0, n=14):
    d = ui.m(col, a); box = S(cx - r, cy - r, cx + r, cy + r); step = 360 / n
    for i in range(n):
        d.arc(box, i * step - 90, i * step - 90 + step * .55, fill=255, width=wpx(w))

def disc(ui, cx, cy, r, col, a=1.0):
    ui.m(col, a).ellipse(S(cx - r, cy - r, cx + r, cy + r), fill=255)

def rrect(ui, x0, y0, x1, y1, rad, col, w=1.5, a=1.0, fill=False):
    d = ui.m(col, a)
    if fill: d.rounded_rectangle(S(x0, y0, x1, y1), radius=rad * SS, fill=255)
    else: d.rounded_rectangle(S(x0, y0, x1, y1), radius=rad * SS, outline=255, width=wpx(w))

def lightpath(ui, pts, col=BEAM, a=1.0):
    """The focus language: one continuous beam. Three constant-alpha strokes, no blur."""
    line(ui, pts, col, 11, 0.055 * a); line(ui, pts, col, 6, 0.13 * a); line(ui, pts, col, 2.2, a)

# ---------------------------------------------------------------- icons (2 px line, built from arcs and rays)
class Pen:
    def __init__(self, ui, cx, cy, s, col, a=1.0, w=2.0):
        self.d = ui.m(col, a); self.cx, self.cy, self.s, self.w = cx, cy, s, wpx(w)
    def p(self, x, y): return ((self.cx + x * self.s) * SS, (self.cy + y * self.s) * SS)
    def l(self, *pts, closed=False):
        q = [self.p(x, y) for x, y in pts]
        if closed: q += q[:2]
        self.d.line(q, fill=255, width=self.w, joint="curve")
        r = self.w / 2
        for x, y in q: self.d.ellipse([x - r, y - r, x + r, y + r], fill=255)
    def c(self, x, y, r, fill=False):
        (px, py), rr = self.p(x, y), r * self.s * SS
        if fill: self.d.ellipse([px - rr, py - rr, px + rr, py + rr], fill=255)
        else: self.d.ellipse([px - rr, py - rr, px + rr, py + rr], outline=255, width=self.w)
    def arc(self, x, y, r, a0, a1):
        (px, py), rr = self.p(x, y), r * self.s * SS
        self.d.arc([px - rr, py - rr, px + rr, py + rr], a0, a1, fill=255, width=self.w)
    def rect(self, x0, y0, x1, y1): self.l((x0, y0), (x1, y0), (x1, y1), (x0, y1), closed=True)

def icon(ui, name, cx, cy, s, col, a=1.0, w=2.0):
    P = Pen(ui, cx, cy, s, col, a, w)
    if name == "cast":
        P.l((-1, -.25), (-1, -.75), (1, -.75), (1, .75), (.15, .75))
        P.arc(-1, .75, .5, 270, 360); P.arc(-1, .75, .95, 270, 360); P.c(-.96, .71, .13, True)
    elif name == "hdmi":
        P.l((-1, -.5), (1, -.5), (1, .05), (.62, .5), (-.62, .5), (-1, .05), closed=True); P.l((-.45, -.08), (.45, -.08))
    elif name == "media":
        P.l((-.55, -.85), (.85, 0), (-.55, .85), closed=True)
    elif name == "ambient":
        P.c(0, 0, .95); P.l((0, -.5), (0, 0), (.38, .24))
    elif name == "settings":
        for y, kx in ((-.62, .38), (0, -.36), (.62, .5)):
            P.l((-1, y), (kx - .26, y)); P.l((kx + .26, y), (1, y)); P.c(kx, y, .26)
    elif name == "terminal":
        P.rect(-1, -.78, 1, .78); P.l((-.56, -.3), (-.16, .02), (-.56, .34)); P.l((.04, .38), (.58, .38))
    elif name == "apps":
        for x, y in ((-.48, -.48), (.48, -.48), (-.48, .48), (.48, .48)): P.c(x, y, .34)
    elif name == "wifi":
        P.arc(0, .72, .62, 228, 312); P.arc(0, .72, 1.15, 228, 312); P.arc(0, .72, 1.68, 228, 312); P.c(0, .66, .15, True)
    elif name == "picture":                                  # a frame with a half-lit disc: brightness and contrast
        P.rect(-1, -.66, 1, .66); P.c(0, 0, .36); P.l((0, -.36), (0, .36))
    elif name == "sound":
        P.l((-1, -.3), (-.55, -.3), (0, -.78), (0, .78), (-.55, .3), (-1, .3), closed=True)
        P.arc(0, 0, .58, -45, 45); P.arc(0, 0, 1.02, -45, 45)
    elif name == "system":                                   # a chip (round 1 used a download arrow, which reads as "updates")
        P.rect(-.56, -.56, .56, .56)
        for t in (-.24, .24):
            P.l((t, -.56), (t, -.9)); P.l((t, .56), (t, .9)); P.l((-.56, t), (-.9, t)); P.l((.56, t), (.9, t))
    elif name == "about":
        P.c(0, 0, .95); P.l((0, -.08), (0, .46)); P.c(0, -.44, .1, True)
    elif name == "power":
        P.arc(0, .08, .86, -58, 238); P.l((0, -.95), (0, -.1))
    elif name == "videos":
        P.rect(-1, -.68, 1, .68); P.l((-.26, -.32), (.36, 0), (-.26, .32), closed=True)
    elif name == "music":
        P.c(-.42, .56, .3); P.l((-.12, .56), (-.12, -.82), (.72, -.6), (.72, .3)); P.c(.42, .3, .3)
    elif name == "photos":
        P.rect(-1, -.72, 1, .72); P.l((-.78, .5), (-.22, -.1), (.16, .28), (.44, .04), (.8, .5)); P.c(.46, -.34, .14, True)
    elif name == "folders":
        P.l((-1, -.6), (-.3, -.6), (-.08, -.32), (1, -.32), (1, .68), (-1, .68), closed=True)
    elif name == "lock":
        P.rect(-.66, -.08, .66, .86); P.arc(0, -.12, .44, 180, 360); P.l((-.44, -.12), (-.44, -.08)); P.l((.44, -.12), (.44, -.08))
    elif name == "chev":
        P.l((-.3, -.6), (.3, 0), (-.3, .6))
    elif name == "chev-l":
        P.l((.3, -.6), (-.3, 0), (.3, .6))
    elif name == "chev-d":
        P.l((-.6, -.3), (0, .3), (.6, -.3))
    elif name == "usb":
        P.rect(-.6, -.2, .6, .9); P.l((-.36, -.2), (-.36, -.9), (.36, -.9), (.36, -.2))
    elif name == "monitor":
        P.l((-1, .12), (-.52, .12), (-.28, -.56), (.08, .7), (.36, .12), (1, .12))
    elif name == "pattern":
        P.c(0, 0, .94); P.c(0, 0, .42); P.l((-1, 0), (1, 0)); P.l((0, -1), (0, 1))
    elif name == "lamp":
        P.c(0, 0, .36)
        for i in range(8):
            t = i * math.pi / 4; P.l((.6 * math.cos(t), .6 * math.sin(t)), (.95 * math.cos(t), .95 * math.sin(t)))
    elif name == "timer":
        P.c(0, .12, .8); P.l((0, .12), (0, -.34)); P.l((-.24, -.95), (.24, -.95))
    elif name == "slides":
        P.rect(-1, -.72, 1, .46); P.l((0, .46), (0, .9)); P.l((-.42, .9), (.42, .9))
    elif name == "speed":
        P.arc(0, .4, .95, 180, 360); P.l((0, .4), (.48, -.18)); P.c(0, .4, .12, True)
    elif name == "prism":
        P.l((0, -.82), (.9, .72), (-.9, .72), closed=True); P.l((-1.05, .12), (-.4, .0))
    elif name == "drop":
        P.l((0, -.95), (0, .25)); P.l((-.42, -.17), (0, .25), (.42, -.17)); P.l((-.9, .32), (-.9, .86), (.9, .86), (.9, .32))
    elif name == "remote" or name == "phone":
        P.l((-.55, -.95), (.55, -.95), (.55, .95), (-.55, .95), closed=True); P.c(0, .66, .1, True)
    elif name == "games":
        P.rect(-1, -.52, 1, .52); P.l((-.66, 0), (-.18, 0)); P.l((-.42, -.24), (-.42, .24)); P.c(.32, -.1, .1, True); P.c(.6, .14, .1, True)
    elif name == "radio":
        P.c(0, .32, .24); P.arc(0, .32, .62, 215, 325); P.arc(0, .32, 1.0, 220, 320)
    elif name == "sketch":
        P.l((-.9, .55), (-.45, -.25), (0, .3), (.45, -.55), (.9, -.12))
    elif name == "logs":
        P.l((-.9, -.6), (.9, -.6)); P.l((-.9, -.2), (.5, -.2)); P.l((-.9, .2), (.9, .2)); P.l((-.9, .6), (.3, .6))
    elif name == "stick":
        P.rect(-.42, -.2, .42, .95); P.l((-.24, -.2), (-.24, -.8), (.24, -.8), (.24, -.2)); P.l((-.12, .38), (.02, .52), (.26, .2))
    elif name == "flame":                                     # DOOM II
        P.l((0, -.95), (.42, -.3), (.62, .22), (.42, .7), (0, .9), (-.42, .7), (-.62, .22), (-.42, -.3), closed=True)
        P.l((0, -.05), (.2, .34), (0, .62), (-.2, .34), closed=True)
    elif name == "backup":
        P.arc(0, 0, .82, 200, 500); P.l((-.78, -.66), (-.78, -.24), (-.36, -.24))
    elif name == "laptop":
        P.rect(-.74, -.66, .74, .36); P.l((-1, .7), (1, .7))
    elif name == "key":
        P.c(-.46, 0, .36); P.l((-.1, 0), (.95, 0)); P.l((.6, 0), (.6, .34)); P.l((.84, 0), (.84, .26))

# ---------------------------------------------------------------- shared furniture
def lens(pl, ui, cx, cy, R, power=1.0, core=True, ring_a=1.0, fringe=False):
    """The mark: halo and ring glow on the plane, crisp ring and core on the graphics layer.
    fringe: a faint chromatic edge, red outside and blue inside the ring, like real glass (plane only)."""
    s = R / 74.0
    if pl is not None and power > 0:
        pl.blob(cx, cy, R * 1.5, k(LUX, .30), 80 * s, power)
        pl.add(lambda d: d.ellipse([cx - R, cy - R, cx + R, cy + R], outline=LUX, width=max(2, int(round(3 * s)))), max(3, 9 * s), 0.9 * power)
        if fringe:
            pl.add(lambda d: d.ellipse([cx - R - 4, cy - R - 4, cx + R + 4, cy + R + 4], outline=(255, 96, 70), width=2), 2.2, .30 * power)
            pl.add(lambda d: d.ellipse([cx - R + 4, cy - R + 4, cx + R - 4, cy + R - 4], outline=(90, 140, 255), width=2), 2.2, .26 * power)
    ring(ui, cx, cy, R, LUX, max(2.0, 3 * s), ring_a)
    ring(ui, cx, cy, R * .6, LUX, max(1.0, 1.1 * s), .42 * ring_a)
    if core:
        disc(ui, cx, cy, max(2.6, 6 * s), (255, 244, 224), ring_a)

def beam(pl, ui, x0, x1, y, power=1.0):
    if pl is not None:
        pl.add(lambda d: d.line([(x0, y), (x1, y)], fill=k(BEAM, .95), width=2), 5, 0.9 * power)
    line(ui, [(x0, y), (x1, y)], BEAM, 2.0, power, cap=False)

def wordmark(ui, x, y, size=28):
    w = T(ui, x, y, "lux", size, 760, (255, 236, 208))
    T(ui, x + w + size * .08, y, "mips", size, 300, (160, 158, 160))

def status(ui, clock=True, y=84, xr=1216):
    x = xr
    if clock:
        x -= T(ui, x, y, CLOCK, 28, 600, INK, anchor="r", feat=["tnum"]) + 26
    x -= T(ui, x, y, IP, 22, 450, DIM, anchor="r", feat=["tnum"]) + 14
    x -= T(ui, x, y, WIFI, 22, 450, DIM, anchor="r") + 20
    icon(ui, "wifi", x, y - 11, 9.5, DIM)

# The remote has 13 keys: power, menu (≡), input (⇥, mapped to KEY_HOME, so it is the Home key),
# the D-pad and OK, play/pause, back (↩), vol−, vol+, mute. Legends name the key as printed.
KEYW = {"OK": "OK", "BACK": "BACK", "MENU": "MENU", "INPUT": "INPUT", "PLAY": "PLAY", "VOL": "VOL"}
def keycap(ui, x, y, key):
    """Outlined key legend; arrows are drawn, words are 18 px caps. Returns its width.
    "BACKHOLD": the BACK key followed by a small half-lit bar, the system's sign for "hold"."""
    h = 30; top = y - 22
    if key == "BACKHOLD":
        wd = keycap(ui, x, y, "BACK")
        bx, by = x + wd + 8, top + h / 2                                  # the leave bar in miniature: track, light, end ring
        line(ui, [(bx, by), (bx + 28, by)], mix(LINE, DIM, .35), 2, cap=False); line(ui, [(bx, by), (bx + 17, by)], BEAM, 2.4, .95, cap=False)
        ring(ui, bx + 33, by, 4, DIM, 1.6)
        return wd + 45
    if key in ("UD", "LR", "DPAD"):
        wd = 52 if key != "DPAD" else 58
        rrect(ui, x, top, x + wd, top + h, 8, MUTE, 1.5)
        cx, cy = x + wd / 2, top + h / 2
        # each triangle is centred on its own bounding box (round 1 centred the tip, so the up and
        # down arrows of the same key sat 4 px apart vertically)
        tri = lambda px, py, dx, dy: ui.m(DIM).polygon(S(px + dx * 4, py + dy * 4, px - dy * 5 - dx * 4, py - dx * 5 - dy * 4,
                                                         px + dy * 5 - dx * 4, py + dx * 5 - dy * 4), fill=255)
        if key == "UD": tri(cx - 11, cy, 0, -1); tri(cx + 11, cy, 0, 1)
        elif key == "LR": tri(cx - 11, cy, -1, 0); tri(cx + 11, cy, 1, 0)
        else: tri(cx - 16, cy, -1, 0); tri(cx + 16, cy, 1, 0); tri(cx, cy - 7, 0, -1); tri(cx, cy + 7, 0, 1)
        return wd
    s = KEYW[key]; wd = tw(s, 18, 650, .08) + 22
    rrect(ui, x, top, x + wd, top + h, 8, MUTE, 1.5)
    T(ui, x + 11, y, s, 18, 650, DIM, track=.08)
    return wd

def hints(ui, items, y=678, x=64):
    for key, label in items:
        x += keycap(ui, x, y, key) + 11
        x += T(ui, x, y, label, 22, 450, DIM) + 34
    return x

def leave_bar(ui, xr, y, frac, label, over_picture=False):
    """Hold BACK to leave: appears 200 ms after BACK goes down, fills to 1 s, then the app is left.
    The fill is light (the beam's three strokes) running toward a ring that lights at 100 %.
    Right-aligned at xr, baseline y. Over a picture the strokes get a dark outline."""
    lw = tw(label, 22, 600)
    x = xr - lw - 16 - 12 - 140 - 12 - (tw("BACK", 18, 650, .08) + 22)
    if over_picture:                                                      # 1 px dark outline, like the volume mark
        line(ui, [(x + 64, y - 7), (x + 64 + 140, y - 7)], (0, 0, 0), 5, .55, cap=False)
    x += keycap(ui, x, y, "BACK") + 12
    t0, t1 = x, x + 140
    line(ui, [(t0, y - 7), (t1, y - 7)], mix(LINE, DIM, .35), 2, cap=False)
    lightpath(ui, [(t0, y - 7), (t0 + (t1 - t0) * frac, y - 7)])
    ring(ui, t1 + 6, y - 7, 6, BEAM if frac >= 1 else DIM, 1.8)
    T(ui, t1 + 24, y, label, 22, 600, INK)

def radio(ui, cx, cy, on, col=LUX, a=1.0):
    ring(ui, cx, cy, 9, col if on else DIM, 2.0, a)
    if on: disc(ui, cx, cy, 4, col, a)

def header(pl, ui, title, accent, sub=None):
    lens(pl, ui, 82, 74, 15, power=.9)
    x = 116 + T(ui, 116, 86, title, 36, 620, INK)
    if sub:
        T(ui, x + 16, 86, sub, 24, 420, DIM)
    line(ui, [(116, 104), (148, 104)], accent, 3, .95, cap=False)        # the section's wavelength
    status(ui)
    pl.blob(1180, 700, 240, k(accent, .17), 170)                          # and its faint wash, bottom right

# ---------------------------------------------------------------- QR code (graphics layer, exact pixels)
def qr_matrix(text):
    import qrcode
    q = qrcode.QRCode(error_correction=qrcode.constants.ERROR_CORRECT_M, border=0)
    q.add_data(text); q.make(fit=True)
    return np.array(q.get_matrix(), dtype=bool)

def qr_card(ui, x, y, text, mod, quiet=4, rad=10):
    """Dark modules on a light card, quiet zone of `quiet` modules (part of the card). Integer
    module size on the 1280x720 graphics layer: never on the plane, which would blur it."""
    m = qr_matrix(text); n = m.shape[0]; size = (n + 2 * quiet) * mod
    ui.flush(); rrect(ui, x, y, x + size, y + size, rad, QR_LIGHT, fill=True); ui.flush()
    d = ui.m(QR_DARK)
    for r, c in zip(*np.nonzero(m)):
        x0, y0 = x + (quiet + c) * mod, y + (quiet + r) * mod
        d.rectangle([x0 * SS, y0 * SS, (x0 + mod) * SS - 1, (y0 + mod) * SS - 1], fill=255)
    ui.flush()
    return size, n

# ---------------------------------------------------------------- terminal: a tiny cell emulator + renderer
class Term:
    """Enough of a VT to render real program output: SGR colours (16 + default), bold, faint,
    inverse, CR/LF/TAB, auto-wrap, scrolling, ESC[H, ESC[J, ESC[K. Colours resolve through Ashen Ember."""
    def __init__(self, cols, rows):
        self.cols, self.rows = cols, rows
        self.grid = [self.blank() for _ in range(rows)]
        self.x = self.y = 0; self.sgr0()
    def blank(self): return [(" ", None, None, False)] * self.cols
    def sgr0(self): self.fg = self.bg = None; self.bold = self.faint = self.inv = False
    def lf(self):
        self.y += 1
        if self.y >= self.rows:
            self.grid.pop(0); self.grid.append(self.blank()); self.y = self.rows - 1
    def put(self, ch):
        if self.x >= self.cols: self.x = 0; self.lf()
        f = self.fg
        if f is None: fc = AE_FGF if self.faint else AE_FGI if self.bold else AE_FG
        elif f < 8: fc = AE_F[f] if self.faint else AE_I[f] if self.bold else AE_N[f]
        else: fc = AE_I[f - 8]
        bc = None if self.bg is None else (AE_N[self.bg] if self.bg < 8 else AE_I[self.bg - 8])
        if self.inv: fc, bc = (bc or AE_BG), fc
        row = list(self.grid[self.y]); row[self.x] = (ch, fc, bc, self.bold); self.grid[self.y] = row
        self.x += 1
    def write(self, s):
        i = 0
        while i < len(s):
            c = s[i]
            if c == "\033" and s[i + 1:i + 2] == "[":
                j = i + 2
                while not s[j].isalpha(): j += 1
                p, cmd = s[i + 2:j], s[j]; i = j + 1
                if cmd == "m":
                    for v in [int(t) if t else 0 for t in p.split(";")]:
                        if v == 0: self.sgr0()
                        elif v == 1: self.bold = True
                        elif v == 2: self.faint = True
                        elif v == 22: self.bold = self.faint = False
                        elif v == 7: self.inv = True
                        elif v == 27: self.inv = False
                        elif 30 <= v <= 37: self.fg = v - 30
                        elif v == 39: self.fg = None
                        elif 40 <= v <= 47: self.bg = v - 40
                        elif v == 49: self.bg = None
                        elif 90 <= v <= 97: self.fg = v - 82
                        elif 100 <= v <= 107: self.bg = v - 92
                elif cmd == "H": self.x = self.y = 0
                elif cmd == "J": self.grid = [self.blank() for _ in range(self.rows)]
                elif cmd == "K": self.grid[self.y] = self.grid[self.y][:self.x] + [(" ", None, None, False)] * (self.cols - self.x)
                continue
            if c == "\n": self.x = 0; self.lf()
            elif c == "\r": self.x = 0
            elif c == "\t": self.x = min(self.cols - 1, (self.x // 8 + 1) * 8)
            else: self.put(c)
            i += 1
        return self

def term_render(ui, t, x, y, cw, ch, cursor=True, hollow=False, fade_right=0):
    """Draw the cell grid at (x, y). On the device: per changed row, the span of changed cells is
    cleared (zeros = transparent, the plane shows the Ashen Ember background) and each glyph is
    written from an 8-bit coverage atlas tinted with its colour. Cells with an explicit background
    are filled opaque. fade_right: alpha ramp over the last N cells (a cropped view)."""
    ui.flush()
    gw, gh = t.cols * cw, t.rows * ch
    fr, fb = font("mono", cw / .6, 400), font("mono-b", cw / .6, 700)
    asc, desc = [v / SS for v in fr.getmetrics()]
    base = round((ch - (asc + desc)) / 2 + asc)
    masks = {}
    def mk(key):
        if key not in masks:
            img = Image.new("L", (gw * SS, gh * SS), 0); masks[key] = (img, ImageDraw.Draw(img))
        return masks[key][1]
    cur = (t.x if t.x < t.cols else t.cols - 1, t.y) if cursor else None
    order = []
    for r, row in enumerate(t.grid):
        for c, (g, fc, bc, bold) in enumerate(row):
            if cur == (c, r) and not hollow:
                fc, bc = AE_BG, AE_FG
            if bc is not None:
                mk(("bg", bc)).rectangle([c * cw * SS, r * ch * SS, (c + 1) * cw * SS - 1, (r + 1) * ch * SS - 1], fill=255)
            if g != " ":
                mk(("fg", fc)).text((c * cw * SS, (r * ch + base) * SS), g, font=fb if bold else fr, fill=255, anchor="ls")
    if cur and hollow:
        c, r = cur; mk(("fg", AE_FG)).rectangle([c * cw * SS + 1, r * ch * SS + 1, (c + 1) * cw * SS - 2, (r + 1) * ch * SS - 2], outline=255, width=wpx(1.5))
    ramp = None
    if fade_right:
        xs = np.arange(gw, dtype=np.float32)
        ramp = np.clip((gw - xs) / (fade_right * cw), 0, 1)[None, :]
    for kind in ("bg", "fg"):
        for (kk, col), (img, _) in masks.items():
            if kk != kind: continue
            m = np.asarray(img.reduce(SS), np.float32) / 255
            if ramp is not None: m = m * ramp
            ui.over(col, m, x, y)

def cell_base(cw, ch):
    fr = font("mono", cw / .6, 400); asc, desc = [v / SS for v in fr.getmetrics()]
    return round((ch - (asc + desc)) / 2 + asc)

# ---- what the sessions show (real formats: busybox 1.36 top/uptime/ls, /etc/profile PS1, luxfetch)
Y_, Wb, R_, G_, N_, C_, M_, O_, D_ = "\033[1;33m", "\033[1;37m", "\033[0;31m", "\033[0;32m", "\033[0m", "\033[0;36m", "\033[0;35m", "\033[0;33m", "\033[0;37m"
def PS(cmd=""): return Y_ + "root@luxmips" + N_ + ":~# " + cmd

def luxfetch():
    """The output of luxmips/distro/profile/usr/local/bin/luxfetch with today's values."""
    l0 = " " * 29
    l1 = Y_ + "          .-'''-.      " + R_ + "_.-'  "
    l2 = Y_ + "         /       \\  " + O_ + "_.-'     "
    l3 = Wb + " -------" + Y_ + "|    " + Wb + "o" + Y_ + "    |" + G_ + "=-------  "
    l4 = Y_ + "         \\       /  " + C_ + "`-._     "
    l5 = Y_ + "          `-...-'      " + M_ + "`-._  "
    l6 = "           " + Y_ + "lux" + D_ + "mips           "
    i = lambda logo, key, val: "  " + Wb + logo + N_ + "  " + Y_ + "%-9s" % key + N_ + " " + val
    out = ["", i(l0, "", Y_ + "root@" + HOST + N_), i(l1, "", "---------------"),
           i(l2, "OS", "LuxMIPS Rolling (Lumen) mipsel"), i(l3, "Host", "VF320 projector (HiChip D3100)"),
           i(l4, "Kernel", KERNEL), i(l5, "Uptime", "3h 12m"), i(l0, "Packages", "3 (prism)"),
           i(l6, "CPU", "MIPS 74Kc @ 1188MHz"), i(l0, "Memory", "24M / 59M"), i(l0, "Swap", "2M / 96M"), i(l0, "IP", IP),
           "      \033[41m   \033[43m   \033[42m   \033[46m   \033[44m   \033[45m   " + N_, ""]
    return out

def ls_bin(cols):
    names = sorted(["luxbench", "luxfetch", "lux-hwdump", "lux-memprobe", "membw", "memlat", "neofetch", "prism", "vf-mode"])
    cw = max(map(len, names)) + 2; nc = max(1, cols // cw); nr = -(-len(names) // nc); nc = -(-len(names) // nr)
    rows = []
    for r in range(nr):
        cells = [names[c * nr + r] for c in range(nc) if c * nr + r < len(names)]
        rows.append("".join("\033[1;32m" + n + N_ + " " * (cw - len(n)) if j < len(cells) - 1 else "\033[1;32m" + n + N_ for j, n in enumerate(cells)))
    return rows

PROCS = [(731, 1, "S", "14212", 24, 9, "/usr/bin/luxmenu"), (1207, 1188, "R", "2132", 4, 4, "top"),
         (1150, 640, "S", "1884", 3, 1, "dropbear -R -p 22"), (1193, 640, "S", "1884", 3, 1, "dropbear -R -p 22"),
         (402, 1, "S", "5404", 9, 0, "wpa_supplicant -B -Dnl80211 -iwlan0 -c/etc/wpa_supplicant.conf"),
         (455, 1, "S", "1644", 3, 0, "udhcpc -f -S -i wlan0"), (640, 1, "S", "1600", 3, 0, "dropbear -R -p 22"),
         (1188, 1150, "S", "1652", 3, 0, "-sh"), (1199, 1193, "S", "1652", 3, 0, "-sh"), (380, 1, "S", "1640", 3, 0, "syslogd"),
         (382, 1, "S", "1640", 3, 0, "klogd"), (512, 1, "S", "1640", 3, 0, "/sbin/getty 115200 ttyS0"),
         (514, 1, "S", "1640", 3, 0, "/sbin/getty 38400 tty1"), (1, 0, "S", "1640", 3, 0, "init"),
         (60, 2, "SW", "0", 0, 0, "[kswapd0]"), (11, 2, "IW", "0", 0, 0, "[rcu_preempt]"), (9, 2, "SW", "0", 0, 0, "[ksoftirqd/0]"),
         (2, 0, "SW", "0", 0, 0, "[kthreadd]"), (88, 2, "IW<", "0", 0, 0, "[kworker/0:1H-kblockd]"), (96, 2, "SW", "0", 0, 0, "[zram0]"),
         (102, 2, "IW", "0", 0, 0, "[kworker/u2:2-events_unbound]"), (14, 2, "IW", "0", 0, 0, "[kworker/0:2-events]")]
def top(cols, rows):
    """busybox top: header lines are cut to the terminal width, the column header is inverse video."""
    cut = lambda s: s[:cols - 1]
    out = [cut("Mem: 35784K used, 24636K free, 412K shrd, 1812K buff, 12044K cached"),
           cut("CPU:  14% usr   6% sys   0% nic  79% idle   0% io   0% irq   0% sirq"),
           cut("Load average: 0.31 0.22 0.14 2/43 1207"),
           "\033[7m" + cut("  PID  PPID USER     STAT   VSZ %VSZ %CPU COMMAND") + "\033[m"]
    for pid, ppid, st, vsz, pv, pc, cmd in PROCS[:rows - 4]:
        out.append(cut("%5d %5d %-8s %-4s %5s%4d%%%4d%% %s" % (pid, ppid, "root", st, vsz, pv, pc, cmd)))
    return out

def sess_shell(cols):
    out = [PS("head -5 /etc/os-release"), 'NAME="LuxMIPS"', "ID=luxmips", 'VERSION="Rolling (Lumen)"', "BUILD_ID=20261010.3",
           'VARIANT="Rolling testing"', PS("uname -r"), KERNEL, PS("cat /proc/loadavg"), "0.31 0.22 0.14 2/43 1207",
           PS("ls /usr/local/bin")] + ls_bin(cols) + [PS()]
    return out

def sess_meminfo():
    return [PS("head -6 /proc/meminfo"), "MemTotal:          60420 kB", "MemFree:           18236 kB",
            "MemAvailable:      31876 kB", "Buffers:            1812 kB", "Cached:            12044 kB",
            "SwapCached:          312 kB", PS("uname -m"), "mips", PS()]

def sess_ping(n=6):
    out = [PS("ping 10.20.88.1"), "PING 10.20.88.1 (10.20.88.1): 56 data bytes"]
    for i, t in enumerate((3.41, 2.87, 5.02, 2.95, 3.18, 2.76, 4.40, 3.05)[:n]):
        out.append("64 bytes from 10.20.88.1: seq=%d ttl=64 time=%.3f ms" % (i, t))
    return out

def mk_term(cols, rows, lines, final_prompt=False):
    t = Term(cols, rows)
    t.write("\n".join(lines))
    return t

# ---------------------------------------------------------------- HOME: Prism, six rays
HOME = [("Cast", "Mirror a phone over Wi-Fi", "cast"), ("HDMI", "Laptop by cable  ·  no signal", "hdmi"),
        ("Media", "USB stick  ·  84 files", "media"), ("Apps", "5 apps  ·  Terminal: 1 session", "apps"),
        ("Settings", "Wi-Fi, picture, sound, system", "settings")]
A_CX, A_CY, A_R = 368, 352, 66
PITCH, NODE_X, ICON_X, NAME_X = 98, 786, 838, 872
NH = 5; MID = (NH - 1) / 2
def a_y(i): return A_CY + (i - MID) * PITCH

_fan_cache = {}
def fan_layers():
    """Per destination: its soft band resting and lit (plane content). Cached for the animation.
    A lit patch also carries the node's bloom and a faint pool of the ray's colour behind the label."""
    if _fan_cache: return _fan_cache
    x = np.arange(W, dtype=np.float32)
    ramp = (np.clip((x - (A_CX + A_R + 6)) / 110, 0, 1) * np.clip((NODE_X - x) / 70, 0, 1) ** .7)[None, :, None]
    for i, col in enumerate(SPEC):
        ey = a_y(i)
        def wedge(hw, c):
            img = Image.new("RGB", (W, H)); ImageDraw.Draw(img).polygon([(A_CX, A_CY - 1), (A_CX, A_CY + 1), (NODE_X, ey + hw), (NODE_X, ey - hw)], fill=c)
            return np.asarray(img, np.float32) / 255
        def soft(fn, blur):
            img = Image.new("RGB", (W, H)); fn(ImageDraw.Draw(img)); return fblur(np.asarray(img, np.float32) / 255, blur)
        node = lambda r, c: (lambda d: d.ellipse([NODE_X - r, ey - r, NODE_X + r, ey + r], fill=c))
        rest = fblur(wedge(11, k(col, .5)), 10) * ramp + soft(node(4, k(col, .7)), 3) * .8
        lit = (fblur(wedge(15, col), 10) * 1.05 + fblur(wedge(26, k(col, .6)), 30) * .55) * ramp
        lit = lit + soft(node(9, col), 7) * .9 + soft(lambda d: d.ellipse([NAME_X - 70, ey - 64, NAME_X + 420, ey + 76], fill=k(col, .5)), 44) * .32
        _fan_cache[i] = (rest.astype(np.float32), lit.astype(np.float32))
    return _fan_cache

def ray_geom(pos):
    """Start (on the lens rim) and end (on the node ring) of the live ray for a fractional focus position."""
    ex, ey = NODE_X, A_CY + (pos - MID) * PITCH
    ang = math.atan2(ey - A_CY, ex - A_CX); c, s = math.cos(ang), math.sin(ang)
    return (A_CX + (A_R + 3) * c, A_CY + (A_R + 3) * s), (ex - 12 * c, ey - 12 * s), ang

def home(pos=3.0, labels=None, photon=None, ray_photon=None, flash=0.0, fan=1.0, chrome=True):
    """pos: where the live ray points (fractional while it swings); labels: per item (sprite, alpha)
    with sprite "lit" or "rest" -- a label box only ever shows ONE sprite (motion item 2);
    photon: 0..1 along the beam; ray_photon: 0..1 along the lit ray; flash: 0..1 the node answering."""
    if labels is None:
        labels = [("lit" if i == round(pos) else "rest", 1.0) for i in range(NH)]
    pl = Plane(); ui = UI()
    beam(pl, ui, 0, A_CX - A_R, A_CY)
    lens(pl, ui, A_CX, A_CY, A_R, fringe=True)
    # Exit glint is rendered dynamically on the OSD layer along the lens rim at the live ray angle.
    fl = fan_layers()
    for i in range(NH):
        e = max(0.0, 1 - abs(pos - i))
        pl.acc += fan * (fl[i][0] * (.95 * (1 - e)) + fl[i][1] * e)
    (sx, sy), (ex, ey), ang = ray_geom(pos)
    rc = mix(spec_at(pos), (255, 255, 255), .3)
    if fan > 0:
        line(ui, [(sx, sy), (ex, ey)], rc, 6, .16 * fan)
        grad_line(ui, (sx, sy), (ex, ey), BEAM, rc, 2.2, fan)
    for i, (name, sub, ic) in enumerate(HOME):
        y = a_y(i); spr, la = labels[i]
        on = max(0.0, 1 - abs(pos - i))
        nc = mix(SPEC[i], (255, 255, 255), .3)
        if on < 1: disc(ui, NODE_X, y, 3, mix(k(SPEC[i], .8), LINE, .15), (1 - on) * fan)
        if on > 0:
            ring(ui, NODE_X, y, 9, nc, 2.4, on * fan); disc(ui, NODE_X, y, 2.4, BEAM, on * fan)   # the node becomes a tiny lens
        # resting and lit label: two pre-rendered sprites, same icon centre and same ink edge
        if spr == "rest":
            icon(ui, ic, ICON_X, y, 12, MUTE, la * fan)
            T(ui, NAME_X, y + 13, name, 36, 420, DIM, la * fan, ink=True)
        else:
            icon(ui, ic, ICON_X, y - 9, 15, INK, la * fan, 2.4)
            T(ui, NAME_X, y + 8, name, 52, 620, INK, la * fan, ink=True)
            T(ui, NAME_X, y + 44, sub, 24, 420, mix(SPEC[i], INK, .45), la * fan, ink=True)
    if photon is not None:                                                # the idle photon: a 48x8 sprite
        px = photon * (A_CX - A_R)
        line(ui, [(max(0, px - 46), A_CY), (px, A_CY)], (255, 255, 255), 5, .35, cap=False); disc(ui, px, A_CY, 4, (255, 255, 255))
    if ray_photon is not None:                                            # ... continuing along the lit ray
        qx, qy = sx + (ex - sx) * ray_photon, sy + (ey - sy) * ray_photon
        line(ui, [(qx - 40 * math.cos(ang), qy - 40 * math.sin(ang)), (qx, qy)], (255, 255, 255), 5, .3, cap=False); disc(ui, qx, qy, 4, (255, 255, 255))
    if flash > 0:
        fy = A_CY + (pos - MID) * PITCH
        ring(ui, NODE_X, fy, 9 + 14 * flash, rc, 2, .7 * (1 - flash)); disc(ui, NODE_X, fy, 4, (255, 255, 255), 1 - flash)
    if chrome:
        wordmark(ui, 64, 84, 30)
        status(ui, clock=False)
        db = a_y(NH - 1) + 13                                                  # the date shares the last label's baseline
        T(ui, 64, db - 42, CLOCK, 92, 220, INK, .95, feat=["tnum"], ink=True)
        T(ui, 64, db, DATE, 24, 420, DIM, ink=True)
        hints(ui, [("UD", "Choose"), ("OK", "Open"), ("BACK", "Ambient"), ("MENU", "Picture & sound"), ("VOL", "Volume")])
    ui.flush()
    return pl, ui

# ---------------------------------------------------------------- waiting skeleton: Cast and HDMI share it
def waiting_left(pl, ui, accent, src_icon, phase=0.35, arrive=0.0):
    """Dim lens, a dashed trace from the source (a phone or a laptop, drawn at the left edge) and a
    slow photon. arrive 0..1: the beam shoots in and the lens lights."""
    cx, cy, R = A_CX, 344, A_R
    icon(ui, src_icon, 92, cy, 20 if src_icon == "phone" else 24, MUTE, 1 - .5 * arrive, 2.0)
    x0 = 92 + (14 if src_icon == "phone" else 28)
    dashed(ui, x0 + 10, cx - R - 10, cy, MUTE, 2, .9 * (1 - arrive), 12, 14)
    if arrive > 0: beam(pl, ui, x0 + 10, x0 + 10 + (cx - R - x0 - 10) * arrive, cy)
    lens(pl, ui, cx, cy, R, power=.28 + .72 * arrive, core=arrive > .5, ring_a=.62 + .38 * arrive)
    px = x0 + 14 + phase * (cx - R - x0 - 28)
    if arrive == 0:
        line(ui, [(max(x0 + 10, px - 40), cy), (px, cy)], BEAM, 4, .3, cap=False); disc(ui, px, cy, 4, BEAM)
    pl.blob(1160, 690, 240, k(accent, .15), 170)

def cast_wait(phase=0.35, arrive=0.0):
    """Cast = a phone mirroring its screen over Wi-Fi (AirPlay, Miracast). No commands, no ports."""
    pl = Plane(); ui = UI()
    waiting_left(pl, ui, C_CAST, "phone", phase, arrive)
    wordmark(ui, 64, 84, 30); status(ui)
    x0 = 560
    line(ui, [(x0, 170), (x0 + 32, 170)], C_CAST, 3, .95, cap=False)
    caps(ui, x0 + 44, 176, "Cast  ·  ready", DIM)
    T(ui, x0, 244, "Mirror your phone", 52, 620, INK, ink=True)
    T(ui, x0, 284, "Open screen mirroring on the phone and pick this name:", 24, 420, DIM, ink=True)
    # the name to pick, set like a row of the phone's own device list
    rrect(ui, x0, 312, 1216, 384, 12, mix(LINE, DIM, .25), 1.5)
    icon(ui, "cast", x0 + 36, 348, 13, LUX, 1, 2.2)
    T(ui, x0 + 70, 361, HOST, 36, 620, INK)
    T(ui, 1192, 358, "this projector", 22, 420, MUTE, anchor="r")
    cols = [("iPhone, iPad", ["Control Centre", "Screen Mirroring"]), ("Android", ["Quick settings", "Smart View or Screen cast"])]
    for j, (who, steps) in enumerate(cols):
        cx = x0 + j * 330
        caps(ui, cx, 432, who)
        for s_i, st in enumerate(steps):
            yy = 466 + s_i * 32
            if s_i: icon(ui, "chev", cx + 4, yy - 8, 7, MUTE, 1, 1.8)
            T(ui, cx + (20 if s_i else 0), yy, st, 22, 420, INK if s_i == 0 else DIM)
    disc(ui, x0 + 6, 566, 4.5, OKC, .5 + .5 * abs(math.sin(phase * math.pi)))
    T(ui, x0 + 24, 574, "AirPlay and Miracast ready  ·  an iPhone needs " + WIFI, 22, 420, DIM)
    icon(ui, "hdmi", x0 + 6, 604, 6.5, MUTE, 1, 1.6)
    T(ui, x0 + 24, 612, "A laptop? Use HDMI.", 22, 420, MUTE)
    hints(ui, [("BACK", "Home"), ("MENU", "Picture & sound"), ("VOL", "Volume")])
    ui.flush()
    return pl, ui

def cast_picture(hold=0.6):
    """A phone's picture is running; BACK went down 0.6 s ago. A short BACK only shows the line on
    the left; holding fills the bar on the right and stops mirroring at 1 s."""
    pl = Plane(); ui = UI()
    pl.acc = fblur(np.asarray(thumb(W, H, sunx=.62), np.float32) / 255, 1.2) * .9   # stand-in for the phone's picture
    y = np.arange(H, dtype=np.float32)[:, None]
    ui.over((4, 3, 2), np.broadcast_to(ease_arr(np.clip((y - 560) / 160, 0, 1)) * .72, (H, W)).astype(np.float32).copy())   # bottom scrim sprite
    disc(ui, 70, 670, 4.5, C_CAST)
    x = 84 + T(ui, 84, 678, "Cast", 22, 600, INK)
    T(ui, x, 678, "  ·  Anna's iPhone  ·  AirPlay  ·  1280×720  ·  30 fps", 22, 420, DIM)
    leave_bar(ui, 1216, 678, hold, "Stop mirroring", over_picture=True)
    ui.flush()
    return pl, ui

def hdmi_wait(phase=0.35):
    """HDMI = the laptop path: a cable, no software."""
    pl = Plane(); ui = UI()
    waiting_left(pl, ui, C_HDMI, "laptop", phase)
    wordmark(ui, 64, 84, 30); status(ui)
    x0 = 560
    line(ui, [(x0, 170), (x0 + 32, 170)], C_HDMI, 3, .95, cap=False)
    caps(ui, x0 + 44, 176, "HDMI  ·  no signal", DIM)
    T(ui, x0, 244, "Connect a laptop", 52, 620, INK, ink=True)
    T(ui, x0, 284, "With an HDMI cable. The picture appears by itself.", 24, 420, DIM, ink=True)
    steps = [("Cable into the HDMI socket", None), ("Duplicate the display", "Win+P  ·  Super+P"),
             ("Best picture", "1280×720  ·  60 Hz")]
    for i, (s, v) in enumerate(steps):
        y = 352 + i * 62
        ring(ui, x0 + 14, y - 8, 14, MUTE, 1.5)
        T(ui, x0 + 14, y - 1, str(i + 1), 18, 600, DIM, anchor="m", feat=["tnum"])
        T(ui, x0 + 44, y, s, 24, 420, INK)
        if v: T(ui, 1208, y, v, 22, 0, DIM, anchor="r", face="mono")
        line(ui, [(x0, y + 22), (1216, y + 22)], LINE, 1.5, cap=False)
    disc(ui, x0 + 6, 566, 4.5, mix(C_HDMI, MUTE, .4), .5 + .5 * abs(math.sin(phase * math.pi)))
    T(ui, x0 + 24, 574, "Waiting for a signal  ·  sound comes with the picture", 22, 420, DIM)
    icon(ui, "phone", x0 + 6, 604, 7.5, MUTE, 1, 1.6)
    T(ui, x0 + 24, 612, "A phone? Use Cast.", 22, 420, MUTE)
    hints(ui, [("BACK", "Home"), ("MENU", "Picture & sound"), ("VOL", "Volume")])
    ui.flush()
    return pl, ui

# ---------------------------------------------------------------- TERMINAL
QR_MOD, QR_QUIET, INVITE_MOD = 14, 4, 9
def term_wait(phase=0.35, card=1.0, beam_in=1.0):
    """No session yet: the projector projects its own SSH command as a QR card."""
    pl = Plane(); ui = UI()
    header(pl, ui, "Terminal", C_TERM, "SSH mirror")
    n = qr_matrix(SSH_CMD).shape[0]; size = (n + 2 * QR_QUIET) * QR_MOD
    qx, qy = 296, 128; ly = qy + size // 2
    lx, R = 150, 28
    beam(pl, ui, 0, (lx - R) * beam_in, ly, beam_in)
    lens(pl, ui, lx, ly, R, power=.4 + .6 * beam_in, core=beam_in >= 1)
    if card >= 1 and beam_in >= 1 and phase < .45:                        # a photon every 2 s, as on Cast
        px = phase / .45 * (lx - R)
        line(ui, [(max(0, px - 40), ly), (px, ly)], (255, 255, 255), 5, .3, cap=False); disc(ui, px, ly, 4, (255, 255, 255))
    if card > 0:
        # the cone: light leaving the small lens and opening onto the card (plane, pre-rendered)
        pl.add(lambda d: d.polygon([(lx + R, ly - 4), (lx + R, ly + 4), (qx + 6, qy + size - 26), (qx + 6, qy + 26)], fill=k(LUX, .55)), 14, .42 * card)
        pl.add(lambda d: d.rounded_rectangle([qx - 6, qy - 6, qx + size + 6, qy + size + 6], 18, fill=k(QR_LIGHT, .9)), 30, .30 * card)
        ui.flush()
        sz, _ = qr_card(ui, qx, qy, SSH_CMD, QR_MOD, QR_QUIET)
        if card < 1:                                                       # (motion only) the card switches on in one step
            pass
        T(ui, qx + size / 2, qy + size + 34, "Scan with a phone to copy the command", 22, 420, DIM, anchor="m")
    x0 = 822
    line(ui, [(x0, 170), (x0 + 32, 170)], C_TERM, 3, .95, cap=False)
    caps(ui, x0 + 44, 176, "Terminal  ·  listening", DIM)
    T(ui, x0, 240, "Waiting for SSH", 52, 620, INK, ink=True)
    T(ui, x0, 280, "Log in from a laptop on " + WIFI + ".", 24, 420, DIM, ink=True)
    T(ui, x0, 310, "The session appears here, large.", 24, 420, DIM, ink=True)
    caps(ui, x0, 366, "On the laptop")
    rrect(ui, x0, 382, 1216, 440, 10, mix(LINE, DIM, .25), 1.5)
    T(ui, x0 + 18, 419, "$", 24, 0, MUTE, face="mono"); T(ui, x0 + 46, 419, SSH_CMD, 24, 0, INK, face="mono")
    rows = [("Projector", HOST, "inter"), ("Host key", HOSTKEY, "mono")]
    for i, (kk, v, f) in enumerate(rows):
        y = 488 + i * 38
        T(ui, x0, y, kk, 22, 420, MUTE)
        T(ui, x0 + 104, y, v, 22, 600 if f == "inter" else 0, INK if f == "inter" else DIM, face=f)
        line(ui, [(x0, y + 14), (1216, y + 14)], LINE, 1, .8, cap=False)
    disc(ui, x0 + 6, 588, 4.5, OKC, .5 + .5 * abs(math.sin(phase * math.pi)))
    T(ui, x0 + 24, 596, "Port 22  ·  up to four on screen", 22, 420, DIM)
    hints(ui, [("BACKHOLD", "Leave"), ("MENU", "Picture & sound"), ("VOL", "Volume")])
    ui.flush()
    return pl, ui

def first_launch_hint(ui, app, xr=1216, y=672):
    """Shown for 4 s the first time an app opens (remembered per app), and again after a short BACK
    that the app used for itself. A dark rounded backing so it reads over anything, then the legend."""
    label = "Hold to leave " + app
    w = tw("BACK", 18, 650, .08) + 22 + 34 + 11 + tw(label, 22, 450) + 32
    ui.flush()
    rrect(ui, xr - w, y - 30, xr, y + 14, 12, (8, 9, 10), fill=True, a=.86)
    rrect(ui, xr - w, y - 30, xr, y + 14, 12, mix(LINE, DIM, .3), 1.5)
    ui.flush()
    hints(ui, [("BACKHOLD", label)], y=y + 2, x=xr - w + 16)

# pane geometry: thin header (baseline +24), line (+38), grid from +48
CELL_L, CELL_M = (13, 26), (11, 23)
def pane(pl, ui, box, who, t, cell, lit, side="l", dur="12 min", activity=False, cursor=True, fade_right=0, compact=False):
    x0, y0, x1, y1 = box
    hb, ly, gt = y0 + 24, y0 + 38, y0 + 48
    if lit:
        ui.plate(x0 - 8, y0 - 2, x1 + 8, ly, LUX, .11, fade=40)
        pts = [(0, ly), (x1, ly)] if side == "l" else [(W, ly), (x0, ly)]
        lightpath(ui, pts); disc(ui, pts[1][0], ly, 4, BEAM)
        pl.add(lambda d: d.rectangle([x0 + 40, ly - 10, x1 - 40, ly + 10], fill=k(LUX, .5)), 24, .16)   # spill of the lit line on the wall
    else:
        line(ui, [(x0, ly), (x1, ly)], LINE, 1.5, cap=False)
    mc = LUX if lit else MUTE
    ring(ui, x0 + 9, hb - 8, 8, mc, 2.0)
    if lit: disc(ui, x0 + 9, hb - 8, 2.6, BEAM)
    x = x0 + 28
    if not compact:
        x += T(ui, x, hb, "root", 22, 600 if lit else 420, INK if lit else DIM)
        x += T(ui, x, hb, "  from  ", 22, 420, MUTE)
    T(ui, x, hb, who, 22, 0, INK if lit else DIM, face="mono")
    xr = x1
    if not compact:
        xr -= T(ui, xr, hb, dur, 22, 420, DIM, anchor="r", feat=["tnum"]) + 22
        xr -= T(ui, xr, hb, "%d × %d" % (t.cols, t.rows), 22, 0, MUTE, anchor="r", face="mono") + 18
    else:
        xr -= 6                                                           # a strip pane: address and activity only
    if activity:
        disc(ui, xr, hb - 8, 4, AMBER, .9)
    term_render(ui, t, x0, gt, *cell, cursor=cursor, hollow=not lit, fade_right=fade_right)

def term_plane():
    pl = Plane(AE_BG)                                                    # the scheme's background, flat, on the plane
    return pl

SESS_A, SESS_B, SESS_C, SESS_D, SESS_E = "10.20.88.31", "10.20.88.42", "10.20.88.57", "10.20.88.64", "10.20.88.73"

def term_one():
    pl = term_plane(); ui = UI()
    cols, rows = (1216 - 64) // CELL_L[0], (686 - 88) // CELL_L[1]
    lines = [PS("luxfetch")] + luxfetch() + [PS("uptime"), " 21:47:09 up  3:12,  1 users,  load average: 0.31, 0.22, 0.14",
             PS("ls /usr/local/bin")] + ls_bin(cols) + [PS("cat /proc/loadavg"), "0.31 0.22 0.14 1/41 1203", PS()]
    t = mk_term(cols, rows, lines)
    pane(pl, ui, (64, 40, 1216, 686), SESS_A, t, CELL_L, True, "l", "12 min")
    first_launch_hint(ui, "Terminal")                                     # first launch only, 4 s
    ui.flush()
    return pl, ui

def term_two():
    pl = term_plane(); ui = UI()
    gut = 32; pw = (1152 - gut) // 2
    cols, rows = pw // CELL_M[0], (686 - 88) // CELL_M[1]
    ta = mk_term(cols, rows, top(cols, rows), True)
    tb = mk_term(cols, rows, sess_shell(cols))
    pane(pl, ui, (64, 40, 64 + pw, 686), SESS_A, ta, CELL_M, False, "l", "34 min", activity=True, cursor=False)
    pane(pl, ui, (1216 - pw, 40, 1216, 686), SESS_B, tb, CELL_M, True, "r", "12 min")
    ui.flush()
    return pl, ui

def invite(pl, ui, box):
    """An empty quarter: the same QR, smaller, and the command. It is the waiting screen in miniature."""
    x0, y0, x1, y1 = box
    mod = INVITE_MOD; n = qr_matrix(SSH_CMD).shape[0]; size = (n + 8) * mod
    qx, qy = x0, y0 + (y1 - y0 - size) // 2
    pl.add(lambda d: d.rounded_rectangle([qx - 4, qy - 4, qx + size + 4, qy + size + 4], 12, fill=k(QR_LIGHT, .9)), 22, .25)
    qr_card(ui, qx, qy, SSH_CMD, mod, 4, rad=8)
    tx = qx + size + 30                                                   # the text block is centred on the card
    caps(ui, tx, qy + 72, "Room for one more", LUX)
    T(ui, tx, qy + 120, "ssh root@", 24, 0, INK, face="mono")
    T(ui, tx, qy + 150, IP, 24, 0, INK, face="mono")
    T(ui, tx, qy + 196, "Scan or type it and", 22, 420, DIM)
    T(ui, tx, qy + 224, "a fourth pane opens.", 22, 420, DIM)

def term_grid():
    pl = term_plane(); ui = UI()
    gut = 32; pw = (1152 - gut) // 2; ph = (646 - 22) // 2
    cols = pw // CELL_M[0]
    boxes = [(64, 40, 64 + pw, 40 + ph), (1216 - pw, 40, 1216, 40 + ph), (64, 686 - ph, 64 + pw, 686), (1216 - pw, 686 - ph, 1216, 686)]
    rows = (ph - 48) // CELL_M[1]
    ta = mk_term(cols, rows, top(cols, rows))
    tb = mk_term(cols, rows, sess_shell(cols))
    tc = mk_term(cols, rows, sess_meminfo())
    pane(pl, ui, boxes[0], SESS_A, ta, CELL_M, False, "l", "34 min", activity=True, cursor=False)
    pane(pl, ui, boxes[1], SESS_B, tb, CELL_M, False, "r", "12 min")
    pane(pl, ui, boxes[2], SESS_C, tc, CELL_M, True, "l", "3 min")
    invite(pl, ui, boxes[3])
    ui.flush()
    return pl, ui

def term_many():
    """Five or more: the session that typed last gets the large pane, the others become a strip of
    cropped mini panes (not resized). Up to four in the strip; more page with Left/Right."""
    pl = term_plane(); ui = UI()
    cols = (1216 - 64) // CELL_L[0]; rows = (474 - 88) // CELL_L[1]
    td = mk_term(cols, rows, [PS("luxfetch")] + luxfetch() + [PS()])
    pane(pl, ui, (64, 40, 1216, 474), SESS_D, td, CELL_L, True, "l", "1 min")
    gut = 24; cw_ = (1152 - 3 * gut) // 4; y0 = 500
    crows = (686 - (y0 + 48)) // CELL_M[1]; ccols = cw_ // CELL_M[0]
    big = 50
    strip = [(SESS_A, top(big, crows + 4)[:crows], "34 min", True, False),
             (SESS_B, sess_shell(big)[-crows:], "12 min", False, True),
             (SESS_C, sess_meminfo()[-crows:], "3 min", False, True),
             (SESS_E, sess_ping(8)[-crows:], "2 min", True, False)]
    for i, (who, lines, dur, act, cur) in enumerate(strip):
        x0 = 64 + i * (cw_ + gut)
        t = Term(ccols, crows)
        for j, ln in enumerate(lines[-crows:]):                                # a cropped view: no wrapping, no resize
            wide = Term(400, 1).write(ln)
            t.grid[j] = wide.grid[0][:ccols]
        t.x, t.y = len("root@luxmips:~# "), crows - 1                         # the prompt's cursor, when the last line is a prompt
        pane(pl, ui, (x0, y0, x0 + cw_, 686), who, t, CELL_M, False, "l", dur, activity=act, cursor=cur, fade_right=3, compact=True)
    ui.flush()
    return pl, ui

# ---------------------------------------------------------------- APPS: an optical bench of rails
APPS = [("Picture", [("Test pattern", "pattern", True, "Grid, greys and colour bars for focus, keystone and brightness."),
                     ("Ambient", "ambient", True, "The clock and slow light; also what the projector does when idle."),
                     ("Lamp", "lamp", False, "The projector as a room light: one calm colour, dimmable."),
                     ("Timer", "timer", False, "A countdown large enough for a talk, with a gentle last minute."),
                     ("Slides", "slides", False, "PDF pages or photos from the USB stick, one key per slide.")]),
        ("System", [("Terminal", "terminal", True, "Mirror SSH sessions on the wall, up to four side by side."),
                    ("Monitor", "monitor", True, "CPU, memory, swap and Wi-Fi in large type, readable from the sofa."),
                    ("Packages", "prism", False, "Install and remove apps with prism, the LuxMIPS package manager."),
                    ("Speed test", "speed", False, "Wi-Fi throughput to a phone: will a cast stream fit?"),
                    ("Wi-Fi scan", "wifi", False, "Networks, channels and signal around the projector."),
                    ("Logs", "logs", False, "The system log, newest first, readable from across the room."),
                    ("Stick check", "stick", False, "Check and repair the USB stick's file system."),
                    ("Backup", "backup", False, "Save settings and Wi-Fi to the USB stick, and restore them.")]),
        # Category=Games: the real entry is /usr/share/luxmips/apps/doom2.app (Name, Comment, Exec,
        # Category, Remote=yes, Leave=hold-back, Needs=DOOM2.WAD)
        ("Games", [("DOOM II", "flame", True, "Hell on Earth, id Software 1994"),
                   ("Retro games", "games", False, "8-bit consoles at their own resolution, scaled by the hardware like DOOM II.")]),
        ("Phone & sound", [("Web remote", "remote", False, "Scan a code; the phone becomes the remote, with a keyboard."),
                           ("File drop", "drop", False, "Send photos and films from a phone straight to the USB stick."),
                           ("Radio", "radio", False, "Internet radio with a quiet now-playing screen."),
                           ("Sketch", "sketch", False, "Draw with a finger on the phone; the lines appear on the wall.")])]
RAIL_Y = [374, 476, 578]                            # three rails per page; more groups page as a whole
SLOT_X0, SLOT_P, SLOTS = 340, 146, 6
RAIL_X0 = 96
def apps(focus=(2, 0)):
    pl = Plane(); ui = UI()
    n_inst = sum(a[2] for g in APPS for a in g[1]); n_prop = sum(not a[2] for g in APPS for a in g[1])
    header(pl, ui, "Apps", C_APPS, "%d installed  ·  %d proposed" % (n_inst, n_prop))
    fr, fs = focus
    gname, items = APPS[fr]; name, ic, inst, desc = items[fs]
    # the detail band for the focused app; the last line restates the system rule for leaving
    caps(ui, 96, 166, "%s  ·  %d of %d" % (gname, fs + 1, len(items)), LUX)
    T(ui, 96, 226, name, 52, 620, INK, ink=True)
    T(ui, 96, 264, desc, 24, 420, DIM, ink=True)
    T(ui, 96, 296, "Hold BACK for a second to leave it, as in every app.", 22, 420, MUTE, ink=True)
    if inst:
        disc(ui, 1216 - tw("INSTALLED", 18, 600, .11) - 16, 160, 4.5, OKC); caps(ui, 1216, 166, "Installed", mix(OKC, INK, .35), anchor="r")
    else:
        dashed_ring(ui, 1216 - tw("PROPOSAL", 18, 600, .11) - 18, 160, 7, DIM, 1.5, 1, 8); caps(ui, 1216, 166, "Proposal", DIM, anchor="r")
    dashed_ring(ui, 1216 - tw("in this mockup: proposal, not built yet", 22, 420) - 18, 196, 7, MUTE, 1.5, 1, 8)
    T(ui, 1216, 204, "in this mockup: proposal, not built yet", 22, 420, MUTE, anchor="r")
    for r, (g, its) in enumerate(APPS[:3]):
        y = RAIL_Y[r]; on_rail = r == fr
        caps(ui, RAIL_X0, y - 14, g, LUX if on_rail else MUTE)              # the group name sits ON the rail, like a category on its line
        xs = [SLOT_X0 + i * SLOT_P for i in range(min(SLOTS, len(its)))]
        rad = lambda i: 31 if (on_rail and i == fs) else 25
        # the rail: segments between the elements, never through them (an element is glass: the
        # beam enters at its rim, as on Home). On the focused rail the segments up to the focused
        # element are the light path, entering from the left edge; the rest stay hairlines.
        edges = [(RAIL_X0 if not on_rail else 0, None)] + [(x, i) for i, x in enumerate(xs)]
        for (xa, ia), (xb, ib) in zip(edges, edges[1:]):
            a_ = xa + (rad(ia) + 4 if ia is not None else 0); b_ = xb - rad(ib) - 4
            if b_ <= a_: continue
            if on_rail and ib is not None and ib <= fs:
                lightpath(ui, [(a_, y), (b_, y)])
            else:
                line(ui, [(a_, y), (b_, y)], LINE, 1.5, cap=False)
        end = xs[-1] + rad(len(xs) - 1) + 4
        more = len(its) - SLOTS
        line(ui, [(end, y), (1216 if more <= 0 else 1140, y)], LINE, 1.5, cap=False)
        if more > 0:
            T(ui, 1192, y + 8, "+%d" % more, 22, 600, DIM, anchor="r", feat=["tnum"]); icon(ui, "chev", 1208, y, 7, DIM, 1, 2.0)
        if on_rail:
            fx = xs[fs]
            pl.blob(fx, y, 40, k(LUX, .5), 26, .55)
            pl.blob(fx, y, 70, k(C_APPS, .4), 50, .35)
        for i, x in enumerate(xs):
            nm, icn, ins, _ = its[i]; f = on_rail and i == fs
            if f:
                ring(ui, x, y, 31, INK, 2.4); ring(ui, x, y, 31 * .72, LUX, 1.1, .45)
                icon(ui, icn, x, y, 11.5, INK, 1, 2.3)
                T(ui, x, y + 58, nm, 24, 620, INK, anchor="m")
            else:
                (ring if ins else dashed_ring)(ui, x, y, 25, DIM if ins else MUTE, 1.6 if ins else 1.5)
                icon(ui, icn, x, y, 10, DIM if ins else MUTE, 1, 1.9)
                T(ui, x, y + 58, nm, 22, 420, DIM if ins else MUTE, anchor="m")
    hints(ui, [("UD", "Group"), ("LR", "App"), ("OK", "Open"), ("BACK", "Home")])
    more_g = len(APPS) - 3                                                # vertical paging: Down past the last rail
    if more_g > 0:
        lab = "%s  ·  %d more group" % (APPS[3][0], more_g)
        T(ui, 1192, 678, lab, 22, 450, DIM, anchor="r")
        icon(ui, "chev-d", 1206, 670, 7, DIM, 1, 2.0)
    ui.flush()
    return pl, ui

# ---------------------------------------------------------------- settings
CATS = [("Wi-Fi", "wifi"), ("Picture", "picture"), ("Sound", "sound"), ("System", "system"), ("About", "about"), ("Power", "power")]
C_X, C_END, G_END, R_X, R_END = 96, 388, 468, 496, 1216
def c_y(i): return 204 + i * 64                    # category baselines

def settings_frame(pl, ui, sel, row_line=None):
    """Category column + the light path. row_line = y of the lit row line, None when focus is on the category."""
    header(pl, ui, "Settings", C_SET)
    for i, (n, ic) in enumerate(CATS):
        on = i == sel
        icon(ui, ic, C_X + 12, c_y(i) - 10, 11, LUX if on else MUTE, 1, 2.2 if on else 2.0)
        T(ui, C_X + 44, c_y(i), n, 28, 600 if on else 400, (INK if row_line is None else LUX) if on else DIM)
    yl = c_y(sel) + 20
    if row_line is None:
        ui.plate(0, yl - 52, C_END, yl, LUX, .13)
        lightpath(ui, [(0, yl), (C_END, yl)]); ring(ui, C_END + 9, yl, 9, BEAM, 2.2)
    else:
        ui.plate(R_X - 28, row_line - 60, R_END, row_line, LUX, .14)
        lightpath(ui, [(0, yl), (C_END, yl), (G_END, row_line), (R_END, row_line)])
        disc(ui, C_END, yl, 4, BEAM); disc(ui, G_END, row_line, 4, BEAM)

def slider(ui, y, frac, value, on, center=False, x0=820, x1=1104):
    xt = x0 + (x1 - x0) * frac; xa = (x0 + x1) / 2 if center else x0
    def seg(a, b, col, w):                          # never under the thumb: the thumb is a ring, not a filled disc
        for u, v in ((a, min(b, xt - 13)), (max(a, xt + 13), b)):
            if v - u > 4: line(ui, [(u, y), (v, y)], col, w)      # no 1-2 px slivers next to the ring
    seg(x0, x1, mix(LINE, DIM, .25 if not on else .5), 2)
    seg(min(xa, xt), max(xa, xt), AMBER if on else DIM, 3)
    if center: centre_mark(ui, xa, y)
    ring(ui, xt, y, 10, LUX if on else DIM, 2.4); disc(ui, xt, y, 3.2, LUX if on else DIM)
    T(ui, 1208, y + 10, value, 28, 600 if on else 420, INK if on else DIM, anchor="r", feat=["tnum"])
    if on:
        icon(ui, "chev-l", x0 - 22, y, 8, LUX, 1, 2.2); icon(ui, "chev", x1 + 22, y, 8, LUX, 1, 2.2)

def centre_mark(ui, x, y):
    """The zero of a centred slider: two short ticks above and below the track, outside the thumb's
    radius, so the thumb can sit next to (or on) zero without touching them."""
    line(ui, [(x, y - 17), (x, y - 13)], DIM, 1.5, cap=False); line(ui, [(x, y + 13), (x, y + 17)], DIM, 1.5, cap=False)

def choice(ui, y, opts, cur, on):
    x = 1208
    for i in range(len(opts) - 1, -1, -1):
        sel = i == cur
        x -= T(ui, x, y, opts[i], 24, 600 if sel else 400, (INK if on else DIM) if sel else MUTE, anchor="r")
        if sel:
            disc(ui, x - 16, y - 9, 4.5, AMBER if on else DIM)
        x -= 44 if not sel else 60

KEYSTONE = -4                                        # range -40..+40
def settings_picture(focus=1):
    pl = Plane(); ui = UI()
    r_y = lambda i: 206 + i * 78                    # row baselines; row line = baseline + 24
    settings_frame(pl, ui, 1, r_y(focus) + 24)
    rows = ["Brightness", "Keystone", "Projection", "Aspect", "Test pattern"]
    for i, n in enumerate(rows):
        on = i == focus; y = r_y(i)
        if not on: line(ui, [(R_X, y + 24), (R_END, y + 24)], LINE, 1.5, cap=False)
        T(ui, R_X + 8, y, n, 28, 600 if on else 400, INK if on else DIM)
        if i == 0: slider(ui, y - 9, .72, "72", on)
        if i == 1: slider(ui, y - 9, (KEYSTONE + 40) / 80, "−%d" % -KEYSTONE if KEYSTONE < 0 else "%d" % KEYSTONE, on, center=True)
        if i == 2: choice(ui, y, ["Front", "Rear", "Ceiling"], 0, on)
        if i == 3: choice(ui, y, ["Auto", "16:9", "4:3"], 1, on)
        if i == 4: icon(ui, "chev", 1198, y - 9, 9, MUTE)
    caps(ui, R_X + 8, 594, "Keystone", LUX)
    T(ui, R_X + 8, 624, "Straightens a picture that is wider at the top or at the bottom.", 22, 420, DIM)
    hints(ui, [("LR", "Adjust"), ("UD", "Row"), ("BACK", "Categories"), ("INPUT", "Home")])
    ui.flush()
    return pl, ui

def settings_system(focus=2):
    pl = Plane(); ui = UI()
    ys = [234, 296, 358, 470, 532]                  # row baselines; line = baseline + 22
    settings_frame(pl, ui, 3, ys[focus] + 22)
    caps(ui, R_X + 8, 182, "Start next time")
    caps(ui, R_X + 8, 420, "Updates")
    rows = [("LuxMIPS", "7.4.0-rc2 · drm1", True), ("Previous kernel", "7.4.0-rc2 · audio1-uart1", False),
            ("Vendor firmware", "HCRTOS F114", False)]
    for i, (n, v, cur) in enumerate(rows):
        on = i == focus; y = ys[i]
        if not on: line(ui, [(R_X, y + 22), (R_END, y + 22)], LINE, 1.5, cap=False)
        radio(ui, R_X + 20, y - 10, cur, AMBER)
        T(ui, R_X + 48, y, n, 28, 600 if on else 400, INK if on else DIM)     # selection lives in the radio, not in brightness
        T(ui, 1208, y, v, 22, 0, DIM if on or cur else MUTE, anchor="r", face="mono")
    upd = [("Kernel", "7.4.0-rc3 on the USB stick", OKC, "chev"), ("Bootloader", "%s · %s" % (LOADER, LOADER_DATE), MUTE, "lock")]
    for j, (n, v, c, ic) in enumerate(upd):
        i = 3 + j; on = i == focus; y = ys[i]
        if not on: line(ui, [(R_X, y + 22), (R_END, y + 22)], LINE, 1.5, cap=False)
        T(ui, R_X + 8, y, n, 28, 600 if on else 400, INK if on else DIM)
        icon(ui, ic, 1198, y - 9, 9 if ic == "chev" else 10, MUTE if ic == "chev" else DIM)
        x = 1172 - T(ui, 1172, y, v, 22, 0, mix(c, INK, .25) if ic == "chev" else DIM, anchor="r", face="mono")
        if ic == "chev": disc(ui, x - 16, y - 8, 4.5, c)
    caps(ui, R_X + 8, 594, "Vendor firmware", LUX)
    T(ui, R_X + 8, 624, "Hold OK for 2 s to choose it. Nothing restarts until you confirm.", 22, 420, DIM)
    hints(ui, [("OK", "Hold to choose"), ("UD", "Row"), ("BACK", "Categories"), ("INPUT", "Home")])
    ui.flush()
    return pl, ui

def about():
    pl = Plane(); ui = UI()
    settings_frame(pl, ui, 4, None)
    lx, ly = R_X + 46, 206
    lens(pl, ui, lx, ly, 40)                         # the mark only: no beam into it (round 1 had one starting in mid-air)
    wx = lx + 70
    w = T(ui, wx, ly + 22, "lux", 64, 760, (255, 236, 208)); T(ui, wx + w + 6, ly + 22, "mips", 64, 250, (160, 158, 160))
    T(ui, wx + 2, ly + 58, "Rolling (Lumen)  ·  build 20261010.3", 22, 420, DIM)
    for j, c in enumerate(SPEC):                     # the dispersion as five short strokes, crisp, under the name
        line(ui, [(wx + 4 + j * 26, ly + 80), (wx + 24 + j * 26, ly + 80)], c, 3, .9, cap=False)
    kx = R_X + 8
    rows = [("Model", "VF320 projector · HiChip D3100", None, None), ("Kernel", KERNEL, None, None),
            ("Loader", "%s · %s" % (LOADER, LOADER_DATE), None, None), ("CPU", "MIPS 74Kc · 1188 MHz", "Uptime", "3 h 12 min"),
            ("Memory", "24 M of 59 M", "Swap", "2 M of 96 M"), ("Address", IP, "Packages", "3 (prism)"),
            ("Wi-Fi", WIFI + " · −52 dBm", None, None)]
    vx = kx + max(tw(r[0], 22, 420) for r in rows) + 26                  # value columns follow the widest key (no fixed guesses)
    k2 = 900; v2 = k2 + max(tw(r[2], 22, 420) for r in rows if r[2]) + 18
    for i, (a, b, c, d_) in enumerate(rows):
        y = 328 + i * 44
        T(ui, kx, y, a, 22, 420, MUTE); T(ui, vx, y, b, 22, 0, INK, face="mono")
        if c: T(ui, k2, y, c, 22, 420, MUTE); T(ui, v2, y, d_, 22, 0, INK, face="mono")
        line(ui, [(R_X, y + 15), (R_END, y + 15)], LINE, 1, .8, cap=False)
    hints(ui, [("UD", "Category"), ("BACK", "Home")])
    ui.flush()
    return pl, ui

# ---------------------------------------------------------------- media
def thumb(w=348, h=196, sunx=.66):
    """Stand-in for a decoded thumbnail (a dusk landscape), so the pane is judged with a picture in it."""
    y = np.linspace(0, 1, h, dtype=np.float32)[:, None]; x = np.linspace(0, 1, w, dtype=np.float32)[None, :]
    top_, mid, low = np.array([26, 22, 52]), np.array([150, 62, 44]), np.array([246, 170, 84])
    t = np.clip(y / .62, 0, 1)
    sky = np.where(t[..., None] < .6, top_ + (mid - top_) * (t[..., None] / .6), mid + (low - mid) * ((t[..., None] - .6) / .4)) * np.ones((h, w, 1))
    sun = np.exp(-(((x - sunx) * w) ** 2 + ((y - .57) * h) ** 2) / (2 * (h * .077) ** 2))[..., None]
    img = sky + sun * np.array([255, 226, 170]) * .9
    for amp, base, col, f, ph in ((.07, .60, (72, 34, 40), 5.0, .3), (.06, .70, (40, 22, 30), 8.0, 1.4), (.05, .82, (16, 11, 16), 12.0, 2.2)):
        ridge = base + amp * (np.sin(x * f + ph) * .6 + np.sin(x * f * 2.3 + ph * 2) * .4)
        img = np.where((y > ridge)[..., None], np.array(col, np.float32), img)
    return Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(.6))

FILES = [("Big Buck Bunny.mkv", "9:56"), ("Cosmos Laundromat.mp4", "12:10"), ("Sintel (2010).mkv", "14:48"),
         ("Spring.mp4", "7:44"), ("Tears of Steel.mkv", "12:14"), ("Солярис (1972).mkv", "2:46:51"), ("holiday-2026-08.mp4", "3:05")]
def media(src=0, focus=2):
    pl = Plane(); ui = UI()
    header(pl, ui, "Media", C_MEDIA, "USB stick  ·  31 GB")
    S_END, F_X, F_END = 276, 352, 800
    srcs = [("Videos", "videos"), ("Music", "music"), ("Photos", "photos"), ("Folders", "folders")]
    s_y = lambda i: 204 + i * 64; f_y = lambda i: 200 + i * 58
    for i, (n, ic) in enumerate(srcs):
        on = i == src
        icon(ui, ic, 108, s_y(i) - 10, 11, LUX if on else MUTE, 1, 2.2 if on else 2.0)
        T(ui, 140, s_y(i), n, 28, 600 if on else 400, LUX if on else DIM)
    yl, rl = s_y(src) + 20, f_y(focus) + 20
    ui.plate(F_X - 28, rl - 52, F_END, rl, LUX, .14)
    lightpath(ui, [(0, yl), (S_END, yl), (F_X - 24, rl), (F_END, rl)])
    disc(ui, S_END, yl, 4, BEAM); disc(ui, F_X - 24, rl, 4, BEAM)
    for i, (n, dur) in enumerate(FILES):
        on = i == focus; y = f_y(i)
        if not on: line(ui, [(F_X - 24, y + 20), (F_END, y + 20)], LINE, 1.5, cap=False)
        T(ui, F_X, y, n, 24, 600 if on else 400, INK if on else DIM)
        T(ui, F_END - 6, y, dur, 22, 450, DIM if on else MUTE, anchor="r", feat=["tnum"])
    T(ui, F_X, 630, "3 of 23", 22, 450, MUTE, feat=["tnum"])
    tr0, tr1 = 172, f_y(len(FILES) - 1) + 20            # the page track ends on the last row's line
    line(ui, [(F_END + 20, tr0), (F_END + 20, tr1)], LINE, 2)
    line(ui, [(F_END + 20, tr0), (F_END + 20, tr0 + (tr1 - tr0) * 7 / 23)], DIM, 3)
    px, py = 868, 172                                                    # the preview pane: one picture, never a grid
    ui.image(thumb(), px, py)
    rrect(ui, px - 1, py - 1, px + 349, py + 197, 2, LINE, 1.5)
    T(ui, px, py + 244, "Sintel (2010)", 28, 600, INK)
    T(ui, px, py + 284, "H.264  ·  1280 × 544  ·  24 fps", 22, 420, DIM)
    T(ui, px, py + 316, "AAC stereo  ·  English, Russian", 22, 420, DIM)
    T(ui, px, py + 348, "412 MB", 22, 420, DIM)
    disc(ui, px + 6, py + 392, 4.5, OKC); T(ui, px + 24, py + 400, "Plays at full rate", 22, 500, mix(OKC, INK, .35))
    hints(ui, [("OK", "Play"), ("UD", "File"), ("LR", "Sources / files"), ("BACK", "Home"), ("PLAY", "Play all")])
    ui.flush()
    return pl, ui

# ---------------------------------------------------------------- ambient
def ambient(drift=0.0):
    pl = Plane(); ui = UI()
    lx, ly, R = 168, 548, 30
    beam(pl, ui, 0, lx - R, ly, .8)
    lens(pl, ui, lx, ly, R, power=.9)
    x = np.arange(W, dtype=np.float32)
    ramp = (np.clip((x - (lx + R + 6)) / 260, 0, 1) * np.clip((W + 200 - x) / 900, 0, 1) ** 1.5)[None, :, None]
    for j, col in enumerate(SPEC):
        t = -1 + j * .5
        img = Image.new("RGB", (W, H))
        ye = ly - 150 + t * 210 + 30 * math.sin(drift * 2 * math.pi + t * 2)
        ImageDraw.Draw(img).polygon([(lx, ly - 1), (lx, ly + 1), (W, ye + 46), (W, ye - 46)], fill=k(col, .5))
        pl.acc += fblur(np.asarray(img, np.float32) / 255, 26) * ramp * .58
    cx = 1216 - 40 * drift                                              # the clock walks a slow path, one step a minute
    T(ui, cx, 246 + 24 * drift, CLOCK, 196, 180, INK, .92, anchor="r", feat=["tnum"], ink=True)
    T(ui, cx, 300 + 24 * drift, DATE, 28, 420, DIM, anchor="r", ink=True)   # right ink edges agree
    ui.flush()
    return pl, ui

# ---------------------------------------------------------------- quick panel over a running picture
def quick_panel(focus=0):
    """MENU during Cast / HDMI / playback: the picture stays on the plane, the panel is the graphics layer."""
    pl = Plane(); ui = UI()
    film = np.asarray(thumb(W, H, sunx=.36), np.float32) / 255          # stand-in for the running picture
    pl.acc = fblur(film, 1.2) * .9
    ui.flush()
    x = np.arange(W, dtype=np.float32)[None, :]
    ui.over((4, 3, 2), np.broadcast_to(ease_arr(np.clip((x - 740) / 150, 0, 1)) * .88, (H, W)).astype(np.float32).copy())   # scrim: drawn once
    px, pe = 892, 1216
    lens(None, ui, px + 13, 76, 13); T(ui, px + 40, 86, "Picture & sound", 28, 620, INK)
    rows = [("Volume", .30, "30", False), ("Brightness", .72, "72", False), ("Keystone", (KEYSTONE + 40) / 80, "−%d" % -KEYSTONE, True), ("Aspect", None, "16:9", False)]
    for i, (n, fr, v, cen) in enumerate(rows):
        y = 178 + i * 104; on = i == focus; yl = y + 54
        if on:
            ui.plate(px - 24, yl - 96, W, yl, LUX, .13, fade=32)
            lightpath(ui, [(W, yl), (px - 12, yl)]); disc(ui, px - 12, yl, 4, BEAM)
        else:
            line(ui, [(px - 12, yl), (pe, yl)], LINE, 1.5, cap=False)
        T(ui, px, y, n, 28, 600 if on else 400, INK if on else DIM)
        if fr is None:
            T(ui, pe - 34, y, v, 28, 600 if on else 450, INK if on else DIM, anchor="r", feat=["tnum"])
            icon(ui, "chev", pe - 14, y - 10, 8, MUTE); icon(ui, "chev-l", pe - 34 - tw(v, 28, 450, feat=["tnum"]) - 20, y - 10, 8, MUTE)
        else:
            T(ui, pe - 8, y, v, 28, 600 if on else 450, INK if on else DIM, anchor="r", feat=["tnum"])
            xt = px + (pe - 8 - px) * fr; xa = (px + pe - 8) / 2 if cen else px; ys_ = y + 28
            for u, w_ in ((px, min(pe - 8, xt - 13)), (max(px, xt + 13), pe - 8)):
                if w_ - u > 4: line(ui, [(u, ys_), (w_, ys_)], mix(LINE, DIM, .5 if on else .25), 2)
            a_, b_ = min(xa, xt), max(xa, xt)
            for u, w_ in ((a_, min(b_, xt - 13)), (max(a_, xt + 13), b_)):
                if w_ - u > 4: line(ui, [(u, ys_), (w_, ys_)], AMBER if on else DIM, 3)
            if cen: centre_mark(ui, xa, ys_)
            ring(ui, xt, ys_, 10, LUX if on else DIM, 2.4); disc(ui, xt, ys_, 3.2, LUX if on else DIM)
    T(ui, px, 178 + 4 * 104, "All settings", 28, 400, DIM); icon(ui, "chev", pe - 12, 178 + 4 * 104 - 9, 9, MUTE)
    hints(ui, [("DPAD", "Adjust"), ("BACK", "Close")], x=px)
    ui.flush()
    return pl, ui

def ease_arr(t): return t * t * (3 - 2 * t)

# ---------------------------------------------------------------- output
def comp(pl, ui, alpha=1.0, seed=7):
    """Blend the graphics layer over the plane; alpha = the layer's global alpha register."""
    p = plane_rgb(pl.acc if isinstance(pl, Plane) else pl, seed)
    out = p * (1 - ui.a[..., None] * alpha) + ui.rgb * alpha
    return (np.clip(out, 0, 1) * 255 + .5).astype(np.uint8)

SCREENS = [("01-home", "Home: five rays, Apps focused (Terminal is an app)", lambda: home(3.0)),
           ("02-terminal-waiting", "Terminal: waiting, QR with the SSH command", lambda: term_wait()),
           ("03-terminal-one", "Terminal: one session, 88 × 23, first launch", lambda: term_one()),
           ("04-terminal-two", "Terminal: two sessions side by side, 50 × 26", lambda: term_two()),
           ("05-terminal-grid", "Terminal: three sessions, 2 × 2, a slot invites", lambda: term_grid()),
           ("06-terminal-many", "Terminal: five or more, main pane + strip", lambda: term_many()),
           ("07-apps", "Apps: rails, DOOM II focused", lambda: apps()),
           ("08-cast-phone", "Cast: mirror a phone over Wi-Fi", lambda: cast_wait()),
           ("09-cast-picture", "Cast running: BACK held, 0.6 of 1 s", lambda: cast_picture()),
           ("10-hdmi-laptop", "HDMI: the laptop path", lambda: hdmi_wait()),
           ("11-media-browser", "Media: USB stick, videos", lambda: media()),
           ("12-settings-picture", "Settings: Picture, keystone focused", lambda: settings_picture()),
           ("13-settings-system", "Settings: System", lambda: settings_system()),
           ("14-settings-about", "Settings: About", lambda: about()),
           ("15-ambient", "Ambient: the idle state", lambda: ambient(.35)),
           ("16-quick-panel", "MENU: quick panel over a picture", lambda: quick_panel())]

def qa_text(name, ui):
    """Text boxes that leave the safe area or touch each other."""
    out = []
    bx = ui.texts
    for x0, y0, x1, y1, s in bx:
        if x0 < SAFE[0] - .5 or x1 > SAFE[2] + .5 or y0 < SAFE[1] - .5 or y1 > SAFE[3] + .5:
            out.append("%s: outside the safe area: %r (%.0f,%.0f,%.0f,%.0f)" % (name, s, x0, y0, x1, y1))
    for (a0, b0, a1, b1, s), (c0, d0, c1, d1, t) in itertools.combinations(bx, 2):
        vo = min(b1, d1) - max(b0, d0)
        if min(a1, c1) - max(a0, c0) > 1 and vo > 1:
            out.append("%s: text overlap: %r / %r" % (name, s, t))
        elif vo > .4 * min(b1 - b0, d1 - d0) and {s, t} != {"lux", "mips"}:
            gap = max(c0 - a1, a0 - c1)
            if 0 <= gap < 7:                                              # two runs on one line, nearly touching
                out.append("%s: tight (%.1f px): %r / %r" % (name, gap, s, t))
    return out

def render(idx):
    name, title, fn = SCREENS[idx]
    pl, ui = fn()
    img = comp(pl, ui)
    Image.fromarray(img).save(os.path.join(OUT, name + ".png"))
    os.makedirs(os.path.join(OUT, "layers"), exist_ok=True); os.makedirs(os.path.join(OUT, "qa"), exist_ok=True)
    y, cb, cr = plane_store(pl.acc)                                      # the plane as the device stores it
    small = Image.fromarray((plane_show(y, cb, cr) * 255 + .5).astype(np.uint8)).resize((W // 2, H // 2), Image.BOX)
    small.save(os.path.join(OUT, "layers", name + "-plane-640x360.png"))
    a = np.clip(ui.a, 1e-6, 1)[..., None]
    rgba = np.dstack([np.clip(ui.rgb / a, 0, 1), np.clip(ui.a, 0, 1)])
    Image.fromarray((rgba * 255 + .5).astype(np.uint8), "RGBA").save(os.path.join(OUT, "layers", name + "-graphics-argb.png"))
    im = Image.fromarray(img)
    im.resize((640, 360), Image.LANCZOS).save(os.path.join(OUT, "qa", name + "-640x360.png"))
    im.convert("L").save(os.path.join(OUT, "qa", name + "-grey.png"))
    lum = np.asarray(im.convert("L"), np.float32) / 255
    return name, float(lum.mean()), float((lum > .6).mean()), float((ui.a > .02).mean()), qa_text(name, ui)

def sheet():
    cols, tw_, th_, pad, cap_h = 4, 640, 360, 28, 54
    rows = (len(SCREENS) + cols - 1) // cols
    sw, sh = cols * tw_ + (cols + 1) * pad, rows * (th_ + cap_h) + (rows + 1) * pad + 70
    im = Image.new("RGB", (sw, sh), (14, 12, 10)); d = ImageDraw.Draw(im)
    f1 = ImageFont.truetype(INTER, 30); f1.set_variation_by_axes([30, 650])
    f2 = ImageFont.truetype(INTER, 21); f2.set_variation_by_axes([21, 450])
    d.text((pad, 26), "LuxMenu round 2  ·  mockups at 1280x720, shown at half size", font=f1, fill=INK)
    for i, (name, title, _) in enumerate(SCREENS):
        x = pad + (i % cols) * (tw_ + pad); y = 70 + pad + (i // cols) * (th_ + cap_h + pad)
        im.paste(Image.open(os.path.join(OUT, name + ".png")).resize((tw_, th_), Image.LANCZOS), (x, y))
        d.rectangle([x - 1, y - 1, x + tw_, y + th_], outline=(60, 52, 44))
        d.text((x, y + th_ + 14), "%s  %s" % (name[:2], title), font=f2, fill=DIM)
    im.save(os.path.join(OUT, "00-contact-sheet.png"))
    g = Image.new("L", (cols * 640, rows * 360))                        # focus must survive without colour
    for i, (name, _, _) in enumerate(SCREENS):
        g.paste(Image.open(os.path.join(OUT, "qa", name + "-grey.png")).resize((640, 360), Image.LANCZOS), ((i % cols) * 640, (i // cols) * 360))
    g.save(os.path.join(OUT, "qa", "grey-overview.png"))

# ---------------------------------------------------------------- QR decode check
def _decoders():
    dec = []
    if subprocess.run(["sh", "-c", "command -v zbarimg"], capture_output=True).returncode == 0:
        def zb(path):
            r = subprocess.run(["zbarimg", "-q", "--raw", path], capture_output=True, text=True)
            return r.stdout.strip() or None
        dec.append(("zbarimg", zb))
    try:
        import cv2
        def cv(path):
            img = cv2.imread(path)
            s, _, _ = cv2.QRCodeDetector().detectAndDecode(img)
            return s or None
        dec.append(("opencv " + cv2.__version__, cv))
    except ImportError:
        pass
    return dec

def _camera(img, scale, blur, keystone, veil, noise, seed=1):
    """A rough phone photo of the wall: perspective, defocus, a light veil, sensor noise, JPEG."""
    import cv2
    a = np.asarray(img.convert("RGB"), np.float32)
    h, w = a.shape[:2]
    src = np.float32([[0, 0], [w, 0], [w, h], [0, h]])
    d = keystone * w
    dst = np.float32([[d, h * .03], [w - d * .4, 0], [w, h], [0, h * .97]])
    a = cv2.warpPerspective(a, cv2.getPerspectiveTransform(src, dst), (w, h), borderValue=(8, 8, 8))
    a = cv2.resize(a, (int(w * scale), int(h * scale)), interpolation=cv2.INTER_AREA)
    a = cv2.GaussianBlur(a, (0, 0), blur)
    a = a * (1 - veil) + 255 * veil * .55
    a = a + np.random.default_rng(seed).normal(0, noise, a.shape)
    out = Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))
    return out

def qr_check():
    import io
    os.makedirs(os.path.join(OUT, "qa"), exist_ok=True)
    dec = _decoders()
    lines = ["QR decode check (expected text: %r)" % SSH_CMD, ""]
    m = qr_matrix(SSH_CMD)
    lines.append("symbol: version %d (%d x %d modules), error correction M, byte mode; quiet zone %d modules" %
                 ((m.shape[0] - 17) // 4, m.shape[0], m.shape[0], QR_QUIET))
    lines.append("waiting screen: module %d px, code %d px, card %d px; 2x2 invitation: module %d px, card %d px" %
                 (QR_MOD, m.shape[0] * QR_MOD, (m.shape[0] + 2 * QR_QUIET) * QR_MOD, INVITE_MOD, (m.shape[0] + 8) * INVITE_MOD))
    lines.append("decoders: " + (", ".join(n for n, _ in dec) if dec else "NONE AVAILABLE"))
    lines.append("camera model: the phone's scanner analyses a 1280 px wide preview frame over a 65 deg field;")
    lines.append("  scale = 1280 / (1.274 * distance) * (picture width / 1280); then keystone, defocus, a light veil")
    lines.append("  (room light on the wall), sensor noise and JPEG q72. 'module' = camera pixels per QR module.")
    lines.append("")
    ok_main = True
    tmp = os.path.join(OUT, "qa", "_qr_tmp.png")
    cam = lambda dist, pic: 1280 / (1.274 * dist * 1000) * (pic * 1000 / 1280)
    cases = []
    for name, mod in (("02-terminal-waiting", QR_MOD), ("05-terminal-grid", INVITE_MOD)):
        p = os.path.join(OUT, name + ".png")
        if not os.path.exists(p): continue
        im = Image.open(p)
        cases += [(name, mod, "full 1280x720 render", 1.0, im),
                  (name, mod, "640x360 downscale", .5, im.resize((640, 360), Image.LANCZOS))]
        for dist, pic, blur, ks, veil, noise in ((2, 1.2, 1.2, .04, .15, 5), (3, 1.5, 1.0, .05, .20, 5), (4, 1.5, .9, .07, .25, 6), (4, 1.2, .8, .08, .30, 6)):
            sc = cam(dist, pic)
            cases.append((name, mod, "phone at %d m, picture %.1f m wide" % (dist, pic), sc, _camera(im, sc, blur, ks, veil, noise)))
    for name, mod, how, sc, im in cases:
        buf = io.BytesIO(); im.save(buf, "JPEG", quality=72); buf.seek(0)
        Image.open(buf).save(tmp)
        res = []
        for dn, fn in dec:
            got = fn(tmp); ok = got == SSH_CMD
            if name.startswith("02"): ok_main &= ok
            res.append("%s: %s" % (dn.split()[0], "OK  " if ok else "FAIL"))
        lines.append("%-20s %-36s module %4.1f px   %s" % (name, how, mod * sc, "  ".join(res)))
        if how.startswith("phone at 4 m, picture 1.2"):
            im.save(os.path.join(OUT, "qa", name + "-qr-phone-4m.png"))
    if os.path.exists(tmp): os.remove(tmp)
    lines += ["", "main code (waiting screen) decoded in every case: %s" % ("yes" if ok_main and dec else "NO"),
              "the 2x2 invitation is a convenience for people close to the wall; its failures above mark its range"]
    open(os.path.join(OUT, "qa", "qr-decode.txt"), "w").write("\n".join(lines) + "\n")
    print("\n".join(lines))

# ---------------------------------------------------------------- motion preview
FPS = 30
MOVES = [(1.70, 0, 1), (2.30, 1, 2), (2.90, 2, 3)]                       # (start, from, to): Cast -> HDMI -> Media -> Apps
OUT_D, HOLD, IN_D = 0.13, 0.07, 0.17
T_OK1, T_OK2 = 4.55, 5.85                                                  # OK on Apps (Home), OK on Terminal (Apps)
DUR = 8.4
TERM_SLOT = (1, 0)                                                         # Apps remembers the last app: Terminal, System rail

def label_state(t):
    """Labels: per box only ONE sprite is visible at a time (round 1 overlapped both): step 1 the old
    state at 35 %, step 2 the new state at 60 %, step 3 the new state at 100 % (15 fps steps)."""
    lab = [("lit" if i == 0 else "rest", 1.0) for i in range(NH)]; pos = 0.0
    for t0, a, b in MOVES:
        if t >= t0:
            pos = a + (b - a) * ease_out((t - t0) / 0.17)
            lab = [("rest", 1.0)] * NH
            st = int((t - t0) / (1 / 15))
            if st == 0: lab[a], lab[b] = ("lit", .35), ("rest", .35)       # old sprites dimmed
            elif st == 1: lab[a], lab[b] = ("rest", .6), ("lit", .6)       # new sprites, partly
            else: lab[a], lab[b] = ("rest", 1.0), ("lit", 1.0)
    return pos, lab

def motion_frame(n):
    t = n / FPS
    mid = lambda T0: T0 + OUT_D + HOLD / 2
    if t < mid(T_OK1):
        pos, lab = label_state(t)
        photon = ray_ph = None; flash = 0.0
        for t0 in (0.25, 3.35):                                           # idle photon: beam, then the lit ray, then the node answers
            if t0 <= t < t0 + .6: photon = (t - t0) / .6
            elif t0 + .6 <= t < t0 + .9: ray_ph = (t - t0 - .6) / .3
            elif t0 + .9 <= t < t0 + 1.15: flash = (t - t0 - .9) / .25
        pl, ui = home(pos, lab, photon, ray_ph, flash)
    elif t < mid(T_OK2):
        pl, ui = apps(TERM_SLOT)
    else:
        u = t - (T_OK2 + OUT_D + HOLD + IN_D)                                 # after the fade-in: beam wipe 0.3 s, then the card switches on
        bi = ease_out(u / 0.3) if u > 0 else 0.0
        pl, ui = term_wait(phase=(max(0, u) % 2.0) / 2.0, card=1.0 if u >= 0.36 else 0.0, beam_in=bi)
    acc = pl.acc
    alpha = 1.0
    for T0, (ax, ay, ar), before, after in ((T_OK1, (A_CX, A_CY, A_R), lambda: home(3.0), lambda: apps(TERM_SLOT)),
                                            (T_OK2, (SLOT_X0, RAIL_Y[1], 31), lambda: apps(TERM_SLOT), lambda: term_wait(card=0.0, beam_in=0.0))):
        if not T0 <= t < T0 + OUT_D + HOLD + IN_D: continue
        u = t - T0
        if u < OUT_D: alpha = 1 - ease(u / OUT_D)
        elif u < OUT_D + HOLD: alpha = 0.0
        else: alpha = ease((u - OUT_D - HOLD) / IN_D)
        d = ease(u / (OUT_D + HOLD + IN_D))                             # plane dissolve across the whole dip
        acc = before()[0].acc * (1 - d) + after()[0].acc * d
        if u < 0.09:                                                    # OK: the focused lens or element answers first
            ui.flush(); ring(ui, ax, ay, ar + 6 + 60 * u * (ar / A_R), BEAM, 3 if ar > 40 else 2.4, .7 * (1 - u / 0.09)); ui.flush()
    Image.fromarray(comp(acc, ui, alpha, seed=7)).save(os.path.join(OUT, "motion-frames", "f%04d.png" % n))
    return n

def motion():
    os.makedirs(os.path.join(OUT, "motion-frames"), exist_ok=True)
    n = int(DUR * FPS)
    with Pool(min(16, os.cpu_count() or 4)) as p:
        p.map(motion_frame, range(n))
    mp4 = os.path.join(OUT, "motion-preview.mp4")
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-framerate", str(FPS), "-i", os.path.join(OUT, "motion-frames", "f%04d.png"),
                    "-c:v", "libx264", "-crf", "15", "-preset", "slow", "-pix_fmt", "yuv420p", "-movflags", "+faststart", mp4], check=True)
    keys = "+".join("eq(n,%d)" % f for f in (20, 29, 38, 52, 54, 88, 92, 121, 137, 141, 150, 176, 179, 190, 199, 240))
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", mp4, "-vf", "select='%s',scale=640:360,tile=4x4" % keys,
                    "-frames:v", "1", "-update", "1", os.path.join(OUT, "qa", "motion-keyframes.png")], check=True)
    gif = os.path.join(OUT, "motion-preview.gif")
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", mp4, "-vf",
                    "fps=15,scale=640:-1:flags=lanczos,split[a][b];[a]palettegen=max_colors=128[p];[b][p]paletteuse=dither=bayer:bayer_scale=4", gif], check=True)
    for f in os.listdir(os.path.join(OUT, "motion-frames")):
        os.remove(os.path.join(OUT, "motion-frames", f))
    os.rmdir(os.path.join(OUT, "motion-frames"))
    print("wrote", mp4, "and", gif)

if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    args = sys.argv[1:]
    if "--motion" in args:
        os.environ["LUX_SS"] = os.environ.get("LUX_SS_MOTION", "2")       # workers re-import this module and read it
        SS = int(os.environ["LUX_SS"]); motion(); sys.exit(0)
    if "--qr" in args:
        qr_check(); sys.exit(0)
    todo = [i for i, s in enumerate(SCREENS) if not args or any(a in s[0] for a in args)]
    with Pool(min(8, len(todo))) as p:
        res = p.map(render, todo)
    print("%-24s %8s %10s %12s" % ("screen", "mean lum", ">60% lum", "UI coverage"))
    warn = []
    for name, mean, hot, cov, w in res:
        print("%-24s %7.1f%% %9.2f%% %11.1f%%" % (name, mean * 100, hot * 100, cov * 100))
        warn += w
    print("text QA:", "clean" if not warn else "\n  " + "\n  ".join(warn))
    if not args:
        sheet(); print("wrote", os.path.join(OUT, "00-contact-sheet.png"))
        qr_check()
